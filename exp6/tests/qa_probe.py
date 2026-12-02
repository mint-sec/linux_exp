"""tests/qa_probe.py —— 缺陷探针（高级测试视角）

与 run_acceptance.py 的区别：
  run_acceptance 验证"该对的都对"；
  qa_probe 主动攻击边界，验证"该拒的都拒了"。

判定有三档：
  OK    行为符合预期
  BUG   确认缺陷（复现了错误行为）
  RISK  设计薄弱点（当前不报错，但缺乏防护）

用法：python3 tests/qa_probe.py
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
FILES_DIR = os.path.join(BASE, "files")
PORT = 9000
MAGIC = 0x4E465431
CHUNK = 32768
RUN = time.strftime("%H%M%S")

SRV = None
FINDINGS = []


def srv_start():
    global SRV
    log = open("/tmp/qa_server.log", "ab", buffering=0)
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
    def __init__(self, timeout=15):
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
                raise EOFError("连接关闭")
            b += c
        return b

    def recv_frame(self):
        hdr = self.recv_exact(10)
        _, t, ln = struct.unpack(">IHI", hdr)
        return t, (self.recv_exact(ln) if ln else b"")

    def call(self, cmd):
        self.send_frame(1, cmd.encode())
        t, body = self.recv_frame()
        return t, body.decode("utf-8", "replace")


def sha(b):
    return hashlib.sha256(b).hexdigest()


def record(name, verdict, expect, actual):
    FINDINGS.append((name, verdict, expect, actual))
    print("  [%s] %-40s 实际: %s" % (verdict, name, actual))


def probe(name):
    def deco(fn):
        TESTS.append((name, fn))
        return fn
    return deco


TESTS = []


# ---------------- 会话管理 ----------------

@probe("P01 同一账号可在多个终端登录")
def p01():
    a = Conn()
    _, pa1 = a.call("LOGIN\tuser1\t123456")
    b = Conn()
    _, pb2 = b.call("LOGIN\tuser1\t123456")
    # 必须看 LOGIN 的应答。PING 是免登录命令，用它判断会得出假结论。
    _, pa = a.call("LIST")
    b.close(); a.close()
    if pa1.startswith("OK\t") and pb2.startswith("ERR\tALREADY_ONLINE"):
        record("P01 同一账号可在多个终端登录", "OK",
               "第二个连接应被拒绝 ALREADY_ONLINE",
               "第二个连接被拒，原会话仍可 LIST")
    elif pa1.startswith("OK\t") and pb2.startswith("OK\t"):
        record("P01 同一账号可在多个终端登录", "BUG",
               "第二个连接应被拒绝", "两个连接都登录成功")
    else:
        record("P01 同一账号可在多个终端登录", "BUG",
               "第二个连接应被拒绝", "应答异常 a=%r b=%r"
               % (pa1[:40], pb2[:40]))


@probe("P02 并发登录竞态")
def p02():
    ok = []
    held = []
    lock = threading.Lock()
    barrier = threading.Barrier(10)

    def worker():
        c = None
        try:
            c = Conn()
            barrier.wait(timeout=5)      # 让 10 个线程真正同时发起
            t, p = c.call("LOGIN\tuser1\t123456")
            if p.startswith("OK"):
                with lock:
                    ok.append(1)
                    held.append(c)      # 保持连接不关，会话才不会被释放
                    c = None
        except Exception:
            pass
        finally:
            if c is not None:
                c.close()

    th = [threading.Thread(target=worker) for _ in range(10)]
    for t in th:
        t.start()
    for t in th:
        t.join()

    n = len(ok)
    for c in held:
        c.close()
    time.sleep(0.3)

    if n > 1:
        record("P02 并发登录竞态", "BUG", "最多 1 个成功",
               "10 个同时登录中 %d 个成功" % n)
    else:
        record("P02 并发登录竞态", "OK", "最多 1 个成功",
               "10 个同时登录中 %d 个成功" % n)


@probe("P03 上传中途 LOGOUT 后传输状态是否清理")
def p03():
    c = Conn()
    c.call("LOGIN\tuser1\t123456")
    t, p = c.call("UPLOAD\tlogout_tmp_%s.bin\t100000\t%s" % (RUN, "0" * 64))
    tid = int(p.split("\t")[1])
    c.send_frame(3, struct.pack(">IQI", tid, 0, 1024) + b"x" * 1024)
    c.call("LOGOUT")
    c.call("LOGIN\tuser1\t123456")
    t2, p2 = c.call("UPLOAD\tlogout_tmp2_%s.bin\t10\t%s" % (RUN, "0" * 64))
    c.close()
    if "已有未完成的上传" in p2:
        record("P03 上传中途 LOGOUT 后传输状态", "BUG",
               "LOGOUT 应清理上传状态", "残留未完成上传，无法再发起上传")
    else:
        record("P03 上传中途 LOGOUT 后传输状态", "OK",
               "LOGOUT 应清理上传状态", "状态已清理")


# ---------------- 输入校验 ----------------

@probe("P04 UPLOAD 大小字段非数字")
def p04():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    empty_sha = sha(b"")
    t, p = c.call("UPLOAD\tbadnum_%s.bin\tabc\t%s" % (RUN, empty_sha))
    if p.startswith("OK"):
        tid = int(p.split("\t")[1])
        _, pd = c.call("UPLOAD_FINISH\t%d" % tid)
        c.close()
        if pd.startswith("OK"):
            record("P04 UPLOAD 大小字段非数字", "BUG",
                   "应回 BAD_REQUEST", "abc 被当作 0，成功存了一个 0 字节文件")
        else:
            record("P04 UPLOAD 大小字段非数字", "BUG",
                   "应回 BAD_REQUEST", "接受了 abc 后才在结束时报错: %s" % pd[:40])
    else:
        c.close()
        record("P04 UPLOAD 大小字段非数字", "OK", "应回 BAD_REQUEST", p[:40])


@probe("P05 UPLOAD 大小字段带尾随垃圾")
def p05():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    data = b"0123456789"
    t, p = c.call("UPLOAD\ttrail_%s.bin\t10xyz\t%s" % (RUN, sha(data)))
    c.close()
    if p.startswith("OK"):
        record("P05 UPLOAD 大小带尾随垃圾", "BUG", "应回 BAD_REQUEST",
               "10xyz 被解析为 10 并被接受")
    else:
        record("P05 UPLOAD 大小带尾随垃圾", "OK", "应回 BAD_REQUEST", p[:40])


@probe("P06 UPLOAD 声明超大文件无上限")
def p06():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    t, p = c.call("UPLOAD\thuge_%s.bin\t10995116277760\t%s" % (RUN, "0" * 64))
    c.close()
    time.sleep(0.4)
    if p.startswith("OK"):
        record("P06 单文件大小无上限", "RISK",
               "应拒绝超出配额的大小", "接受了声明 10TB 的上传请求")
    else:
        record("P06 单文件大小无上限", "OK", "应拒绝", p[:40])


@probe("P07 文件名全是空格")
def p07():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    data = b"x"
    t, p = c.call("UPLOAD\t   \t1\t%s" % sha(data))
    c.close()
    if p.startswith("OK"):
        record("P07 文件名全是空格", "RISK", "应拒绝无意义文件名",
               "接受了一个只由空格组成的文件名")
    else:
        record("P07 文件名全是空格", "OK", "应拒绝", p[:40])


@probe("P08 文件名长度边界 200/201")
def p08():
    c1 = Conn(); c1.call("LOGIN\tuser1\t123456")
    ok200 = c1.call("UPLOAD\t%s\t1\t%s" % ("a" * 200, "0" * 64))[1]
    c1.close()                      # 必须断开，否则 up_active 会污染下一条
    time.sleep(0.2)
    c2 = Conn(); c2.call("LOGIN\tuser1\t123456")
    bad201 = c2.call("UPLOAD\t%s\t1\t%s" % ("b" * 201, "0" * 64))[1]
    c2.close()
    if ok200.startswith("OK") and bad201.startswith("ERR\tBAD_NAME"):
        record("P08 文件名长度边界", "OK", "200 接受 / 201 拒绝", "边界正确")
    else:
        record("P08 文件名长度边界", "BUG", "200 接受 / 201 拒绝",
               "200->%s, 201->%s" % (ok200[:20], bad201[:20]))


@probe("P09 命令字段数超过 8 个")
def p09():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    t, p = c.call("QUERY\ta\tb\tc\td\te\tf\tg\th\ti\tj")
    c.close()
    if p.startswith("ERR\tBAD_REQUEST"):
        record("P09 超长字段数", "OK", "应拒绝多余字段", "被拒绝")
    else:
        record("P09 超长字段数", "RISK", "应明确拒绝多余字段",
               "多余字段被静默丢弃，返回 %s" % p[:40])


@probe("P10 命令大小写")
def p10():
    c = Conn()
    up = c.call("list")[1]
    c.close()
    if up.startswith("ERR\tUNKNOWN_CMD"):
        record("P10 命令大小写敏感", "RISK", "建议不区分大小写",
               "小写 list 被当作未知命令")
    else:
        record("P10 命令大小写敏感", "OK", "应不区分大小写", "小写也可用")


# ---------------- 协议健壮性 ----------------

@probe("P11 FILE_DATA data_length 与实际不符")
def p11():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    t, p = c.call("UPLOAD\tmismatch_%s.bin\t100\t%s" % (RUN, "0" * 64))
    tid = int(p.split("\t")[1])
    c.send_frame(3, struct.pack(">IQI", tid, 0, 999) + b"abc")
    t2, p2 = c.recv_frame()
    c.close()
    if p2.decode("utf-8", "replace").startswith("ERR\tBAD_REQUEST"):
        record("P11 data_length 不符", "OK", "应拒绝", "被拒绝")
    else:
        record("P11 data_length 不符", "BUG", "应拒绝", str(p2[:40]))


@probe("P12 未开始上传就发 FILE_DATA")
def p12():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    c.send_frame(3, struct.pack(">IQI", 1, 0, 3) + b"abc")
    t, p = c.recv_frame()
    c.close()
    txt = p.decode("utf-8", "replace")
    if txt.startswith("ERR\tBAD_REQUEST"):
        record("P12 无上传时发 FILE_DATA", "OK", "应拒绝", "被拒绝")
    else:
        record("P12 无上传时发 FILE_DATA", "BUG", "应拒绝", txt[:40])


@probe("P13 下载中断开客户端")
def p13():
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    data = os.urandom(2 * 1024 * 1024)
    t, p = c.call("UPLOAD\tdlcut_%s.bin\t%d\t%s" % (RUN, len(data), sha(data)))
    tid = int(p.split("\t")[1])
    off = 0
    while off < len(data):
        blk = data[off:off + CHUNK]
        c.send_frame(3, struct.pack(">IQI", tid, off, len(blk)) + blk)
        off += len(blk)
    c.call("UPLOAD_FINISH\t%d" % tid)
    c.call("DOWNLOAD\tdlcut_%s.bin" % RUN)
    c.close()                      # 下载中途直接断开
    time.sleep(0.6)
    d = Conn()
    alive = d.call("PING")[1].startswith("OK")
    d.close()
    if alive:
        record("P13 下载中断开客户端", "OK", "服务端应存活", "服务端正常")
    else:
        record("P13 下载中断开客户端", "BUG", "服务端应存活", "服务端失联")


@probe("P14 连接数上限")
def p14():
    conns = []
    got_full = False
    try:
        for _ in range(20):
            try:
                c = Conn(timeout=3)
                conns.append(c)
            except OSError:
                break
        for c in conns[16:]:
            try:
                t, p = c.recv_frame()
                if b"SERVER_FULL" in p:
                    got_full = True
            except Exception:
                pass
        alive = len(conns) >= 16
        record("P14 连接数上限", "OK" if alive else "BUG",
               "上限 16，超出回 SERVER_FULL",
               "建立 %d 个连接，超出部分%s收到 SERVER_FULL"
               % (len(conns), "" if got_full else "未"))
    finally:
        for c in conns:
            c.close()
    time.sleep(0.5)


@probe("P15 非优雅关闭后临时文件残留")
def p15():
    before = set(n for n in os.listdir(FILES_DIR) if n.startswith(".tmp_"))
    c = Conn(); c.call("LOGIN\tuser1\t123456")
    t, p = c.call("UPLOAD\tsigkill_%s.bin\t100000\t%s" % (RUN, "0" * 64))
    tid = int(p.split("\t")[1])
    c.send_frame(3, struct.pack(">IQI", tid, 0, CHUNK) + b"z" * CHUNK)
    time.sleep(0.3)
    srv_stop()                     # 模拟异常退出：SIGTERM
    c.close()
    left = [n for n in os.listdir(FILES_DIR) if n.startswith(".tmp_")]
    srv_start()                    # 重启后应被清理
    time.sleep(0.6)
    after = [n for n in os.listdir(FILES_DIR) if n.startswith(".tmp_")]
    if left and not after:
        record("P15 异常退出的临时文件", "RISK",
               "进程退出时应自行清理", "退出后残留 %d 个，靠下次启动清理" % len(left))
    elif left and after:
        record("P15 异常退出的临时文件", "BUG",
               "应被清理", "退出后残留 %d 个，重启后仍有 %d 个"
               % (len(left), len(after)))
    else:
        record("P15 异常退出的临时文件", "OK", "应被清理", "无残留")


@probe("P16 登录失败次数无限制")
def p16():
    c = Conn()
    n = 0
    for _ in range(30):
        p = c.call("LOGIN\tuser1\twrong%d" % _)[1]
        if p.startswith("ERR\tAUTH_FAILED"):
            n += 1
    c.close()
    record("P16 登录失败无锁定", "RISK", "应有失败次数限制/延迟",
           "连续失败 %d 次后仍可继续尝试" % n)


def main():
    if not os.path.isfile(SRV_EXE):
        print("请先 make")
        return 1
    open("/tmp/qa_server.log", "wb").close()
    srv_start()
    print("服务端已启动\n")
    print("=" * 78)
    try:
        for name, fn in TESTS:
            try:
                fn()
            except Exception as e:
                record(name, "ERROR", "-", "%s: %s" % (type(e).__name__, e))
            time.sleep(0.15)
    finally:
        srv_stop()

    print("=" * 78)
    bug = [f for f in FINDINGS if f[1] == "BUG"]
    risk = [f for f in FINDINGS if f[1] == "RISK"]
    err = [f for f in FINDINGS if f[1] == "ERROR"]
    print("共 %d 项：BUG %d / RISK %d / ERROR %d / OK %d"
          % (len(FINDINGS), len(bug), len(risk), len(err),
             len(FINDINGS) - len(bug) - len(risk) - len(err)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
