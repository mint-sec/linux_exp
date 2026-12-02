"""tests/test_mime.py —— 文件类型识别测试

验证三件事：
  1. 魔数嗅探对常见二进制格式是否准确
  2. 改扩展名能不能骗过识别
  3. 从 6 列旧格式升级到 7 列时，历史文件会不会丢
"""

import gzip
import hashlib
import os
import socket
import struct
import subprocess
import sys
import time

BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRV_EXE = os.path.join(BASE, "server", "exp6_server")
DATA_DIR = os.path.join(BASE, "data")
FILES_DIR = os.path.join(BASE, "files")
PORT = 9000
MAGIC = 0x4E465431
CHUNK = 32768
RUN = time.strftime("%H%M%S")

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
    log = open("/tmp/mime_server.log", "ab", buffering=0)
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


class Conn:
    def __init__(self, timeout=20):
        self.s = socket.create_connection(("127.0.0.1", PORT), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass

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

    def recv_frame(self):
        _, t, ln = struct.unpack(">IHI", self.recv_exact(10))
        return t, (self.recv_exact(ln) if ln else b"")

    def call(self, cmd):
        self.send_frame(1, cmd.encode())
        t, body = self.recv_frame()
        return body.decode("utf-8", "replace")


def login():
    c = Conn()
    c.call("LOGIN\tuser1\t123456")
    return c


def upload(c, name, data):
    sh = hashlib.sha256(data).hexdigest()
    resp = c.call("UPLOAD\t%s\t%d\t%s" % (name, len(data), sh))
    assert resp.startswith("OK\t"), resp
    tid = int(resp.split("\t")[1])
    off = 0
    while off < len(data):
        blk = data[off:off + CHUNK]
        c.send_frame(3, struct.pack(">IQI", tid, off, len(blk)) + blk)
        off += len(blk)
    return c.call("UPLOAD_FINISH\t%d" % tid)


def query_mime(c, name):
    resp = c.call("QUERY\t%s" % name)
    if not resp.startswith("OK\tFILE\t"):
        return None
    return resp.split("\t")[-1]


PNG = bytes.fromhex(
    "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489"
    "0000000a49444154789c6360000002000100ffff03000006000557bfabd4"
    "0000000049454e44ae426082")
JPEG = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00" + b"\x00" * 64
TEXT = ("# 实验六说明\n这是一段纯文本。\n" * 20).encode("utf-8")


def main():
    open("/tmp/mime_server.log", "wb").close()
    srv_start()

    c = login()

    print("=== 1. 魔数嗅探 ===")
    cases = [
        ("pic_%s.png" % RUN, PNG, "image/png"),
        ("jpeg_%s.bin" % RUN, JPEG, "image/jpeg"),
        ("gz_%s.dat" % RUN, gzip.compress(b"hello world"), "application/gzip"),
        ("elf_%s.bin" % RUN, open("/bin/ls", "rb").read(4096), "application/x-elf"),
    ]
    for name, data, expect in cases:
        assert upload(c, name, data).startswith("OK\tSTORED")
        got = query_mime(c, name)
        check(got == expect, "%s -> %s（预期 %s）" % (name, got, expect))

    print("\n=== 2. 扩展名映射与启发式 ===")
    upload(c, "readme_%s.md" % RUN, TEXT)
    check(query_mime(c, "readme_%s.md" % RUN) == "text/markdown",
          "readme.md -> text/markdown")

    upload(c, "noext_%s" % RUN, TEXT)
    check(query_mime(c, "noext_%s" % RUN) == "text/plain",
          "无扩展名的纯文本 -> text/plain（靠无 NUL 字节判定）")

    upload(c, "data_%s.json" % RUN, b'{"a":1}')
    check(query_mime(c, "data_%s.json" % RUN) == "application/json",
          "data.json -> application/json")

    print("\n=== 3. 改扩展名能否骗过识别 ===")
    upload(c, "spoof_%s.txt" % RUN, PNG)
    check(query_mime(c, "spoof_%s.txt" % RUN) == "image/png",
          "真实 PNG 改名成 .txt -> 仍识别为 image/png（魔数优先）")

    upload(c, "spoof2_%s.bin" % RUN, JPEG)
    check(query_mime(c, "spoof2_%s.bin" % RUN) == "image/jpeg",
          "真实 JPEG 改名成 .bin -> 仍识别为 image/jpeg")

    print("\n=== 3.5 随机二进制不能被误判成文本 ===")
    # 回归用：这是实测踩到的缺陷。随机数据前 512 字节里常没有 NUL，
    # 早期只判 NUL 的启发式会把它当文本。
    rand = bytes(range(256)) * 4          # 确定性构造，覆盖全部字节值
    upload(c, "rand_%s.bin" % RUN, rand)
    check(query_mime(c, "rand_%s.bin" % RUN) == "application/octet-stream",
          "含全部字节值的二进制 -> application/octet-stream")

    upload(c, "randnoext_%s" % RUN, rand)
    check(query_mime(c, "randnoext_%s" % RUN) == "application/octet-stream",
          "无扩展名的二进制 -> application/octet-stream（不靠扩展名也不误判）")

    print("\n=== 4. 已知局限（记录，不算缺陷）===")
    upload(c, "fake_%s.png" % RUN, TEXT)
    got = query_mime(c, "fake_%s.png" % RUN)
    print("  [INFO] 纯文本命名为 .png -> 识别为 %s" % got)
    print("         （无魔数时信任扩展名，这是有意取舍，见文档）")

    c.close()

    print("\n=== 5. LIST 是否带类型 ===")
    c = login()
    resp = c.call("LIST")
    n = int(resp.split("\t")[2])
    rows = []
    for _ in range(n):
        rows.append(c.recv_frame()[1].decode())
    c.close()
    check(all(len(r.split("\t")) == 8 for r in rows),
          "LIST 每行 8 个字段（含 mime），共 %d 行" % len(rows))

    print("\n=== 6. 重启后类型不丢 ===")
    srv_stop()
    srv_start()
    c = login()
    check(query_mime(c, "pic_%s.png" % RUN) == "image/png",
          "重启后 QUERY 仍返回 image/png")
    c.close()

    print("\n=== 7. 6 列旧格式兼容 ===")
    srv_stop()
    # 手工造一条旧格式元数据（没有 mime 列）+ 对应物理文件
    old_id = 9001
    old_name = "oldformat_%s.png" % RUN
    with open(os.path.join(FILES_DIR, "%d.dat" % old_id), "wb") as f:
        f.write(PNG)
    sha = hashlib.sha256(PNG).hexdigest()
    with open(os.path.join(DATA_DIR, "files.txt"), "a", encoding="utf-8") as f:
        f.write("%d\t%s\t%d\t%s\tuser1\t1700000000\n"
                % (old_id, old_name, len(PNG), sha))
    srv_start()
    c = login()
    got = query_mime(c, old_name)
    check(got == "image/png",
          "6 列旧记录被接受，mime 由魔数补出 -> %s" % got)
    c.close()

    srv_stop()
    print("\n汇总: 通过 %d 项, 失败 %d 项" % (ok, fail))
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    finally:
        srv_stop()
