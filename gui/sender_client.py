"""sender_client.py —— 包装 C 程序 ./sender 的子进程客户端

这个文件里没有 shmget / semop / semctl：所有 IPC 都在 C 里。
Python 只做三件事：启动子进程、往它的 stdin 写文本、把它的输出读回来。

故意不 import tkinter，所以能脱离图形界面单独测试。
"""
import os
import subprocess


class SenderProcess:
    """一个 ./sender 子进程的薄包装。"""

    def __init__(self, exe, args=()):
        self._exe = exe
        self._args = list(args)
        self._proc = None
        self._buf = ""

    # ---------- 生命周期 ----------
    def start(self):
        # 已经在跑就不重复启动；上一轮已经退出的，先清干净再起新的
        if self._proc is not None:
            if self._proc.poll() is None:
                return
            self.stop()
        self._proc = subprocess.Popen(
            [self._exe] + self._args,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,   # 错误也并到 stdout，方便一起显示
            bufsize=0,                  # 二进制、无缓冲
        )
        # stdout 设成非阻塞：读进度时不会把界面卡死
        os.set_blocking(self._proc.stdout.fileno(), False)

    def running(self):
        return self._proc is not None and self._proc.poll() is None

    def returncode(self):
        return None if self._proc is None else self._proc.poll()

    def stop(self):
        """关掉 stdin（等价于 Ctrl-D，sender 会正常收工）。"""
        if self._proc is None:
            return
        if self._proc.poll() is None:
            try:
                self._proc.stdin.close()
            except OSError:
                pass
            try:
                self._proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait()
        self._proc = None

    # ---------- 发送 ----------
    def send_line(self, text):
        return self.send(text + "\n")

    def send(self, text):
        if self._proc is None or self._proc.poll() is not None:
            return False
        try:
            self._proc.stdin.write(text.encode("utf-8"))
            self._proc.stdin.flush()
            return True
        except (BrokenPipeError, ValueError, OSError):
            return False

    # ---------- 收进度（非阻塞） ----------
    def read_lines(self):
        """把子进程已经输出的整行取走，没数据就立刻返回空列表。"""
        if self._proc is None:
            return []
        while True:
            try:
                data = os.read(self._proc.stdout.fileno(), 4096)
            except (BlockingIOError, InterruptedError):
                break
            except OSError:
                break
            if not data:
                break
            self._buf += data.decode("utf-8", "replace")

        lines = []
        while "\n" in self._buf:
            line, self._buf = self._buf.split("\n", 1)
            lines.append(line)
        return lines


# 这个类本身是通用的：sender 和 receiver 都能用它包。
# 换个更中性的名字，界面代码里读起来不会误会。
ChildProcess = SenderProcess


def run_once(exe, args=(), timeout=10):
    """跑一个一次性 C 工具（比如 ipc_init），返回 (退出码, 合并后的输出)。"""
    try:
        r = subprocess.run([exe] + list(args), capture_output=True,
                           timeout=timeout, text=True)
        return r.returncode, (r.stdout or "") + (r.stderr or "")
    except subprocess.TimeoutExpired:
        return -1, "超时：%d 秒内没有结束" % timeout
    except OSError as e:
        return -1, "启动失败：%s" % e
