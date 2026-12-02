"""widgets.py —— 可复用的小控件

只放界面零件，不放业务逻辑，也不碰网络。
"""

import time

import tkinter as tk
from tkinter import ttk


def fmt_time(epoch):
    """把 Unix 时间戳格式化成本地时间字符串。"""
    try:
        return time.strftime("%Y-%m-%d %H:%M", time.localtime(int(epoch)))
    except (ValueError, OSError, OverflowError):
        return str(epoch)


def fmt_size(n):
    """把字节数格式化成人看的大小。"""
    try:
        n = int(n)
    except (TypeError, ValueError):
        return str(n)
    if n < 1024:
        return "%d B" % n
    if n < 1024 * 1024:
        return "%.1f KiB" % (n / 1024.0)
    if n < 1024 * 1024 * 1024:
        return "%.2f MiB" % (n / (1024.0 * 1024.0))
    return "%.2f GiB" % (n / (1024.0 * 1024.0 * 1024.0))


def mime_label(mime):
    """把 MIME 字符串压成简短中文标签，列表里更好读。"""
    if not mime:
        return "-"
    m = mime.lower()
    if m.startswith("image/"):
        return "图片 " + m.split("/", 1)[1].upper()
    if m.startswith("audio/"):
        return "音频 " + m.split("/", 1)[1].upper()
    if m.startswith("video/"):
        return "视频 " + m.split("/", 1)[1].upper()
    if m.startswith("text/"):
        sub = m.split("/", 1)[1].upper()
        return "文本" if sub in ("PLAIN", "X-C", "X-PYTHON", "X-SHELLSCRIPT") else "文本 " + sub
    if m in ("application/zip", "application/gzip",
             "application/x-xz", "application/x-tar"):
        return "压缩包"
    if m == "application/pdf":
        return "PDF 文档"
    if m in ("application/json", "application/xml"):
        return "配置 " + m.split("/", 1)[1].upper()
    if m in ("application/x-elf", "application/x-msdownload"):
        return "可执行文件"
    if m == "application/octet-stream":
        return "二进制"
    return mime


class StatusBar(ttk.Frame):
    """窗口底部的单行状态提示。"""

    def __init__(self, master):
        super().__init__(master)
        self._var = tk.StringVar(value="就绪")
        ttk.Label(self, textvariable=self._var, anchor="w").pack(fill="x")

    def set(self, text):
        self._var.set(text)


class FileTable(ttk.Frame):
    """服务器文件列表。列的语义与 FILE 行一致。"""

    COLUMNS = ("id", "name", "size", "mime", "owner", "sha", "mtime")
    HEADINGS = {
        "id": "ID",
        "name": "文件名",
        "size": "大小",
        "mime": "类型",
        "owner": "属主",
        "sha": "SHA-256",
        "mtime": "修改时间",
    }
    WIDTHS = {"id": 44, "name": 210, "size": 85, "mime": 120,
              "owner": 75, "sha": 260, "mtime": 115}

    def __init__(self, master):
        super().__init__(master)

        self.tree = ttk.Treeview(self, columns=self.COLUMNS,
                                 show="headings", height=14)
        for col in self.COLUMNS:
            self.tree.heading(col, text=self.HEADINGS[col])
            self.tree.column(col, width=self.WIDTHS[col], anchor="w")

        scroll = ttk.Scrollbar(self, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=scroll.set)

        self.tree.pack(side="left", fill="both", expand=True)
        scroll.pack(side="right", fill="y")

    def clear(self):
        for item in self.tree.get_children():
            self.tree.delete(item)

    def load_rows(self, rows):
        """rows 是若干条 'FILE\\tid\\tname\\tsize\\towner\\tmtime\\tsha'。"""
        self.clear()
        for row in rows:
            parts = row.split("\t")
            if len(parts) < 7 or parts[0] != "FILE":
                continue
            fid, name, size, owner, mtime, sha = parts[1:7]
            mime = parts[7] if len(parts) > 7 else ""
            self.tree.insert("", "end", values=(
                fid, name, fmt_size(size), mime_label(mime),
                owner, sha, fmt_time(mtime)))

    def selected(self):
        """返回当前行的全部列值；未选中返回 None。"""
        sel = self.tree.selection()
        if not sel:
            return None
        return self.tree.item(sel[0], "values")

    def selected_name(self):
        v = self.selected()
        return v[1] if v else None

    def count(self):
        return len(self.tree.get_children())
