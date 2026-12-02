"""boundary.py —— 边界用例的执行器（不含界面）

每个用例都是**真跑**：真 ./ipc_init、真 ./sender、真 ./receiver。
所有尺寸（SLOT_DATA / SLOT_COUNT / MSG_MAX）都从 shmipc.h 读出来算，
所以以后把规格改成 64 × 4096，这个文件一行都不用动。

供 sender_gui.py 调用；也可以单独跑来看表格：
    python3 gui/boundary.py
"""
import os
import re
import subprocess
import sys
import tempfile
import time

BASE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(BASE)
IPC_INIT = os.path.join(PROJ, "ipc_init")
SENDER = os.path.join(PROJ, "sender")
RECEIVER = os.path.join(PROJ, "receiver")
DEMO08 = os.path.join(PROJ, "08_no_sync_demo")
HEADER = os.path.join(PROJ, "shmipc.h")

TMP = tempfile.mkdtemp(prefix="shmipc_bt_")
DEVNULL = subprocess.DEVNULL


# ---------------------------------------------------------------- 读规格
def read_spec():
    txt = open(HEADER, encoding="utf-8").read()

    def num(name):
        m = re.search(r"#define\s+%s\s+(\d+)\s*$" % name, txt, re.M)
        return int(m.group(1)) if m else None

    slot_size = num("SLOT_SIZE")
    slot_count = num("SLOT_COUNT")
    slot_head = num("SLOT_HEAD")
    m = re.search(r"#define\s+MSG_MAX\s+\((\d+)u\s*\*\s*(\d+)u\)", txt)
    msg_max = int(m.group(1)) * int(m.group(2)) if m else 1024 * 1024
    return {
        "slot_size": slot_size,
        "slot_count": slot_count,
        "slot_data": slot_size - slot_head,
        "msg_max": msg_max,
    }


# ---------------------------------------------------------------- 小工具
def _init():
    try:
        r = subprocess.run([IPC_INIT], capture_output=True, text=True, timeout=20)
        return r.returncode == 0, ((r.stdout or "") + (r.stderr or "")).strip()
    except Exception as e:                              # noqa: BLE001
        return False, repr(e)


def _stop(p):
    if p is None:
        return
    if p.poll() is None:
        p.terminate()
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


# ---------------------------------------------------------------- 各类用例
def _text_case(n):
    """发一条 n 字节的文本，看接收端原样收回。"""
    ok0, out0 = _init()
    if not ok0:
        return False, "ipc_init 失败", out0

    src = os.path.join(TMP, "t_in.txt")
    dst = os.path.join(TMP, "t_out.txt")
    with open(src, "wb") as f:
        f.write(b"A" * n + b"\n")
    if os.path.exists(dst):
        os.remove(dst)

    fout = open(dst, "wb")
    rx = subprocess.Popen([RECEIVER, "--raw"], stdout=fout, stderr=DEVNULL)
    time.sleep(0.3)
    try:
        with open(src, "rb") as fin:
            tx = subprocess.run([SENDER], stdin=fin, capture_output=True, timeout=180)
        rc = tx.returncode
    except subprocess.TimeoutExpired:
        _stop(rx)
        fout.close()
        return False, "sender 超时", ""

    for _ in range(80):                       # 等接收端把这条收完
        if os.path.getsize(dst) >= n + 1:
            break
        time.sleep(0.1)
    _stop(rx)
    fout.close()

    got = open(dst, "rb").read()
    want = b"A" * n + b"\n"
    ok = (rc == 0 and got == want)
    actual = "sender 退出码 %d，收回 %d 字节" % (rc, len(got))
    detail = "期望 %d 字节（内容相同）\n实际 %d 字节" % (len(want), len(got))
    if not ok:
        detail += "\n前 40 字节：%r" % got[:40]
    return ok, actual, detail


def _over_case(msg_max):
    """超过单条上限必须被拒绝。"""
    ok0, out0 = _init()
    if not ok0:
        return False, "ipc_init 失败", out0
    src = os.path.join(TMP, "over.txt")
    with open(src, "wb") as f:
        f.write(b"X" * (msg_max + 1) + b"\n")
    with open(src, "rb") as fin:
        tx = subprocess.run([SENDER], stdin=fin, capture_output=True, timeout=60)
    ok = tx.returncode != 0
    err = (tx.stderr or b"").decode("utf-8", "replace").strip().splitlines()
    actual = "sender 退出码 %d" % tx.returncode
    detail = ("退出码非 0 = 拒绝发送，符合预期\n" if ok else "竟然发送成功，不符合预期\n")
    if err:
        detail += "sender 的输出：\n  " + "\n  ".join(err[:3])
    return ok, actual, detail


def _file_case(n):
    """按块发一个 n 字节的文件，接收端落盘后逐字节比对。"""
    ok0, out0 = _init()
    if not ok0:
        return False, "ipc_init 失败", out0

    src = os.path.join(TMP, "f_src.bin")
    dst = os.path.join(TMP, "f_dst.bin")
    with open(src, "wb") as f:
        f.write(os.urandom(n))
    if os.path.exists(dst):
        os.remove(dst)

    rx = subprocess.Popen([RECEIVER, "--out", dst], stdout=DEVNULL, stderr=DEVNULL)
    time.sleep(0.3)
    tx = subprocess.run([SENDER, "--file", src], capture_output=True, timeout=300)
    try:
        rx.wait(timeout=120)
    except subprocess.TimeoutExpired:
        _stop(rx)

    same = os.path.exists(dst) and os.path.getsize(dst) == n
    if same:
        same = open(dst, "rb").read() == open(src, "rb").read()
    actual = "落盘 %d 字节" % (os.path.getsize(dst) if os.path.exists(dst) else -1)
    detail = "原文件 %d 字节\n落盘 %d 字节\n%s" % (
        n, os.path.getsize(dst) if os.path.exists(dst) else -1,
        "逐字节一致" if same else "内容不一致")
    return (tx.returncode == 0 and same), actual, detail


def _block_sender(slot_count):
    """没有接收端时，发送端写满就该睡住，而不是覆盖或报错。"""
    ok0, out0 = _init()
    if not ok0:
        return False, "ipc_init 失败", out0

    lines = "".join("%d\n" % i for i in range(1, slot_count + 6))
    p = subprocess.Popen([SENDER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)
    try:
        p.stdin.write(lines)
        p.stdin.flush()
    except (BrokenPipeError, ValueError):
        pass

    time.sleep(1.0)
    alive = p.poll() is None
    stat = ""
    if alive:
        r = subprocess.run(["ps", "-o", "stat=", "-p", str(p.pid)],
                           capture_output=True, text=True)
        stat = r.stdout.strip()
    blocked = alive and stat.startswith("S")
    _stop(p)
    actual = "线程状态 %s" % (stat or "已退出") if alive else "发送端已退出"
    detail = ("发了 %d 条，环只有 %d 格：第 %d 条时领不到空位，进程睡在 semop 里（STAT=S）\n"
              "这正是“缓冲区满时发送端阻塞”的要求。\n"
              "杀掉它不会泄漏令牌：它是在等，手里没拿东西。"
              % (slot_count + 5, slot_count, slot_count + 1))
    return blocked, actual, detail


def _block_receiver():
    """没有发送端时，接收端就该睡在等消息上。"""
    ok0, out0 = _init()
    if not ok0:
        return False, "ipc_init 失败", out0
    r = subprocess.run(["timeout", "1", RECEIVER, "--raw"],
                       capture_output=True, timeout=20)
    ok = r.returncode == 124
    actual = "退出码 %d" % r.returncode
    detail = ("124 表示被 timeout 掐断 —— 它一直睡在 P(SEM_USED) 上。\n"
              if ok else "没有按预期阻塞。")
    return ok, actual, detail


def _overwrite(slot_count):
    """反面教材：跳过信号量直接写，看覆盖和漏读。"""
    r = subprocess.run([DEMO08], capture_output=True, text=True, timeout=60)
    slots, read = {}, []
    for line in r.stdout.splitlines():
        m = re.search(r"读到 槽\s*(\d+)\s*=\s*msg\s*(\d+)", line)
        if m:
            read.append(int(m.group(2)))
            continue
        m = re.match(r"\s*槽\s*(\d+)\s*=\s*msg\s*(\d+)", line)
        if m:
            slots[int(m.group(1))] = int(m.group(2))
    ok = len(slots) == slot_count and len(read) < slot_count
    write_count = slot_count + 6
    actual = "槽里 %d 条，老办法只读到 %d 条" % (len(slots), len(read))
    detail = ("绕圈过程（tail 从 0 一直走到 %d，每 %d 步回头一次）：\n  "
              % (write_count % slot_count, slot_count))
    detail += "  ".join("槽%d=%s" % (i, slots.get(i, "空")) for i in range(slot_count))
    detail += ("\n\n写了 %d 条，被覆盖 %d 条；剩下 %d 条躺在槽里，"
               "但 head=%d 走到 tail 不经过它们，永远取不到。\n"
               "对照：正常收发时第 %d 条会睡住等空位，一条都不会被覆盖。"
               % (write_count, write_count - slot_count,
                  slot_count - len(read), 0, slot_count + 1))
    return ok, actual, detail


# ---------------------------------------------------------------- 用例清单
def build_cases(spec=None):
    spec = spec or read_spec()
    d = spec["slot_data"]
    sc = spec["slot_count"]
    mm = spec["msg_max"]

    cases = [
        dict(key="t0", name="空消息（0 字节）", inp="0 字节 + 换行",
             expect="收到 1 条、0 字节",
             why="空消息必须是“一条真实的消息”，不能和“没有消息”混为一谈。\n"
                 "接收端收到它 len=0；而“没有消息”会让接收端一直睡在 P(SEM_USED) 上。",
             run=lambda s: _text_case(0)),
        dict(key="t1", name="1 字节", inp="1 字节",
             expect="收到 1 条、1 字节",
             why="最小非空消息，验证分片公式 ceil(len/SLOT_DATA) 在 len<SLOT_DATA 时是 1 片。",
             run=lambda s: _text_case(1)),
        dict(key="td1", name="%d 字节 = 一片差 1" % (d - 1), inp="%d 字节" % (d - 1),
             expect="收到 1 条",
             why="差 1 字节满一片，是“仍然只有一片”的上边界。",
             run=lambda s: _text_case(d - 1)),
        dict(key="td", name="%d 字节 = 正好一片" % d, inp="%d 字节" % d,
             expect="收到 1 条",
             why="正好填满一个槽的数据区，不多不少 —— 最容易在 len 上算错一字节的地方。",
             run=lambda s: _text_case(d)),
        dict(key="tp1", name="%d 字节 = 跨两片" % (d + 1), inp="%d 字节" % (d + 1),
             expect="收到 1 条",
             why="多出 1 字节就必须分成两片，第二片只有 1 字节。\n"
                 "这里最容易出现“最后一片少读/多读 1 字节”的 off-by-one。",
             run=lambda s: _text_case(d + 1)),
        dict(key="t2d", name="%d 字节 = 正好两片" % (2 * d), inp="%d 字节" % (2 * d),
             expect="收到 1 条",
             why="两片都满，没有“零头”。用来验证 frag_cnt 与实际片数一致。",
             run=lambda s: _text_case(2 * d)),
        dict(key="t10d", name="%d 字节 = 十条一片的量" % (10 * d), inp="%d 字节" % (10 * d),
             expect="收到 1 条",
             why="片数 = 10，验证多片拼接顺序（frag_idx 归位）在跨多片时正确。",
             run=lambda s: _text_case(10 * d)),
        dict(key="over", name="超限 %d 字节" % (mm + 1), inp="%d 字节（上限+1）" % (mm + 1),
             expect="sender 拒绝，退出码非 0",
             why="单条上限是 MSG_MAX。超过必须明确拒绝，不能静默截断。",
             run=lambda s: _over_case(mm)),
        dict(key="f0", name="文件 0 字节", inp="空文件", expect="落盘 0 字节",
             why="空文件只发一个“结束标记”，接收端要建出 0 字节文件并且正常退出（不能死等）。",
             run=lambda s: _file_case(0)),
        dict(key="f64k", name="文件 65536 字节（正好一块）",
             inp="65536 字节", expect="落盘一致",
             why="发送端每块 64 KiB。正好整除时最后一块是满的，没有零头块。",
             run=lambda s: _file_case(65536)),
        dict(key="f64k1", name="文件 65537 字节（一块+1）",
             inp="65537 字节", expect="落盘一致",
             why="多出 1 字节就多一个“只有 1 字节的零头块”，最容易丢尾字节。",
             run=lambda s: _file_case(65537)),
        dict(key="blk_tx", name="满时：发送端阻塞",
             inp="无接收端，发 %d 条" % (sc + 5), expect="进程睡在 semop 里",
             why="环只有 %d 格。没有接收端时，第 %d 条领不到空位就该睡住，\n"
                 "而不是覆盖已有数据或报错 —— 这是要求 5。" % (sc, sc + 1),
             run=lambda s: _block_sender(sc)),
        dict(key="blk_rx", name="空时：接收端阻塞", inp="无发送端",
             expect="一直睡到被 timeout 杀掉",
             why="没有消息时接收端睡在 P(SEM_USED) 上，不是“返回 0 条然后退出” —— 这是要求 6。",
             run=lambda s: _block_receiver()),
        dict(key="wrap", name="绕圈覆盖（反面教材）",
             inp="跳过信号量连写 %d 条" % (sc + 6), expect="能看到覆盖 + 漏读",
             why="故意不用信号量。写满后继续写会顶掉最旧的，而且老办法\n"
                 "while (head != tail) 还会漏读 —— 这就是必须上信号量的理由。",
             run=lambda s: _overwrite(sc)),
    ]
    return cases


def run_all(emit, stop=None):
    """依次跑所有用例；每跑完一个就 emit(结果字典)。"""
    spec = read_spec()
    cases = build_cases(spec)
    for i, case in enumerate(cases, 1):
        if stop is not None and stop():
            return
        emit(dict(no=i, state="running", name=case["name"],
                  inp=case["inp"], expect=case["expect"]))
        t0 = time.time()
        try:
            ok, actual, detail = case["run"](spec)
        except Exception as e:                          # noqa: BLE001
            ok, actual, detail = False, "运行异常", repr(e)
        emit(dict(no=i, state="done", ok=ok, name=case["name"],
                  inp=case["inp"], expect=case["expect"], actual=actual,
                  detail=case["why"] + "\n\n" + detail,
                  seconds=round(time.time() - t0, 1)))


# ---------------------------------------------------------------- 单独运行
if __name__ == "__main__":
    spec = read_spec()
    print("规格：槽 %d × %d 字节（单槽数据 %d，单条上限 %d）\n"
          % (spec["slot_count"], spec["slot_size"], spec["slot_data"], spec["msg_max"]))
    rows = []
    def show(r):
        if r["state"] == "done":
            rows.append(r["ok"])
            print("%-3d %-4s %-34s %s" % (r["no"], "PASS" if r["ok"] else "FAIL",
                                          r["name"], r["actual"]))
    run_all(show)
    print("\n通过 %d / %d" % (sum(rows), len(rows)))
    sys.exit(0 if all(rows) else 1)
