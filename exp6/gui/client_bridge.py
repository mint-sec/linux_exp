"""client_bridge.py —— 用 subprocess 托管 C 客户端进程的桥接层

这个文件里没有任何 socket 代码：网络通信全部在 C 客户端里完成。
Python 只做三件事：启动子进程、往它的 stdin 写命令、从它的 stdout 读结果行。

行协议（与 client/main.c 的 --bridge 模式一一对应）：

    READY<TAB>host<TAB>port        子进程已连上服务端
    PROGRESS<TAB>done<TAB>total    传输进度（中间行）
    FILE<TAB>...                   列表数据（中间行）
    OK<TAB>...                     成功（终止行）
    ERR<TAB>code<TAB>msg           失败（终止行）

约定：一条命令必然以恰好一个 OK 或 ERR 行结束，之前的行都是中间数据。
"""

import queue
import subprocess
import threading


class BridgeError(Exception):
    """桥接层或 C 客户端进程出错。"""


class Exp6Client:
    """一个 exp6_client --bridge 子进程的薄包装。"""

    def __init__(self, exe, host, port, on_progress=None):
        self._exe = exe
        self._host = host
        self._port = port
        self._on_progress = on_progress
        self._proc = None
        self._lines = queue.Queue()
        self._cmd_lock = threading.Lock()
        self._reader = None

    # ---------- 生命周期 ----------

    def start(self, timeout=10.0):
        if self._proc is not None and self._proc.poll() is None:
            return

        try:
            self._proc = subprocess.Popen(
                [self._exe, "--host", str(self._host),
                 "--port", str(self._port), "--bridge"],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,   # 错误一并进 stdout，便于统一显示
                bufsize=0,
            )
        except FileNotFoundError:
            raise BridgeError("找不到客户端程序：%s（先执行 make）" % self._exe)
        except OSError as e:
            raise BridgeError("启动客户端失败：%s" % e)

        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

        first = self._next_line(timeout)
        if first is None:
            self.stop()
            raise BridgeError("客户端没有返回 READY，无法建立会话")
        if not first.startswith("READY"):
            self.stop()
            raise BridgeError("客户端首行不是 READY：%r" % first)

    def _read_loop(self):
        proc = self._proc
        try:
            for raw in proc.stdout:
                line = raw.decode("utf-8", "replace").rstrip("\r\n")
                if line:
                    self._lines.put(line)
        except Exception:
            pass
        finally:
            self._lines.put(None)        # 结束标记

    def running(self):
        return self._proc is not None and self._proc.poll() is None

    def stop(self):
        proc = self._proc
        self._proc = None
        if proc is None:
            return
        if proc.poll() is None:
            try:
                proc.stdin.write(b"exit\n")
                proc.stdin.flush()
            except Exception:
                pass
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    pass
        for s in (proc.stdin, proc.stdout):
            try:
                if s:
                    s.close()
            except Exception:
                pass

    # ---------- 收发 ----------

    def _next_line(self, timeout):
        try:
            return self._lines.get(timeout=timeout)
        except queue.Empty:
            return None

    def call(self, cmd, timeout=600.0):
        """发一条命令，读到终止行为止。

        返回 (final_line, rows)。rows 是终止行之前的中间数据行。
        失败时抛 BridgeError。
        """
        with self._cmd_lock:
            if not self.running():
                raise BridgeError("客户端进程未运行")
            try:
                self._proc.stdin.write((cmd + "\n").encode("utf-8"))
                self._proc.stdin.flush()
            except OSError as e:
                raise BridgeError("写命令失败：%s" % e)

            rows = []
            while True:
                line = self._next_line(timeout)
                if line is None:
                    raise BridgeError("等待应答超时，或客户端进程已退出")

                if line.startswith("PROGRESS\t"):
                    parts = line.split("\t")
                    if self._on_progress is not None and len(parts) >= 3:
                        try:
                            self._on_progress(int(parts[1]), int(parts[2]))
                        except ValueError:
                            pass
                    continue

                if line.startswith("OK\t") or line.startswith("ERR\t"):
                    return line, rows

                rows.append(line)

    @staticmethod
    def is_ok(final):
        return final.startswith("OK\t")

    @staticmethod
    def err_detail(final):
        parts = final.split("\t")
        code = parts[1] if len(parts) > 1 else "UNKNOWN"
        msg = parts[2] if len(parts) > 2 else ""
        return code, msg
