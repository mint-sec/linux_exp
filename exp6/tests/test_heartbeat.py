"""tests/test_heartbeat.py —— 心跳有效性测试

三个断言：
  A. C 客户端空闲 75 秒（> 60 秒超时）后仍能正常发命令 —— 心跳在起作用
  B. 用裸 socket 空闲 75 秒 —— 服务端必须在 60 秒时把它踢掉
  C. KEEPALIVE 不能有应答 —— 否则上传时 PONG 会堆积，把应答冲乱

A 和 B 并发跑，总耗时约 80 秒。
"""

import queue
import socket
import struct
import subprocess
import sys
import threading
import time

BASE = "/home/mint/linux_exp/exp6"
SRV_EXE = BASE + "/server/exp6_server"
CLI_EXE = BASE + "/client/exp6_client"
PORT = 9000
MAGIC = 0x4E465431
IDLE = 75
SRV = None
ok = 0
fail = 0


def check(cond, msg):
    global ok, fail
    if cond:
        ok += 1
        print("  [PASS] %s" % msg)
    else:
        fail += 1
        print("  [FAIL] %s" % msg)


def srv_start():
    global SRV
    log = open("/tmp/hb_server.log", "ab", buffering=0)
    SRV = subprocess.Popen([SRV_EXE, "--port", str(PORT)], cwd=BASE,
                           stdout=log, stderr=subprocess.STDOUT)
    for _ in range(200):
        try:
            s = socket.create_connection(("127.0.0.1", PORT), timeout=0.5)
            s.close()
            return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("服务端未启动")


def srv_stop():
    global SRV
    if SRV is None:
        return
    SRV.terminate()
    try:
        SRV.wait(timeout=5)
    except subprocess.TimeoutExpired:
        SRV.kill()
    SRV = None
    time.sleep(0.3)


class Bridge:
    """以 --bridge 模式驱动 C 客户端。"""

    def __init__(self):
        self.p = subprocess.Popen(
            [CLI_EXE, "--host", "127.0.0.1", "--port", str(PORT), "--bridge"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, bufsize=0)
        self.q = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()
        first = self.q.get(timeout=10)
        if not first or not first.startswith("READY"):
            raise RuntimeError("客户端未就绪: %r" % first)

    def _read(self):
        try:
            for raw in self.p.stdout:
                self.q.put(raw.decode("utf-8", "replace").rstrip("\r\n"))
        finally:
            self.q.put(None)

    def call(self, cmd, timeout=30):
        self.p.stdin.write((cmd + "\n").encode())
        self.p.stdin.flush()
        rows = []
        while True:
            line = self.q.get(timeout=timeout)
            if line is None:
                raise RuntimeError("客户端进程已退出")
            if line.startswith("OK\t") or line.startswith("ERR\t"):
                return line, rows
            rows.append(line)

    def kill(self):
        try:
            self.p.kill()
            self.p.wait(timeout=5)
        except Exception:
            pass


class Raw:
    def __init__(self, timeout=90):
        self.s = socket.create_connection(("127.0.0.1", PORT), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def send_frame(self, t, p):
        self.s.sendall(struct.pack(">IHI", MAGIC, t, len(p)) + p)

    def recv_exact(self, n):
        b = b""
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise EOFError
            b += c
        return b

    def call(self, cmd):
        self.send_frame(1, cmd.encode())
        _, t, ln = struct.unpack(">IHI", self.recv_exact(10))
        return (self.recv_exact(ln) if ln else b"").decode("utf-8", "replace")

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def test_c_client():
    """A + C：有心跳的客户端必须活过 60 秒超时，且 KEEPALIVE 不能有应答。"""
    try:
        br = Bridge()
        line, _ = br.call("login user1 123456")
        check(line.startswith("OK\t"), "C 客户端登录成功")

        print("  ... 空闲 %d 秒（服务端超时是 60 秒）" % IDLE, flush=True)
        time.sleep(IDLE)

        line, _ = br.call("ping")
        # 如果服务端给 KEEPALIVE 回了包，这里读到的就不是 PONG
        check(line == "OK\tPONG",
              "空闲 %d 秒后 PING 仍返回 OK PONG（心跳保活，且 KEEPALIVE 无应答）"
              % IDLE)
        br.kill()
    except Exception as e:
        check(False, "C 客户端测试异常: %r" % e)


def test_raw():
    """B：没有心跳的裸连接，服务端应在 60 秒超时后断开。"""
    try:
        r = Raw()
        line = r.call("LOGIN\tuser2\t123456")
        check(line.startswith("OK\t"), "裸连接登录成功")

        print("  ... 裸连接同步空闲 %d 秒" % IDLE, flush=True)
        time.sleep(IDLE)

        closed = False
        try:
            r.send_frame(1, b"PING")
            data = r.s.recv(64)
            closed = (data == b"")
        except (OSError, EOFError):
            closed = True
        check(closed, "无心跳的裸连接在 %d 秒后被服务端正确断开" % IDLE)
        r.close()
    except Exception as e:
        check(False, "裸连接测试异常: %r" % e)


def main():
    open("/tmp/hb_server.log", "wb").close()
    srv_start()
    print("=== 心跳有效性测试（约 %d 秒）===\n" % (IDLE + 5))

    t1 = threading.Thread(target=test_c_client)
    t2 = threading.Thread(target=test_raw)
    t1.start()
    t2.start()
    t1.join()
    t2.join()

    srv_stop()

    print("\n=== 服务端日志里的超时记录 ===")
    try:
        for line in open("/tmp/hb_server.log", encoding="utf-8"):
            if "超时" in line or "空闲" in line:
                print("  " + line.rstrip())
    except OSError:
        pass

    print("\n汇总: 通过 %d 项, 失败 %d 项" % (ok, fail))
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        srv_stop()
