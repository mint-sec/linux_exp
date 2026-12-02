"""sender_gui.py —— 一个窗口里同时看发送端和接收端

布局：
    ┌──────────────┬──────────────┐
    │ 发送端 A      │ 接收端 B      │
    │ 输入 + 发送   │ 收到的消息     │
    └──────────────┴──────────────┘

关键点（写报告要强调）：
    A 和 B 仍然是**两个独立的 C 进程**，它们之间才发生共享内存 + 信号量通信。
    这个窗口只是把两条进程的 stdin/stdout 接到两个文本框上。
    Python 里没有任何 shmget / semop，全部 IPC 都在 C 里。

用法：
    cd ~/linux_exp/exp5/sysv
    python3 gui/sender_gui.py
"""
import os
import queue
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boundary                                    # noqa: E402
from sender_client import ChildProcess, run_once   # noqa: E402

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
PROJ_DIR = os.path.dirname(BASE_DIR)
SENDER = os.path.join(PROJ_DIR, "sender")
RECEIVER = os.path.join(PROJ_DIR, "receiver")
IPC_INIT = os.path.join(PROJ_DIR, "ipc_init")


class App:
    def __init__(self, root):
        self.root = root
        self.sender = ChildProcess(SENDER)
        self.receiver = ChildProcess(RECEIVER, ["--ui"])

        self.file_out = None        # 落盘模式的接收端（只在发文件时存在）
        self.file_tx = None         # ./sender --file
        self.file_src = None
        self.file_dst = None

        self.recv_count = 0
        self.stopped = False

        # 边界测试相关
        self.bt_busy = False
        self.bt_stop = False
        self.bt_q = queue.Queue()
        self.bt_details = {}
        self.bt_total = 0
        self.bt_pass = 0

        root.title("Linux 实验5 · 进程间通信 —— A 发送 / B 接收")
        root.geometry("940x660")
        self._build_ui()
        root.protocol("WM_DELETE_WINDOW", self._on_close)
        self.log("提示：先点【初始化 IPC】，它会拉起发送端和接收端两个 C 进程。")
        root.after(120, self._tick)

    # ================= 界面 =================
    def _build_ui(self):
        self.root.columnconfigure(0, weight=1)
        self.root.rowconfigure(1, weight=1)

        top = tk.Frame(self.root)
        top.grid(row=0, column=0, sticky="ew", padx=6, pady=(6, 2))
        self.btn_init = tk.Button(top, text="初始化 IPC", width=12, command=self.init_ipc)
        self.btn_init.pack(side="left")
        self.btn_clear = tk.Button(top, text="清空接收区", width=12, command=self.clear_recv)
        self.btn_clear.pack(side="left", padx=6)
        tk.Label(top, text="两个独立进程：./sender 与 ./receiver   ——   界面只负责接 stdin / 读 stdout",
                 anchor="w").pack(side="left", padx=10)

        # ---------- 页签 ----------
        self.nb = ttk.Notebook(self.root)
        self.nb.grid(row=1, column=0, sticky="nsew", padx=6, pady=3)

        tab_send = tk.Frame(self.nb)
        tab_send.columnconfigure(0, weight=1)
        tab_send.columnconfigure(1, weight=1)
        tab_send.rowconfigure(0, weight=1)
        self.nb.add(tab_send, text="  收发演示  ")

        # ---------- 左：发送端 ----------
        left = tk.Frame(tab_send, relief="groove", borderwidth=2)
        left.grid(row=0, column=0, sticky="nsew", padx=(0, 3), pady=3)
        tk.Label(left, text="A 发送端（./sender）", anchor="w").pack(fill="x", padx=4, pady=2)

        lbox = tk.Frame(left)
        lbox.pack(fill="both", expand=True, padx=4)
        self.input = tk.Text(lbox, height=10, wrap="word", undo=True)
        self.input.pack(side="left", fill="both", expand=True)
        lsb = tk.Scrollbar(lbox, command=self.input.yview)
        lsb.pack(side="right", fill="y")
        self.input.config(yscrollcommand=lsb.set)
        self.input.bind("<Return>", self._on_return)
        self.input.bind("<Shift-Return>", self._on_shift_return)

        lbtn = tk.Frame(left)
        lbtn.pack(fill="x", padx=4, pady=4)
        self.btn_send = tk.Button(lbtn, text="发送（Enter）", width=14, command=self.send_text)
        self.btn_send.pack(side="left")
        self.btn_file = tk.Button(lbtn, text="发送文件…", width=12, command=self.send_file)
        self.btn_file.pack(side="left", padx=6)

        self.lbl_left = tk.Label(left, text="发送端：未启动", anchor="w")
        self.lbl_left.pack(fill="x", padx=4, pady=(0, 4))

        # ---------- 右：接收端 ----------
        right = tk.Frame(tab_send, relief="groove", borderwidth=2)
        right.grid(row=0, column=1, sticky="nsew", padx=(3, 0), pady=3)
        tk.Label(right, text="B 接收端（./receiver）", anchor="w").pack(fill="x", padx=4, pady=2)

        rbox = tk.Frame(right)
        rbox.pack(fill="both", expand=True, padx=4)
        self.recv = tk.Text(rbox, height=10, wrap="word", state="disabled")
        self.recv.pack(side="left", fill="both", expand=True)
        rsb = tk.Scrollbar(rbox, command=self.recv.yview)
        rsb.pack(side="right", fill="y")
        self.recv.config(yscrollcommand=rsb.set)

        rbtn = tk.Frame(right)
        rbtn.pack(fill="x", padx=4, pady=4)
        self.btn_rx_start = tk.Button(rbtn, text="启动接收", width=10,
                                     command=self.start_receiver)
        self.btn_rx_start.pack(side="left")
        self.btn_rx_stop = tk.Button(rbtn, text="停止接收", width=10,
                                     command=self.stop_receiver)
        self.btn_rx_stop.pack(side="left", padx=6)

        self.lbl_right = tk.Label(right, text="接收端：未启动", anchor="w")
        self.lbl_right.pack(fill="x", padx=4, pady=(0, 4))

        # ---------- 底部日志 ----------
        tk.Label(self.root, text="日志（两个进程的输出都在这里）：",
                 anchor="w").grid(row=2, column=0, sticky="w", padx=6)
        self.logbox = tk.Frame(self.root)
        self.logbox.grid(row=3, column=0, sticky="ew", padx=6, pady=(0, 6))
        self.log_text = tk.Text(self.logbox, height=7, wrap="none", state="disabled")
        self.log_text.pack(side="left", fill="both", expand=True)
        logsb = tk.Scrollbar(self.logbox, command=self.log_text.yview)
        logsb.pack(side="right", fill="y")
        self.log_text.config(yscrollcommand=logsb.set)

        # ---------- 页签 2：边界测试 ----------
        tab_bt = tk.Frame(self.nb)
        tab_bt.columnconfigure(0, weight=1)
        tab_bt.rowconfigure(1, weight=1)
        self.nb.add(tab_bt, text="  边界测试  ")

        bar = tk.Frame(tab_bt)
        bar.grid(row=0, column=0, columnspan=2, sticky="ew", padx=4, pady=4)
        self.btn_bt_run = tk.Button(bar, text="运行全部边界用例", width=18,
                                    command=self.run_boundary)
        self.btn_bt_run.pack(side="left")
        self.lbl_bt = tk.Label(bar, text="还没跑过，点左边按钮开始", anchor="w")
        self.lbl_bt.pack(side="left", padx=10)

        cols = ("no", "name", "inp", "expect", "actual", "result")
        self.bt_tree = ttk.Treeview(tab_bt, columns=cols, show="headings", height=14)
        for c, txt, w, anc in (("no", "#", 36, "center"),
                               ("name", "用例", 215, "w"),
                               ("inp", "输入", 130, "w"),
                               ("expect", "期望", 165, "w"),
                               ("actual", "实际", 190, "w"),
                               ("result", "结果", 66, "center")):
            self.bt_tree.heading(c, text=txt)
            self.bt_tree.column(c, width=w, anchor=anc, stretch=(c == "name"))
        self.bt_tree.grid(row=1, column=0, sticky="nsew", padx=(4, 0), pady=2)
        btsb = tk.Scrollbar(tab_bt, command=self.bt_tree.yview)
        btsb.grid(row=1, column=1, sticky="ns", padx=(0, 4), pady=2)
        self.bt_tree.config(yscrollcommand=btsb.set)
        self.bt_tree.tag_configure("pass", foreground="#0a7a0a")
        self.bt_tree.tag_configure("fail", foreground="#c00000")
        self.bt_tree.tag_configure("run", foreground="#777777")
        self.bt_tree.bind("<<TreeviewSelect>>", self._bt_show_detail)

        tk.Label(tab_bt, anchor="w",
                 text="选中某一行，下面显示这个边界为什么重要、实际发生了什么："
                 ).grid(row=2, column=0, columnspan=2, sticky="w", padx=4)
        self.bt_detail = tk.Text(tab_bt, height=7, wrap="word", state="disabled")
        self.bt_detail.grid(row=3, column=0, columnspan=2, sticky="ew", padx=4, pady=(0, 4))

    # ================= 边界测试 =================
    def run_boundary(self):
        if self.bt_busy:
            return

        # 边界测试要独占 IPC：先停掉本窗口自己的两个子进程，
        # 否则 ipc_init 会被“信号量上还有人在等”的保护拒掉。
        self.log("边界测试要独占 IPC，先停掉收发两个进程……")
        self.receiver.stop()
        self.sender.stop()
        for p in (self.file_tx, self.file_out):
            if p is not None:
                p.stop()
        self.file_tx = self.file_out = None

        for iid in self.bt_tree.get_children():
            self.bt_tree.delete(iid)
        self.bt_details.clear()
        self.bt_total = self.bt_pass = 0
        self.bt_busy = True
        self.bt_stop = False
        self.btn_bt_run.config(state="disabled")
        self.lbl_bt.config(text="正在运行……")
        self.bt_detail.config(state="normal")
        self.bt_detail.delete("1.0", "end")
        self.bt_detail.insert("1.0", "跑完以后点某一行看详情。")
        self.bt_detail.config(state="disabled")

        def work():
            try:
                boundary.run_all(self.bt_q.put, stop=lambda: self.bt_stop)
            except Exception as e:                  # noqa: BLE001
                self.bt_q.put({"done": True, "err": repr(e)})
            else:
                self.bt_q.put({"done": True})

        threading.Thread(target=work, daemon=True).start()
        self.root.after(80, self._bt_poll)

    def _bt_poll(self):
        while True:
            try:
                r = self.bt_q.get_nowait()
            except queue.Empty:
                break
            if r.get("done"):
                self._bt_finish(r.get("err"))
                return
            self._bt_update(r)
        if self.bt_busy:
            self.root.after(80, self._bt_poll)

    def _bt_update(self, r):
        iid = str(r["no"])
        if r["state"] == "running":
            if not self.bt_tree.exists(iid):
                self.bt_tree.insert("", "end", iid=iid,
                                    values=(r["no"], r["name"], r["inp"],
                                            r["expect"], "运行中……", "…"),
                                    tags=("run",))
            return

        self.bt_total += 1
        if r["ok"]:
            self.bt_pass += 1
        values = (r["no"], r["name"], r["inp"], r["expect"], r["actual"],
                  "PASS" if r["ok"] else "FAIL")
        tag = "pass" if r["ok"] else "fail"
        if self.bt_tree.exists(iid):
            self.bt_tree.item(iid, values=values, tags=(tag,))
        else:
            self.bt_tree.insert("", "end", iid=iid, values=values, tags=(tag,))
        self.bt_details[iid] = r.get("detail", "")
        self.bt_tree.see(iid)
        self.lbl_bt.config(text="已跑 %d 项，通过 %d 项" % (self.bt_total, self.bt_pass))

    def _bt_show_detail(self, _e=None):
        sel = self.bt_tree.selection()
        if not sel:
            return
        txt = self.bt_details.get(sel[0], "（这一项还没跑完）")
        self.bt_detail.config(state="normal")
        self.bt_detail.delete("1.0", "end")
        self.bt_detail.insert("1.0", txt)
        self.bt_detail.config(state="disabled")

    def _bt_finish(self, err=None):
        self.bt_busy = False
        self.btn_bt_run.config(state="normal")
        msg = "跑完：%d 项，通过 %d 项" % (self.bt_total, self.bt_pass)
        if err:
            msg += "（异常：%s）" % err
        elif self.bt_pass != self.bt_total:
            msg += "  ← 有失败项"
        self.lbl_bt.config(text=msg)
        self.log("边界测试结束：" + msg)

        # 跑完把收发两个进程重新拉起来（它们刚才为了独占 IPC 被停掉了）
        self.sender.start()
        self.receiver.start()
        self.log("收发两个进程已重新拉起")
        self._refresh_labels()

    # ================= 小工具 =================
    def log(self, msg):
        self.log_text.config(state="normal")
        self.log_text.insert("end", msg + "\n")
        self.log_text.see("end")
        self.log_text.config(state="disabled")
        print(msg)

    def clear_recv(self):
        self.recv.config(state="normal")
        self.recv.delete("1.0", "end")
        self.recv.config(state="disabled")

    def show_recv(self, text):
        self.recv.config(state="normal")
        self.recv.insert("end", text + "\n")
        self.recv.see("end")
        self.recv.config(state="disabled")

    # ================= 按键 =================
    def _on_return(self, _e):
        self.send_text()
        return "break"

    def _on_shift_return(self, _e):
        self.input.insert("insert", "\n")
        return "break"

    # ================= 初始化 / 启停 =================
    def init_ipc(self):
        if self._file_busy():
            messagebox.showwarning("忙", "正在发送文件，先等它结束")
            return

        self.log("=== 先停掉两个进程，再初始化（否则 ipc_init 会因为有等待者而拒绝）===")
        self.receiver.stop()
        self.sender.stop()

        rc, out = run_once(IPC_INIT)
        self.log("=== ./ipc_init 退出码 %d ===" % rc)
        for line in out.splitlines():
            if line.strip():
                self.log("  " + line)

        self.sender.start()
        self.receiver.start()
        self.recv_count = 0
        self._refresh_labels()          # 立刻更新，别等下一次 tick
        self.log("已拉起 ./sender 与 ./receiver（都是独立进程）")

    def start_receiver(self):
        if self.receiver.running():
            return
        self.receiver.start()
        self.log("接收端已启动")

    def stop_receiver(self):
        if self.receiver.running():
            self.receiver.stop()
            self.log("接收端已停止")

    # ================= 发送 =================
    def _send_one(self, line):
        if self.sender.send_line(line):
            return True
        self.log("sender 进程不在了，重启后重试这一条")
        self.sender.start()
        return self.sender.send_line(line)

    def send_text(self):
        if self._file_busy():
            messagebox.showwarning("忙", "正在发送文件，先等它结束")
            return

        content = self.input.get("1.0", "end-1c")
        if content == "":
            return
        core = content.rstrip("\n")
        if core == "":
            return

        if not self.receiver.running():
            self.log("注意：接收端没在运行，发送端放满 4 条后就会阻塞（这是要求 5）")

        lines = core.split("\n")
        sent = 0
        for line in lines:
            if not self._send_one(line):
                self.log("放弃：sender 重启后仍发不出去")
                break
            sent += 1

        self.log("已交给 C 发送端 %d 条（空行也算一条）" % sent)
        self.input.delete("1.0", "end")

    def send_file(self):
        if self._file_busy():
            messagebox.showwarning("忙", "上一个文件还没发完")
            return

        src = filedialog.askopenfilename(title="选择要发送的文件")
        if not src:
            return
        dst = filedialog.asksaveasfilename(title="接收端保存为")
        if not dst:
            return

        self.file_src, self.file_dst = src, dst

        # 发文件时接收端要换成“落盘”模式：显示模式看不懂二进制
        self.receiver.stop()
        self.log("接收端切到落盘模式：%s" % dst)

        self.file_out = ChildProcess(RECEIVER, ["--out", dst])
        self.file_out.start()
        self.file_tx = ChildProcess(SENDER, ["--file", src])
        self.file_tx.start()

        self._set_send_buttons("disabled")
        self.log("开始发送文件：%s" % src)

    def _file_busy(self):
        return self.file_tx is not None or self.file_out is not None

    def _set_send_buttons(self, state):
        for b in (self.btn_send, self.btn_file):
            b.config(state=state)

    # ================= 定时器 =================
    def _tick(self):
        if self.stopped:
            return

        # 发送端输出 -> 日志
        for line in self.sender.read_lines():
            if line.strip():
                self.log("[A] " + line)

        # 接收端输出 -> 右栏（--ui 是 MSG<TAB>id<TAB>len<TAB>正文）
        for line in self.receiver.read_lines():
            if not line.strip():
                continue
            if line.startswith("MSG\t"):
                parts = line.split("\t", 3)
                if len(parts) == 4:
                    _tag, mid, ln, body = parts
                    self.recv_count += 1
                    if ln == "0":
                        self.show_recv("#%s  （空消息，0 字节）" % mid)
                    else:
                        self.show_recv("#%s  [%s B]  %s" % (mid, ln, body))
                    self.lbl_right.config(text="接收端：运行中，已收 %d 条" % self.recv_count)
                    continue
            self.log("[B] " + line)

        # 文件传输状态机
        if self._file_busy():
            for p, tag in ((self.file_tx, "[发送文件]"), (self.file_out, "[落盘]")):
                if p is not None:
                    for line in p.read_lines():
                        if line.strip():
                            self.log(tag + " " + line)
            self._poll_file_transfer()

        self._refresh_labels()
        self.root.after(120, self._tick)

    def _poll_file_transfer(self):
        tx_done = self.file_tx is None or not self.file_tx.running()
        out_done = self.file_out is None or not self.file_out.running()

        # 落盘端先死了：发送端会一直阻塞，必须主动杀掉，否则界面卡死
        if out_done and not tx_done:
            self.log("落盘进程提前退出，终止发送端（否则它会一直等空位）")
            self.file_tx.stop()

        if not (tx_done and out_done):
            return

        tx_rc = None if self.file_tx is None else self.file_tx.returncode()
        if self.file_tx is not None:
            self.file_tx.stop()
            self.file_tx = None
        if self.file_out is not None:
            self.file_out.stop()
            self.file_out = None

        self._set_send_buttons("normal")

        # 校验：纯文件比对，不涉及 IPC
        rc, _ = run_once("cmp", ["-s", self.file_src, self.file_dst])
        if tx_rc == 0 and rc == 0:
            self.log("文件传输完成，cmp 一致：%s" % self.file_dst)
        else:
            self.log("文件传输异常：sender 退出码=%s，cmp 退出码=%s" % (tx_rc, rc))

        # 恢复显示模式的接收端
        self.receiver.start()
        self.log("接收端已恢复显示模式")

    def _refresh_labels(self):
        if self.sender.running():
            self.lbl_left.config(text="发送端：运行中")
        else:
            self.lbl_left.config(text="发送端：未运行（点【初始化 IPC】）")

        if self._file_busy():
            self.lbl_right.config(text="接收端：正在接收文件…")
        elif self.receiver.running():
            self.lbl_right.config(text="接收端：运行中，已收 %d 条" % self.recv_count)
        else:
            self.lbl_right.config(text="接收端：未运行")

    # ================= 退出 =================
    def _on_close(self):
        self.stopped = True
        self.bt_stop = True
        for p in (self.file_tx, self.file_out):
            if p is not None:
                p.stop()
        self.receiver.stop()
        self.sender.stop()
        self.root.destroy()


def main():
    for exe in (SENDER, RECEIVER, IPC_INIT):
        if not os.path.exists(exe):
            print("找不到 %s，请先在 %s 里 make" % (exe, PROJ_DIR))
            return 1
    root = tk.Tk()
    App(root)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
