"""app.py —— 实验六 Tkinter 图形客户端

运行方式（在虚拟机桌面或已设 DISPLAY 的终端里）：

    cd ~/linux_exp/exp6
    python3 gui/app.py

设计要点
--------
* 界面线程（Tk 主线程）绝不直接收发网络数据。
  所有命令都丢给后台线程执行，结果通过 queue.Queue 回到主线程，
  主线程用 root.after() 定时取结果 —— 这是 Tk 唯一安全的多线程用法。
* 真正的网络通信在 C 客户端里，Python 只负责起进程和读文本行。
"""

import os
import queue
import threading

import tkinter as tk
from tkinter import ttk, filedialog, messagebox

from client_bridge import Exp6Client, BridgeError
from widgets import FileTable, StatusBar

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLIENT_EXE = os.path.join(BASE_DIR, "client", "exp6_client")
DEFAULT_DOWNLOAD_DIR = os.path.join(BASE_DIR, "downloads")


class App:
    def __init__(self, root):
        self.root = root
        self.root.title("实验六 TCP 多线程文件传输管理系统")
        self.root.geometry("1040x660")
        self.root.minsize(880, 560)

        self.client = None
        self.busy = False
        self.events = queue.Queue()

        self.container = ttk.Frame(root, padding=10)
        self.container.pack(fill="both", expand=True)

        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        self._build_login()
        self.root.after(80, self._pump_events)

    # ==================== 登录界面 ====================

    def _build_login(self):
        for w in self.container.winfo_children():
            w.destroy()

        box = ttk.Frame(self.container)
        box.place(relx=0.5, rely=0.44, anchor="center")

        ttk.Label(box, text="登录文件服务器",
                  font=("", 15, "bold")).grid(row=0, column=0, columnspan=2,
                                              pady=(0, 16))

        self.v_host = tk.StringVar(value="127.0.0.1")
        self.v_port = tk.StringVar(value="9000")
        self.v_user = tk.StringVar(value="user1")
        self.v_pass = tk.StringVar(value="123456")

        fields = [
            ("服务器地址", self.v_host, False),
            ("端口", self.v_port, False),
            ("用户名", self.v_user, False),
            ("密码", self.v_pass, True),
        ]
        first_entry = None
        for i, (label, var, secret) in enumerate(fields, start=1):
            ttk.Label(box, text=label).grid(row=i, column=0, sticky="e",
                                            padx=(0, 10), pady=5)
            entry = ttk.Entry(box, textvariable=var, width=28,
                              show="*" if secret else "")
            entry.grid(row=i, column=1, sticky="w", pady=5)
            if i == 1:
                first_entry = entry

        self.btn_login = ttk.Button(box, text="登 录", command=self._do_login)
        self.btn_login.grid(row=5, column=0, columnspan=2,
                            sticky="ew", pady=(18, 6))

        self.lbl_hint = ttk.Label(
            box, foreground="#555",
            text="默认账号：admin/admin123（管理员）、user1/123456、user2/123456")
        self.lbl_hint.grid(row=6, column=0, columnspan=2, pady=(2, 0))

        if first_entry is not None:
            first_entry.focus_set()

    def _do_login(self):
        if self.busy:
            return

        host = self.v_host.get().strip() or "127.0.0.1"
        user = self.v_user.get().strip()
        password = self.v_pass.get()

        try:
            port = int(self.v_port.get().strip())
        except ValueError:
            self.lbl_hint.configure(text="端口必须是 1..65535 的数字",
                                    foreground="#b00020")
            return
        if not (1 <= port <= 65535):
            self.lbl_hint.configure(text="端口必须是 1..65535 的数字",
                                    foreground="#b00020")
            return
        if not user:
            self.lbl_hint.configure(text="请填写用户名", foreground="#b00020")
            return
        if not os.path.isfile(CLIENT_EXE):
            self.lbl_hint.configure(
                text="找不到 %s，请先在项目根目录执行 make" % CLIENT_EXE,
                foreground="#b00020")
            return

        self.busy = True
        self.btn_login.configure(state="disabled")
        self.lbl_hint.configure(text="正在连接…", foreground="#555")

        def work():
            client = None
            try:
                client = Exp6Client(CLIENT_EXE, host, port,
                                    on_progress=self._on_progress)
                client.start()
                final, _ = client.call("login %s %s" % (user, password))
                if not Exp6Client.is_ok(final):
                    code, msg = Exp6Client.err_detail(final)
                    client.stop()
                    self.events.put(("login_fail", "%s：%s" % (code, msg)))
                    return
                parts = final.split("\t")
                role = parts[-1] if parts else "user"
                self.events.put(("login_ok", client, user, role))
            except BridgeError as e:
                if client is not None:
                    client.stop()
                self.events.put(("login_fail", str(e)))
            except Exception as e:                      # noqa: BLE001
                if client is not None:
                    client.stop()
                self.events.put(("login_fail", "未知错误：%s" % e))

        threading.Thread(target=work, daemon=True).start()

    # ==================== 主界面 ====================

    def _build_main(self, user, role):
        for w in self.container.winfo_children():
            w.destroy()

        bar = ttk.Frame(self.container)
        bar.pack(fill="x")

        ttk.Label(bar, text="当前用户：%s（%s）" % (user, role),
                  font=("", 10, "bold")).pack(side="left")

        ttk.Button(bar, text="登出", command=self._do_logout).pack(side="right", padx=3)
        ttk.Button(bar, text="校验", command=self._do_verify).pack(side="right", padx=3)
        ttk.Button(bar, text="删除", command=self._do_delete).pack(side="right", padx=3)
        ttk.Button(bar, text="下载", command=self._do_download).pack(side="right", padx=3)
        ttk.Button(bar, text="上传", command=self._do_upload).pack(side="right", padx=3)
        ttk.Button(bar, text="刷新", command=self._do_refresh).pack(side="right", padx=3)

        self.table = FileTable(self.container)
        self.table.pack(fill="both", expand=True, pady=(8, 6))

        mid = ttk.Frame(self.container)
        mid.pack(fill="x")
        self.progress = ttk.Progressbar(mid, mode="determinate", maximum=100)
        self.progress.pack(side="left", fill="x", expand=True)
        self.lbl_progress = ttk.Label(mid, text="", width=18, anchor="e")
        self.lbl_progress.pack(side="right")

        self.status = StatusBar(self.container)
        self.status.pack(fill="x", pady=(4, 4))

        ttk.Label(self.container, text="操作日志").pack(anchor="w")
        logbox = ttk.Frame(self.container)
        logbox.pack(fill="both", expand=False)
        self.log = tk.Text(logbox, height=8, wrap="none")
        logscroll = ttk.Scrollbar(logbox, orient="vertical", command=self.log.yview)
        self.log.configure(yscrollcommand=logscroll.set, state="disabled")
        self.log.pack(side="left", fill="both", expand=True)
        logscroll.pack(side="right", fill="y")

        self._action_buttons = []
        for child in bar.winfo_children():
            if isinstance(child, ttk.Button):
                self._action_buttons.append(child)

        self._append_log("已登录，用户 %s（%s）" % (user, role))
        self._do_refresh()

    def _append_log(self, text):
        if not hasattr(self, "log"):
            return
        self.log.configure(state="normal")
        self.log.insert("end", text + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def _set_busy(self, busy):
        self.busy = busy
        state = "disabled" if busy else "normal"
        for btn in getattr(self, "_action_buttons", []):
            btn.configure(state=state)

    # ==================== 后台任务 ====================

    def _submit(self, cmd, label):
        if self.busy:
            self.status.set("上一个操作尚未结束，请稍候")
            return
        if self.client is None or not self.client.running():
            self.status.set("客户端进程已断开")
            return

        self._set_busy(True)
        self.status.set("%s…" % label)
        self.progress.configure(value=0)
        self.lbl_progress.configure(text="")

        def work():
            try:
                final, rows = self.client.call(cmd)
                self.events.put(("result", label, final, rows))
            except BridgeError as e:
                self.events.put(("bridge_fail", label, str(e)))
            except Exception as e:                      # noqa: BLE001
                self.events.put(("bridge_fail", label, "未知错误：%s" % e))

        threading.Thread(target=work, daemon=True).start()

    def _on_progress(self, done, total):
        self.events.put(("progress", done, total))

    # ==================== 事件泵（主线程） ====================

    def _pump_events(self):
        try:
            while True:
                event = self.events.get_nowait()
                self._handle_event(event)
        except queue.Empty:
            pass
        self.root.after(80, self._pump_events)

    def _handle_event(self, event):
        kind = event[0]

        if kind == "login_ok":
            _, client, user, role = event
            self.client = client
            self.busy = False
            self._build_main(user, role)
            return

        if kind == "login_fail":
            _, msg = event
            self.busy = False
            self.btn_login.configure(state="normal")
            self.lbl_hint.configure(text="登录失败：%s" % msg, foreground="#b00020")
            return

        if kind == "progress":
            _, done, total = event
            pct = int(done * 100 / total) if total else 100
            self.progress.configure(value=pct)
            self.lbl_progress.configure(text="%d%%  %d/%d" % (pct, done, total))
            return

        if kind == "bridge_fail":
            _, label, msg = event
            self._set_busy(False)
            self.status.set("%s 失败：%s" % (label, msg))
            self._append_log("[%s] 失败：%s" % (label, msg))
            messagebox.showerror("通信失败", msg)
            return

        if kind == "result":
            _, label, final, rows = event
            self._set_busy(False)
            self.progress.configure(value=0)
            self.lbl_progress.configure(text="")

            if not Exp6Client.is_ok(final):
                code, msg = Exp6Client.err_detail(final)
                self.status.set("%s 失败：%s" % (label, msg or code))
                self._append_log("[%s] 失败 [%s] %s" % (label, code, msg))
                messagebox.showerror("%s 失败" % label, "[%s] %s" % (code, msg))
                return

            self._append_log("[%s] %s" % (label, final))
            self.status.set("%s 完成" % label)

            if label == "刷新列表":
                self.table.load_rows(rows)
                self.status.set("共 %d 个文件" % self.table.count())
            elif label in ("上传", "删除"):
                # 上传/删除会改变服务器文件列表，自动刷新一次
                self._do_refresh()
            elif label == "校验":
                # final 形如 OK\tMATCH\tname\tsha
                parts = final.split("\t")
                verdict = parts[1] if len(parts) > 1 else "?"
                if verdict == "MATCH":
                    messagebox.showinfo("完整性校验", "文件 %s 校验通过：\n%s"
                                        % (parts[2] if len(parts) > 2 else "",
                                           parts[3] if len(parts) > 3 else ""))
                else:
                    messagebox.showwarning("完整性校验",
                                           "文件摘要与服务端记录不一致！\n%s"
                                           % (parts[3] if len(parts) > 3 else ""))
            return

    # ==================== 具体操作 ====================

    def _do_refresh(self):
        self._submit("list", "刷新列表")

    def _do_upload(self):
        path = filedialog.askopenfilename(title="选择要上传的文件")
        if not path:
            return
        remote = os.path.basename(path)
        self._submit("upload %s %s" % (path, remote), "上传")

    def _do_download(self):
        name = self.table.selected_name()
        if not name:
            messagebox.showinfo("下载", "请先在上方列表里选中一个文件")
            return
        os.makedirs(DEFAULT_DOWNLOAD_DIR, exist_ok=True)
        target = filedialog.asksaveasfilename(
            title="保存到", initialdir=DEFAULT_DOWNLOAD_DIR,
            initialfile=name, defaultextension="")
        if not target:
            return
        self._submit("download %s %s" % (name, target), "下载")

    def _do_delete(self):
        name = self.table.selected_name()
        if not name:
            messagebox.showinfo("删除", "请先在上方列表里选中一个文件")
            return
        if not messagebox.askyesno("确认删除", "确定要删除服务器上的 %s 吗？" % name):
            return
        self._submit("delete %s" % name, "删除")

    def _do_verify(self):
        name = self.table.selected_name()
        if not name:
            messagebox.showinfo("校验", "请先在上方列表里选中一个文件")
            return
        self._submit("verify %s" % name, "校验")

    def _do_logout(self):
        if self.busy:
            self.status.set("有操作正在进行，请稍候")
            return
        if self.client is not None:
            try:
                self.client.call("logout", timeout=10)
            except BridgeError:
                pass
            self.client.stop()
            self.client = None
        self.busy = False
        self._build_login()
        self.lbl_hint.configure(text="已登出", foreground="#555")

    def _on_close(self):
        if self.client is not None:
            self.client.stop()
            self.client = None
        self.root.destroy()


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
