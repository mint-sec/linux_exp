"""sender_gui.py —— 发送端的图形界面（Tkinter）

分工（写报告要说明的一点）：
    本文件只做界面：文本框、按钮、日志。
    真正的共享内存 / 信号量 / 分片全在 C 程序 ../sender 里，
    这里通过 subprocess 启动它，并往它的 stdin 写文本。
    Python 一行 IPC 代码都没有。

用法：
    cd ~/linux_exp/exp5/sysv
    python3 gui/sender_gui.py

按键：
    Enter        把输入框里的内容按行发送，发完清空
    Shift+Enter  在输入框里换行（这样能一次发多行）
"""
import os
import sys
import tkinter as tk
from tkinter import filedialog, messagebox

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sender_client import SenderProcess, run_once   # noqa: E402

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(BASE_DIR)
SENDER = os.path.join(PROJ_DIR, "sender")
IPC_INIT = os.path.join(PROJ_DIR, "ipc_init")


class SenderApp:
    def __init__(self, root):
        self.root = root
        self.text_sender = SenderProcess(SENDER)
        self.file_job = None
        self.stopped = False

        root.title("实验5 发送端 —— Python 界面 + C 收发核心")
        root.geometry("820x620")
        self._build_ui()
        self._start_text_sender()
        root.protocol("WM_DELETE_WINDOW", self._on_close)
        root.after(120, self._tick)

    # ---------------- 界面 ----------------
    def _build_ui(self):
        self.status = tk.Label(self.root, anchor="w", relief="sunken",
                               text="sender 未启动")
        self.status.pack(fill="x", padx=6, pady=(6, 2))

        tk.Label(self.root, text="要发送的文本（Enter 发送，Shift+Enter 换行）：",
                 anchor="w").pack(fill="x", padx=6)

        box = tk.Frame(self.root)
        box.pack(fill="both", expand=True, padx=6)
        self.input = tk.Text(box, height=7, wrap="none")
        self.input.pack(side="left", fill="both", expand=True)
        sb1 = tk.Scrollbar(box, command=self.input.yview)
        sb1.pack(side="right", fill="y")
        self.input.config(yscrollcommand=sb1.set)

        btns = tk.Frame(self.root)
        btns.pack(fill="x", padx=6, pady=4)
        self.btn_send = tk.Button(btns, text="发送", width=10, command=self.send_text)
        self.btn_send.pack(side="left")
        self.btn_file = tk.Button(btns, text="发送文件…", width=12, command=self.send_file)
        self.btn_file.pack(side="left", padx=6)
        self.btn_init = tk.Button(btns, text="初始化 IPC", width=12, command=self.init_ipc)
        self.btn_init.pack(side="left")
        self.btn_clear = tk.Button(btns, text="清空日志", width=10, command=self.clear_log)
        self.btn_clear.pack(side="left", padx=6)

        tk.Label(self.root, text="日志：", anchor="w").pack(fill="x", padx=6)

        logbox = tk.Frame(self.root)
        logbox.pack(fill="both", expand=True, padx=6, pady=(0, 6))
        self.log = tk.Text(logbox, height=12, wrap="none", state="disabled")
        self.log.pack(side="left", fill="both", expand=True)
        sb2 = tk.Scrollbar(logbox, command=self.log.yview)
        sb2.pack(side="right", fill="y")
        self.log.config(yscrollcommand=sb2.set)

        self.input.bind("<Return>", self._on_return)
        self.input.bind("<Shift-Return>", self._on_shift_return)

    # ---------------- 按键 ----------------
    def _on_return(self, _event):
        self.send_text()
        return "break"                  # 别让 Text 再插一个换行

    def _on_shift_return(self, _event):
        self.input.insert("insert", "\n")
        return "break"

    # ---------------- 日志 ----------------
    def clear_log(self):
        self.log.config(state="normal")
        self.log.delete("1.0", "end")
        self.log.config(state="disabled")

    def append(self, msg):
        self.log.config(state="normal")
        self.log.insert("end", msg + "\n")
        self.log.see("end")
        self.log.config(state="disabled")
        print(msg)                      # 同时留一份在终端，方便截图

    # ---------------- 状态 ----------------
    def _refresh_status(self):
        if self.file_job is not None and self.file_job.running():
            self.status.config(text="正在发送文件…")
        elif self.text_sender.running():
            self.status.config(text="文本通道就绪（sender 进程在运行）")
        else:
            self.status.config(text="sender 进程已退出（检查是否先跑了 ipc_init）")

    def _start_text_sender(self):
        self.text_sender.start()
        self.append("已启动文本通道：%s" % SENDER)
        self._refresh_status()

    # ---------------- 定时器：把子进程输出搬进日志 ----------------
    def _tick(self):
        if self.stopped:
            return

        for line in self.text_sender.read_lines():
            if line.strip():
                self.append("[sender] " + line)

        if self.file_job is not None:
            for line in self.file_job.read_lines():
                if line.strip():
                    self.append("[文件] " + line)
            if not self.file_job.running():
                rc = self.file_job.returncode()
                self.file_job.stop()
                self.file_job = None
                self.append("文件发送进程结束（退出码 %s）" % rc)
                self._set_buttons("normal")

        self._refresh_status()
        # 故意不在这里自动重启：反复失败会变成每 120ms 刷一屏日志的死循环。
        # 需要重启时由「初始化 IPC」按钮或下一次发送失败来触发。
        self.root.after(120, self._tick)

    def _set_buttons(self, state):
        for b in (self.btn_send, self.btn_file):
            b.config(state=state)

    # ---------------- 动作 ----------------
    def send_text(self):
        if self.file_job is not None and self.file_job.running():
            messagebox.showwarning("忙", "正在发送文件，先等它发完")
            return

        content = self.input.get("1.0", "end-1c")
        if content == "":
            self.append("输入框是空的，没有可发的")
            return

        core = content.rstrip("\n")
        if core == "":
            self.append("输入框里只有空行，已忽略")
            return

        lines = core.split("\n")
        sent = 0
        for line in lines:
            if not self._send_one(line):
                self.append("放弃：sender 重启后仍然发不出去（先点「初始化 IPC」）")
                break
            sent += 1

        self.append("已交给 C 发送端 %d 条（按行拆分，空行也算一条）" % sent)
        self.input.delete("1.0", "end")

    def _send_one(self, line):
        """发一条；如果子进程已经死了，重启后重试一次，避免这一行被悄悄丢掉。"""
        if self.text_sender.send_line(line):
            return True
        self.append("sender 进程不在了，重启后重试这一条")
        self._start_text_sender()
        return self.text_sender.send_line(line)

    def send_file(self):
        if self.file_job is not None and self.file_job.running():
            messagebox.showwarning("忙", "上一个文件还没发完")
            return

        path = filedialog.askopenfilename(title="选择要发送的文件")
        if not path:
            return

        self.append("开始发送文件：%s" % path)
        self.file_job = SenderProcess(SENDER, ["--file", path])
        self.file_job.start()
        self._set_buttons("disabled")
        self._refresh_status()

    def init_ipc(self):
        if self.file_job is not None and self.file_job.running():
            messagebox.showwarning("忙", "正在发送文件，不能重新初始化")
            return
        rc, out = run_once(IPC_INIT)
        self.append("=== 运行 ipc_init（退出码 %d）===" % rc)
        for line in out.splitlines():
            if line.strip():
                self.append("  " + line)
        self._start_text_sender()

    def _on_close(self):
        self.stopped = True
        if self.file_job is not None:
            self.file_job.stop()
        self.text_sender.stop()
        self.root.destroy()


def main():
    if not os.path.exists(SENDER):
        print("找不到 %s，请先在 %s 里 make" % (SENDER, PROJ_DIR))
        return 1
    root = tk.Tk()
    SenderApp(root)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
