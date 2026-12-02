"""tests/test_bridge.py —— 不启动 Tk，单独验证 gui/client_bridge.py

用法：先启动服务端，再
    python3 tests/test_bridge.py
"""

import os
import sys

BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(BASE, "gui"))

from client_bridge import Exp6Client, BridgeError   # noqa: E402

EXE = os.path.join(BASE, "client", "exp6_client")
PAYLOAD = os.path.join(BASE, "tests", "payload.bin")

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


def main():
    progress = []

    def on_progress(done, total):
        progress.append((done, total))

    print("=== gui/client_bridge.py 桥接层测试 ===")
    client = Exp6Client(EXE, "127.0.0.1", 9000, on_progress=on_progress)
    client.start()
    check(client.running(), "启动后客户端进程在运行")

    final, _ = client.call("login user1 123456")
    check(final.startswith("OK\tWELCOME"), "登录 -> %r" % final)

    final, rows = client.call("list")
    check(final.startswith("OK\tCOUNT"), "LIST 终止行 -> %r" % final)
    check(all(r.startswith("FILE\t") for r in rows), "LIST 中间行都是 FILE 行")

    data = os.urandom(300 * 1024)
    with open(PAYLOAD, "wb") as f:
        f.write(data)

    progress.clear()
    final, _ = client.call("upload %s bridge_upload.bin" % PAYLOAD)
    check(final.startswith("OK\tSTORED"), "上传 -> %r" % final[:70])
    check(len(progress) > 0, "上传期间收到 %d 次 PROGRESS 回调" % len(progress))
    check(progress[-1][0] == progress[-1][1], "最后一次进度 done == total")

    final, _ = client.call("verify bridge_upload.bin")
    check(final.startswith("OK\tMATCH"), "校验一致 -> %r" % final[:60])

    out = os.path.join(BASE, "tests", "bridge_download.bin")
    if os.path.exists(out):
        os.unlink(out)
    progress.clear()
    final, _ = client.call("download bridge_upload.bin %s" % out)
    check(final.startswith("OK\tDOWNLOAD"), "下载 -> %r" % final[:70])
    with open(out, "rb") as f:
        back = f.read()
    check(back == data, "下载内容与上传内容逐字节一致")

    final, _ = client.call("delete bridge_upload.bin")
    check(final.startswith("OK\tDELETED"), "删除 -> %r" % final)

    final, _ = client.call("login nosuchuser x")
    check(final.startswith("ERR\t"), "错误登录返回 ERR 行")

    client.stop()
    check(not client.running(), "stop() 后进程已结束")

    for p in (PAYLOAD, out):
        if os.path.exists(p):
            os.unlink(p)

    print("\n汇总: 通过 %d 项, 失败 %d 项" % (ok, fail))
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BridgeError as e:
        print("桥接失败:", e)
        sys.exit(1)
