"""tests/gui_shots.py —— 驱动真实 GUI 走一遍主要业务并截图

这不是模拟界面：它 import 真实的 gui/app.py，用程序方式填写登录框、
点登录、发上传/下载命令，然后在关键节点调用 scrot 抓图。

唯一被绕开的是文件选择/确认对话框（filedialog/askyesno 是模态的，
会阻塞事件循环），改为直接提交等价命令。

用法：
    Xvfb :99 -screen 0 1280x820x24 &
    DISPLAY=:99 python3 tests/gui_shots.py
"""

import os
import subprocess
import sys

BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(BASE, "gui"))

import tkinter as tk                       # noqa: E402
import app as gui_app                      # noqa: E402

SHOTS = "/tmp/shots"
DEMO = "/tmp/demo20m.bin"
OUT = os.path.join(SHOTS, "downloaded.bin")


def shot(name):
    path = os.path.join(SHOTS, name)
    subprocess.run(["scrot", path], check=False)
    size = os.path.getsize(path) if os.path.exists(path) else 0
    print("[shot] %s  %d bytes" % (path, size), flush=True)


def main():
    os.makedirs(SHOTS, exist_ok=True)
    if not os.path.exists(DEMO):
        print("缺少测试文件", DEMO)
        return 1

    root = tk.Tk()
    application = gui_app.App(root)
    root.lift()
    root.focus_force()

    root.after(500, lambda: shot("01_login.png"))
    root.after(600, lambda: (
        application.v_host.set("127.0.0.1"),
        application.v_port.set("9000"),
        application.v_user.set("user1"),
        application.v_pass.set("123456"),
        application._do_login(),
    ))

    root.after(4000, lambda: shot("02_main_list.png"))
    root.after(4300, lambda: application._submit("upload %s demo20m.bin" % DEMO, "上传"))
    root.after(5600, lambda: shot("03_uploading.png"))
    root.after(11000, lambda: shot("04_upload_done.png"))
    root.after(11300, lambda: application._submit("download demo20m.bin %s" % OUT, "下载"))
    root.after(18000, lambda: shot("05_download_done.png"))
    root.after(18500, lambda: application._submit("list", "刷新列表"))
    root.after(19500, lambda: shot("06_list_refreshed.png"))
    root.after(20500, root.destroy)

    root.mainloop()
    print("GUI 演示结束")
    return 0


if __name__ == "__main__":
    sys.exit(main())
