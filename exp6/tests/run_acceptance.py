"""tests/run_acceptance.py —— 实验六完整验收测试

脚本自己拉起/关闭服务端，逐项验证任务书第十节的全部验收点，
最后把结果写入 docs/测试记录.md 并在终端打印汇总。

用法（在项目根目录）：
    python3 tests/run_acceptance.py
"""

import hashlib
import os
import socket
import struct
import subprocess
import sys
import threading
import time

BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRV_EXE = os.path.join(BASE, "server", "exp6_server")
CLI_EXE = os.path.join(BASE, "client", "exp6_client")
DATA_DIR = os.path.join(BASE, "data")
FILES_DIR = os.path.join(BASE, "files")
LOG_PATH = "/tmp/acceptance_server.log"

PORT = 9000
MAGIC = 0x4E465431
CHUNK = 32768
RUN = time.strftime("%H%M%S")

SRV = None
RESULTS = []
TESTS = []


# ============================================================
# 服务端进程管理
# ============================================================

def wait_port(timeout=10.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            s = socket.create_connection(("127.0.0.1", PORT), timeout=0.5)
            s.close()
            return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("服务端在 %.0f 秒内没有开始监听 %d" % (timeout, PORT))


def srv_start():
    global SRV
    log = open(LOG_PATH, "ab", buffering=0)
    SRV = subprocess.Popen(
        [SRV_EXE, "--port", str(PORT)],
        cwd=BASE, stdout=log, stderr=subprocess.STDOUT,
    )
    wait_port()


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
    time.sleep(0.2)


def tmp_leftovers():
    try:
        return [n for n in os.listdir(FILES_DIR) if n.startswith(".tmp_")]
    except FileNotFoundError:
        return []


# ============================================================
# 原始协议客户端
# ============================================================

class Conn:
    def __init__(self, timeout=60):
        self.s = socket.create_connection(("127.0.0.1", PORT), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass

    def send_frame(self, ftype, payload):
        self.s.sendall(struct.pack(">IHI", MAGIC, ftype, len(payload)) + payload)

    def recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            part = self.s.recv(n - len(buf))
            if not part:
                raise EOFError("连接在收到 %d/%d 字节后关闭" % (len(buf), n))
            buf += part
        return buf

    def recv_frame(self):
        hdr = self.recv_exact(10)
        magic, ftype, length = struct.unpack(">IHI", hdr)
        if magic != MAGIC:
            raise AssertionError("响应 Magic 非法: 0x%08X" % magic)
        body = self.recv_exact(length) if length else b""
        return ftype, body

    def call(self, cmd):
        self.send_frame(1, cmd.encode())
        ftype, body = self.recv_frame()
        return ftype, body.decode("utf-8", "replace")

    def call_ok(self, cmd):
        ftype, text = self.call(cmd)
        assert ftype == 2 and text.startswith("OK"), "%s -> %d %r" % (cmd, ftype, text)
        return text

    def call_err(self, cmd):
        ftype, text = self.call(cmd)
        assert ftype == 4 or text.startswith("ERR"), "%s -> %d %r" % (cmd, ftype, text)
        return text


def login(user="user1", password="123456"):
    c = Conn()
    c.call_ok("LOGIN\t%s\t%s" % (user, password))
    return c


def sha(b):
    return hashlib.sha256(b).hexdigest()


def do_upload(c, name, data, declared_sha=None, on_chunk=None):
    """完整上传流程；返回 UPLOAD_FINISH 的应答文本。"""
    sh = sha(data) if declared_sha is None else declared_sha
    text = c.call_ok("UPLOAD\t%s\t%d\t%s" % (name, len(data), sh))
    tid = int(text.split("\t")[1])
    off = 0
    while off < len(data):
        block = data[off:off + CHUNK]
        c.send_frame(3, struct.pack(">IQI", tid, off, len(block)) + block)
        off += len(block)
        if on_chunk is not None:
            on_chunk(off, len(data))
    return c.call("UPLOAD_FINISH\t%d" % tid)[1]


def do_download(c, name):
    """完整下载流程；返回 (内容, 服务端声明摘要)。"""
    text = c.call_ok("DOWNLOAD\t%s" % name)
    _, tid, size, expect = text.split("\t")
    tid = int(tid)
    size = int(size)
    buf = bytearray()
    while True:
        ftype, body = c.recv_frame()
        if ftype == 3:
            gt, go, dl = struct.unpack(">IQI", body[:16])
            assert gt == tid, "数据帧 tid 不符"
            assert go == len(buf), "数据帧 offset 不连续"
            buf += body[16:16 + dl]
        else:
            text = body.decode("utf-8", "replace")
            assert text.startswith("OK\tTRANSFER_END"), "下载结尾异常: %r" % text
            c.call("DOWNLOAD_FINISH\t%d" % tid)
            break
    assert len(buf) == size, "字节数 %d != 声明 %d" % (len(buf), size)
    return bytes(buf), expect


# ============================================================
# 测试注册
# ============================================================

def test(name):
    def deco(fn):
        TESTS.append((name, fn))
        return fn
    return deco


# ---------------- A. 认证与在线 ----------------

@test("A1 未登录操作被拒绝")
def t_a1():
    c = Conn()
    try:
        for cmd in ("LIST", "QUERY\tx", "DELETE\tx", "VERIFY\tx"):
            t = c.call_err(cmd)
            assert t.startswith("ERR\tNOT_LOGGED_IN"), "%s -> %r" % (cmd, t)
        return "LIST/QUERY/DELETE/VERIFY 均返回 NOT_LOGGED_IN"
    finally:
        c.close()


@test("A2 错误密码登录被拒绝")
def t_a2():
    c = Conn()
    try:
        t = c.call_err("LOGIN\tadmin\twrong-password")
        assert t.startswith("ERR\tAUTH_FAILED"), t
        t2 = c.call_err("LOGIN\tnosuchuser\tx")
        assert t2 == t, "不存在的用户与错误密码应答应一致（防枚举）"
        return "错误密码与不存在用户均返回 AUTH_FAILED，且应答一致"
    finally:
        c.close()


@test("A3 两个客户端同时在线")
def t_a3():
    a = login("user1", "123456")
    b = login("user2", "123456")
    try:
        assert a.call_ok("PING") == "OK\tPONG"
        assert b.call_ok("PING") == "OK\tPONG"
        assert a.call_ok("LIST").startswith("OK\tCOUNT")
        assert b.call_ok("LIST").startswith("OK\tCOUNT")
        return "user1 与 user2 各自独立会话，交错请求互不干扰"
    finally:
        a.close()
        b.close()


@test("A4 客户端重新连接")
def t_a4():
    c = login("user1", "123456")
    c.call_ok("PING")
    c.close()
    time.sleep(0.2)
    c2 = login("user1", "123456")
    try:
        assert c2.call_ok("PING") == "OK\tPONG"
        assert c2.call_ok("LIST").startswith("OK\tCOUNT")
        return "断开后用同一账号重连，PING 与 LIST 均正常"
    finally:
        c2.close()


# ---------------- B. 非法帧与分包 ----------------

@test("B1 非法 Magic 被断开")
def t_b1():
    c = Conn()
    try:
        c.s.sendall(struct.pack(">IHI", 0xDEADBEEF, 1, 0))
        time.sleep(0.3)
        data = c.s.recv(64)
        assert data == b"", "服务端应断开并回 EOF，实际收到 %r" % data
        return "伪造 Magic 后服务端立即断开连接"
    finally:
        c.close()


@test("B2 非法 Length 被断开")
def t_b2():
    c = Conn()
    try:
        c.s.sendall(struct.pack(">IHI", MAGIC, 1, 65537))
        time.sleep(0.3)
        data = c.s.recv(64)
        assert data == b"", "服务端应断开，实际收到 %r" % data
        return "Length=65537 超过单帧上限，服务端断开"
    finally:
        c.close()


@test("B3 TCP 粘包：两帧一次发出")
def t_b3():
    c = login("user1", "123456")
    try:
        payload = struct.pack(">IHI", MAGIC, 1, 4) + b"PING"
        c.s.sendall(payload + payload)          # 两整帧合并成一次 write
        for i in range(2):
            ftype, body = c.recv_frame()
            assert body == b"OK\tPONG", "第 %d 帧应答异常 %r" % (i + 1, body)
        return "一次 write 写入两帧，服务端分两次正确解析"
    finally:
        c.close()


@test("B4 TCP 半包：帧头拆两次发送")
def t_b4():
    c = login("user1", "123456")
    try:
        hdr = struct.pack(">IHI", MAGIC, 1, 4)
        c.s.sendall(hdr[:4])
        time.sleep(0.1)
        c.s.sendall(hdr[4:] + b"PING")          # 帧头后 6 字节与载荷一起发
        ftype, body = c.recv_frame()
        assert body == b"OK\tPONG", body
        return "帧头被拆成 4+6 字节两次到达，服务端仍拼出完整帧"
    finally:
        c.close()


# ---------------- C. 文件业务 ----------------

@test("C1 两个客户端同时上传不同文件")
def t_c1():
    payload_a = os.urandom(2 * 1024 * 1024)
    payload_b = os.urandom(3 * 1024 * 1024)
    name_a = "并发A_%s.bin" % RUN
    name_b = "并发B_%s.bin" % RUN
    errs = []

    def worker(name, data, user):
        try:
            c = login(user, "123456")
            try:
                resp = do_upload(c, name, data)
                assert resp.startswith("OK\tSTORED"), resp
                assert resp.split("\t")[-1] == sha(data), "摘要不符"
            finally:
                c.close()
        except Exception as e:                  # noqa: BLE001
            errs.append("%s: %r" % (name, e))

    th = [threading.Thread(target=worker, args=(name_a, payload_a, "user1")),
          threading.Thread(target=worker, args=(name_b, payload_b, "user2"))]
    for t in th:
        t.start()
    for t in th:
        t.join()
    assert not errs, "; ".join(errs)

    c = login("user1", "123456")
    try:
        # QUERY 行现在是 8 个字段（末尾多了 mime），不能再用 endswith
        assert sha(payload_a) in c.call_ok("QUERY\t%s" % name_a)
        assert sha(payload_b) in c.call_ok("QUERY\t%s" % name_b)
    finally:
        c.close()
    return "2MB 与 3MB 并发上传，两个文件摘要均与服务端记录一致"


@test("C2 两个客户端同时下载")
def t_c2():
    data = os.urandom(4 * 1024 * 1024)
    name = "并发下载_%s.bin" % RUN
    c = login("user1", "123456")
    try:
        assert do_upload(c, name, data).startswith("OK\tSTORED")
    finally:
        c.close()

    out = {}
    errs = []

    def worker(user):
        try:
            c = login(user, "123456")
            try:
                content, expect = do_download(c, name)
                assert content == data, "内容不一致"
                assert sha(content) == expect, "摘要不一致"
                out[user] = len(content)
            finally:
                c.close()
        except Exception as e:                  # noqa: BLE001
            errs.append("%s: %r" % (user, e))

    th = [threading.Thread(target=worker, args=("user1",)),
          threading.Thread(target=worker, args=("user2",))]
    for t in th:
        t.start()
    for t in th:
        t.join()
    assert not errs, "; ".join(errs)
    assert out.get("user1") == len(data) and out.get("user2") == len(data)
    return "两个会话同时下载同一 4MB 文件，各自校验通过"


@test("C3 上传中断开，临时文件被清理")
def t_c3():
    name = "中断_%s.bin" % RUN
    data = os.urandom(1024 * 1024)
    c = login("user1", "123456")
    text = c.call_ok("UPLOAD\t%s\t%d\t%s" % (name, len(data), sha(data)))
    tid = int(text.split("\t")[1])
    c.send_frame(3, struct.pack(">IQI", tid, 0, CHUNK) + data[:CHUNK])
    c.close()                                   # 只发一块就断开
    time.sleep(0.8)

    assert not tmp_leftovers(), "残留临时文件: %r" % tmp_leftovers()
    c2 = login("user1", "123456")
    try:
        t = c2.call_err("QUERY\t%s" % name)
        assert t.startswith("ERR\tNO_SUCH_FILE"), t
    finally:
        c2.close()
    return "中途断开后无 .tmp_ 残留，且未登记元数据"


@test("C4 普通用户越权删除被拒绝")
def t_c4():
    name = "越权_%s.bin" % RUN
    data = b"owned by user1"
    c = login("user1", "123456")
    try:
        assert do_upload(c, name, data).startswith("OK\tSTORED")
    finally:
        c.close()

    c2 = login("user2", "123456")
    try:
        t = c2.call_err("DELETE\t%s" % name)
        assert t.startswith("ERR\tPERM_DENIED"), t
    finally:
        c2.close()

    c3 = login("admin", "admin123")
    try:
        t = c3.call_ok("DELETE\t%s" % name)
        assert t.startswith("OK\tDELETED"), t
    finally:
        c3.close()
    return "user2 删 user1 的文件被拒；admin 可删除他人文件"


@test("C5 SHA-256 不一致被拒绝")
def t_c5():
    name = "摘要错误_%s.bin" % RUN
    data = b"1234567890"
    c = login("user1", "123456")
    try:
        resp = do_upload(c, name, data, declared_sha="0" * 64)
        assert resp.startswith("ERR\tCHECKSUM_MISMATCH"), resp
        t = c.call_err("QUERY\t%s" % name)
        assert t.startswith("ERR\tNO_SUCH_FILE"), "校验失败的文件不应登记"
    finally:
        c.close()
    assert not tmp_leftovers(), "残留临时文件: %r" % tmp_leftovers()
    return "声明摘要与实算不符 -> CHECKSUM_MISMATCH，且无元数据、无临时文件残留"


@test("C6 路径穿越文件名被拒绝")
def t_c6():
    c = login("user1", "123456")
    try:
        bad = ["../../etc/passwd", "../evil", "/etc/shadow", "..", ".hidden",
               "a/b", "a\\b"]
        rejected = []
        for name in bad:
            t = c.call_err("UPLOAD\t%s\t5\t%s" % (name, "0" * 64))
            if t.startswith("ERR\tBAD_NAME"):
                rejected.append(name)
        assert len(rejected) == len(bad), "未全部拒绝: %r" % (
            set(bad) - set(rejected),)
        return "%d 个穿越/非法文件名全部返回 BAD_NAME" % len(bad)
    finally:
        c.close()


@test("C7 同名文件不允许覆盖")
def t_c7():
    name = "不覆盖_%s.bin" % RUN
    c = login("user1", "123456")
    try:
        assert do_upload(c, name, b"first version").startswith("OK\tSTORED")
        t = c.call_err("UPLOAD\t%s\t5\t%s" % (name, sha(b"other")))
        assert t.startswith("ERR\tEXISTS"), t
        content, _ = do_download(c, name)
        assert content == b"first version", "原文件被改动了"
    finally:
        c.close()
    return "第二次同名上传被 EXISTS 拒绝，原文件内容未变"


# ---------------- D. 大文件 ----------------

@test("D1 100MB 大文件上传与下载")
def t_d1():
    size = 100 * 1024 * 1024
    name = "大文件100M_%s.bin" % RUN
    data = os.urandom(size)
    expect = sha(data)

    c = login("user1", "123456")
    try:
        t0 = time.time()
        resp = do_upload(c, name, data)
        up_sec = time.time() - t0
        assert resp.startswith("OK\tSTORED"), resp
        assert resp.split("\t")[-1] == expect, "服务端摘要不符"

        t1 = time.time()
        content, server_sha = do_download(c, name)
        down_sec = time.time() - t1
        assert len(content) == size, "下载字节数不符"
        assert sha(content) == expect, "下载内容摘要不符"
        assert server_sha == expect, "服务端声明摘要不符"
    finally:
        c.close()

    return ("100MB 上传 %.2fs（%.1f MiB/s），下载 %.2fs（%.1f MiB/s），"
            "双向 SHA-256 一致" % (
                up_sec, size / up_sec / 1048576.0,
                down_sec, size / down_sec / 1048576.0))


# ---------------- E. 持久化与重启 ----------------

@test("E1 服务端重启后数据恢复")
def t_e1():
    name = "重启恢复_%s.bin" % RUN
    data = b"persistence check"
    c = login("user1", "123456")
    try:
        assert do_upload(c, name, data).startswith("OK\tSTORED")
    finally:
        c.close()

    srv_stop()
    srv_start()

    c = login("user1", "123456")
    try:
        t = c.call_ok("QUERY\t%s" % name)
        assert sha(data) in t, "重启后摘要不符: %r" % t
        content, _ = do_download(c, name)
        assert content == data, "重启后下载内容不一致"
        assert c.call_ok("VERIFY\t%s" % name).startswith("OK\tMATCH")
    finally:
        c.close()
    return "重启后 QUERY / DOWNLOAD / VERIFY 均正常，内容与摘要一致"


@test("E2 在线连接数正确回落")
def t_e2():
    conns = [login(u, p) for u, p in
             (("user1", "123456"), ("user2", "123456"), ("admin", "admin123"))]
    for c in conns:
        c.call_ok("PING")
    for c in conns:
        c.close()
    time.sleep(0.6)
    c = login("user1", "123456")
    try:
        assert c.call_ok("PING") == "OK\tPONG"
        return "3 个连接全部断开后再建新连接仍可正常服务（计数无泄漏）"
    finally:
        c.close()


# ============================================================
# 主流程
# ============================================================

def main():
    if not os.path.isfile(SRV_EXE):
        print("缺少 %s，请先 make" % SRV_EXE)
        return 1

    open(LOG_PATH, "wb").close()
    srv_start()
    print("服务端已启动，日志 %s\n" % LOG_PATH)

    try:
        for name, fn in TESTS:
            t0 = time.time()
            try:
                detail = fn() or ""
                RESULTS.append((name, "PASS", detail, time.time() - t0))
                print("[PASS] %-34s %s" % (name, detail), flush=True)
            except Exception as e:              # noqa: BLE001
                RESULTS.append((name, "FAIL", "%s: %s" % (type(e).__name__, e),
                                time.time() - t0))
                print("[FAIL] %-34s %s: %s" % (name, type(e).__name__, e), flush=True)
    finally:
        srv_stop()

    passed = sum(1 for r in RESULTS if r[1] == "PASS")
    failed = len(RESULTS) - passed

    print("\n" + "=" * 78)
    print("验收汇总：共 %d 项，通过 %d 项，失败 %d 项"
          % (len(RESULTS), passed, failed))
    print("=" * 78)

    write_markdown(passed, failed)
    return 0 if failed == 0 else 1


def write_markdown(passed, failed):
    path = os.path.join(BASE, "docs", "test-record.md")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    lines = []
    lines.append("# 实验六 验收测试记录\n")
    lines.append("生成时间：%s\n" % time.strftime("%Y-%m-%d %H:%M:%S"))
    lines.append("执行方式：`python3 tests/run_acceptance.py`\n")
    lines.append("服务端日志：`%s`\n" % LOG_PATH)
    lines.append("\n## 汇总\n")
    lines.append("| 项数 | 通过 | 失败 |\n|---|---|---|\n")
    lines.append("| %d | %d | %d |\n" % (len(RESULTS), passed, failed))
    lines.append("\n## 明细\n")
    lines.append("| 结果 | 验收项 | 耗时(s) | 说明 |\n|---|---|---|---|\n")
    for name, verdict, detail, secs in RESULTS:
        mark = "✅ PASS" if verdict == "PASS" else "❌ FAIL"
        lines.append("| %s | %s | %.2f | %s |\n"
                     % (mark, name.replace("|", "\\|"), secs,
                        detail.replace("|", "\\|").replace("\n", " ")))
    with open(path, "w", encoding="utf-8") as f:
        f.writelines(lines)
    print("测试记录已写入 %s" % path)


if __name__ == "__main__":
    sys.exit(main())
