"""Small Tkinter GUI for the Heroes' Vow save editor."""

from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from savefile import ATTRIBUTES, SAVE_DIR, SOULS, SaveFile


class Trainer:
    def __init__(self, root):
        self.root = root
        self.save = None
        self.selected = None
        self.inputs = {}
        self.status = tk.StringVar(value="打开一个 Save*.dat 存档")
        self.search = tk.StringVar()
        self.heading = tk.StringVar(value="武将参数")
        root.title("英雄立志传：三国志 · 存档修改器")
        root.geometry("825x540")
        root.minsize(770, 500)
        root.protocol("WM_DELETE_WINDOW", self.close)

        page = ttk.Frame(root, padding=14)
        page.pack(fill="both", expand=True)
        toolbar = ttk.Frame(page)
        toolbar.pack(fill="x", pady=(0, 12))
        ttk.Button(toolbar, text="打开最新存档", command=self.open_latest).pack(side="left")
        ttk.Button(toolbar, text="选择存档…", command=self.choose).pack(side="left", padx=6)
        self.export_button = ttk.Button(toolbar, text="另存为新游戏槽位", command=self.export, state="disabled")
        self.export_button.pack(side="right")

        body = ttk.Frame(page)
        body.pack(fill="both", expand=True)
        sidebar = ttk.Frame(body, width=240)
        sidebar.pack(side="left", fill="y", padx=(0, 14))
        sidebar.pack_propagate(False)
        ttk.Label(sidebar, text="搜索姓名、字或武将编号").pack(anchor="w")
        ttk.Entry(sidebar, textvariable=self.search).pack(fill="x", pady=(4, 7))
        results = ttk.Frame(sidebar)
        results.pack(fill="both", expand=True)
        self.listbox = tk.Listbox(results, exportselection=False, activestyle="none")
        self.listbox.pack(side="left", fill="both", expand=True)
        scroll = ttk.Scrollbar(results, command=self.listbox.yview)
        scroll.pack(side="right", fill="y")
        self.listbox.config(yscrollcommand=scroll.set)
        self.listbox.bind("<<ListboxSelect>>", self.select)
        self.search.trace_add("write", self.filter)

        form = ttk.Frame(body)
        form.pack(side="right", fill="both", expand=True)
        ttk.Label(form, textvariable=self.heading, font=("Microsoft YaHei UI", 13, "bold")).pack(anchor="w")
        self.table(form, "六维", ATTRIBUTES, ("基础值", "资质", "经验"), ("", "资质", "经验"))
        self.table(form, "三魂", SOULS, ("魂点", "重数"), ("点", "重数"))
        general = ttk.LabelFrame(form, text="个人", padding=8)
        general.pack(fill="x", pady=(8, 0))
        for index, field in enumerate(("金钱", "忠诚")):
            ttk.Label(general, text=field).grid(row=0, column=2 * index, padx=6)
            self.entry(general, field, 0, 2 * index + 1)
        ttk.Label(page, textvariable=self.status, wraplength=760).pack(fill="x", pady=(10, 0))
        self.visible = []
        self.open_latest(quiet=True)

    def entry(self, frame, field, row, column):
        value = tk.StringVar()
        box = ttk.Entry(frame, width=12, textvariable=value, state="disabled")
        box.grid(row=row, column=column, padx=6, pady=3)
        self.inputs[field] = (value, box)

    def table(self, form, name, rows, headers, suffixes):
        frame = ttk.LabelFrame(form, text=name, padding=8)
        frame.pack(fill="x", pady=(8, 0))
        for column, heading in enumerate(headers, start=1):
            ttk.Label(frame, text=heading).grid(row=0, column=column)
        for row, label in enumerate(rows, start=1):
            ttk.Label(frame, text=label).grid(row=row, column=0, sticky="w", padx=4)
            for column, suffix in enumerate(suffixes, start=1):
                self.entry(frame, label + suffix, row, column)

    def confirm_discard(self):
        if self.save is None:
            return True
        current = self.save.values(self.selected) if self.selected is not None else {}
        pending = any(self.inputs[field][0].get().strip() != str(value) for field, value in current.items())
        return not (pending or self.save.changed) or messagebox.askyesno(
            "放弃修改", "有未另存的修改。要放弃吗？", parent=self.root
        )

    def close(self):
        if self.confirm_discard():
            self.root.destroy()

    def choose(self):
        path = filedialog.askopenfilename(
            parent=self.root, initialdir=SAVE_DIR if SAVE_DIR.is_dir() else Path.home(),
            filetypes=[("游戏存档", "Save*.dat"), ("DAT 文件", "*.dat")],
        )
        if path:
            self.open(path)

    def open_latest(self, quiet=False):
        try:
            path = max(SAVE_DIR.glob("Save*.dat"), key=lambda p: p.stat().st_mtime_ns)
        except (ValueError, OSError):
            if not quiet:
                messagebox.showwarning("没有找到存档", "请先在游戏中保存，或手动选择存档。", parent=self.root)
            return
        self.open(path)

    def open(self, path):
        if not self.confirm_discard():
            return
        try:
            save = SaveFile(path)
        except (ValueError, OSError) as error:
            messagebox.showerror("无法打开存档", str(error), parent=self.root)
            return
        self.save = save
        self.selected = None
        self.search.set("")
        self.show(save.player)
        self.export_button.config(state="normal")
        self.status.set(f"{save.path.name} · {save.player_name} · {save.date} · {len(save.officers)} 条武将记录")

    def filter(self, *_):
        self.listbox.delete(0, "end")
        if self.save is None:
            return
        query = self.search.get().strip().casefold()
        entries = [self.save.player] + [h for h in self.save.officers if h is not self.save.player]
        self.visible = [
            h for h in entries if query in f"{h.name} {h.title} {h.identifier}".casefold()
        ]
        for index, h in enumerate(self.visible):
            prefix = "主角 · " if h is self.save.player else ""
            self.listbox.insert("end", f"{prefix}{h.name}  [{h.identifier}]")
            if h is self.selected:
                self.listbox.selection_set(index)

    def store_fields(self):
        if self.selected is None:
            return True
        try:
            values = {}
            for field, (var, _) in self.inputs.items():
                try:
                    values[field] = int(var.get())
                except ValueError:
                    raise ValueError(f"{field}请输入整数") from None
            self.save.update(self.selected, values)
        except ValueError as error:
            messagebox.showerror("数值无效", str(error), parent=self.root)
            return False
        return True

    def select(self, _event):
        selection = self.listbox.curselection()
        if not selection:
            return
        officer = self.visible[selection[0]]
        if officer is self.selected:
            return
        if self.store_fields():
            self.show(officer)
        else:
            self.listbox.selection_clear(0, "end")
            for index, candidate in enumerate(self.visible):
                if candidate is self.selected:
                    self.listbox.selection_set(index)
                    break

    def show(self, officer):
        self.selected = officer
        self.heading.set(f"{officer.name}  ·  {officer.identifier}")
        for field, value in self.save.values(officer).items():
            var, box = self.inputs[field]
            var.set(str(value))
            box.config(state="normal")
        for index, candidate in enumerate(self.visible):
            if candidate is officer:
                self.listbox.selection_set(index)
                self.listbox.see(index)
                break

    def export(self):
        if not self.store_fields():
            return
        if not self.save.changed:
            self.status.set("先修改至少一项参数。")
            return
        try:
            path = self.save.export()
        except (ValueError, OSError) as error:
            messagebox.showerror("无法另存", str(error), parent=self.root)
            return
        self.save.changed = False
        self.status.set(f"已另存 {path.name}。回到游戏开始菜单，通过「重温旧梦」读取副本。")
        messagebox.showinfo(
            "已另存",
            f"{path.name}\n回到游戏开始菜单，通过「重温旧梦」读取「修改器副本」。",
            parent=self.root,
        )


if __name__ == "__main__":
    window = tk.Tk()
    Trainer(window)
    window.mainloop()
