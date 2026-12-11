"""Tkinter editor for the reusable protagonist loadout."""

import tkinter as tk
from tkinter import ttk

from inventory import ITEM_CATEGORIES
from live import ELEMENTS, LOADOUTS
from protagonist import (
    CRAFTING_FIELDS, CRAFTING_MAX_LEVEL, EQUIPMENT_SLOTS, ITEM_LIMIT, SOUL_FIELDS,
    Protagonist, read_preset, save_preset,
)


class ProtagonistPanel:
    def __init__(self, frame, run, status):
        self.run = run
        self.status = status
        self.backend = None
        self.data = None
        self.quantity_editor = None
        self.catalog_order = ("名称", False)
        self.items_order = ("名称", False)
        bar = ttk.Frame(frame)
        bar.pack(fill="x", pady=(0, 8))
        for label, action in (("一键套用开局套装", self.apply), ("保存配置", self.save)):
            ttk.Button(bar, text=label, command=lambda action=action: self.run(action)).pack(side="left", padx=(0, 8))
        ttk.Label(bar, text="进入新剧本并连接游戏后套用").pack(side="left")
        ttk.Label(frame, text="背包按目标数量补足。装备可保留当前栏位。武魂点留空时保留当前值。").pack(anchor="w", pady=(0, 8))

        tabs = ttk.Notebook(frame)
        tabs.pack(fill="both", expand=True)
        bag = ttk.Frame(tabs, padding=10)
        gear = ttk.Frame(tabs, padding=10)
        tabs.add(bag, text="背包物品")
        tabs.add(gear, text="装备、三魂与技能")

        panes = ttk.Panedwindow(bag, orient="horizontal")
        panes.pack(fill="both", expand=True)
        catalog = ttk.LabelFrame(panes, text="总物品", padding=8)
        selected = ttk.LabelFrame(panes, text="背包配置", padding=8)
        panes.add(catalog, weight=1)
        panes.add(selected, weight=1)
        controls = ttk.Frame(catalog)
        controls.pack(fill="x", pady=(0, 8))
        ttk.Label(controls, text="搜索").pack(side="left")
        self.search = tk.StringVar()
        ttk.Entry(controls, textvariable=self.search, width=18).pack(side="left", fill="x", expand=True, padx=6)
        self.search.trace_add("write", self.filter_items)
        self.category = tk.StringVar(value="全部")
        ttk.Combobox(controls, textvariable=self.category, values=ITEM_CATEGORIES, width=10,
                     state="readonly").pack(side="left", padx=(0, 6))
        self.category.trace_add("write", self.filter_items)
        ttk.Button(controls, text="添加所选", command=lambda: self.run(self.add_items)).pack(side="left")
        self.catalog = self.item_table(catalog, (("名称", 200), ("分类", 78), ("价值", 90)), "extended",
                                       on_sort=self.sort_catalog)
        self.catalog.bind("<Double-1>", lambda _: self.run(self.add_items))
        actions = ttk.Frame(selected)
        actions.pack(fill="x", pady=(0, 8))
        ttk.Label(actions, text="双击目标数量编辑，回车或移开焦点保存").pack(side="left")
        ttk.Button(actions, text="移出配置", command=lambda: self.run(self.remove_items)).pack(side="right")
        self.items = self.item_table(selected, (("名称", 200), ("价值", 90), ("目标数量", 90)), "extended",
                                     on_sort=self.sort_items,
                                     on_scroll=self.position_quantity_editor)
        self.items.bind("<Double-1>", self.edit_quantity)
        self.items.bind("<Configure>", self.position_quantity_editor)

        numbers = ttk.LabelFrame(gear, text="三魂点数与重数", padding=8)
        numbers.pack(fill="x", pady=(0, 10))
        self.souls = {}
        for index, field in enumerate(SOUL_FIELDS):
            ttk.Label(numbers, text=field).grid(row=0, column=2 * index, padx=(0, 4))
            self.souls[field] = ttk.Entry(numbers, width=8)
            self.souls[field].grid(row=0, column=2 * index + 1, padx=(0, 12))

        crafting = ttk.LabelFrame(gear, text="制造能力", padding=8)
        crafting.pack(fill="x", pady=(0, 10))
        self.crafting = {}
        for label, (key, _) in CRAFTING_FIELDS.items():
            ttk.Label(crafting, text=label).pack(side="left", padx=(0, 4))
            box = ttk.Spinbox(crafting, from_=0, to=CRAFTING_MAX_LEVEL, width=6)
            box.pack(side="left", padx=(0, 12))
            self.crafting[key] = box
        ttk.Label(crafting, text=f"填写特性等级（0–{CRAFTING_MAX_LEVEL}），留空沿用游戏数值。").pack(side="left")

        equipment = ttk.LabelFrame(gear, text="身上装备", padding=8)
        equipment.pack(fill="x", pady=(0, 10))
        self.equipment = []
        for index, name in enumerate(EQUIPMENT_SLOTS):
            ttk.Label(equipment, text=name).grid(row=0, column=index, sticky="w", padx=3)
            self.equipment.append(self.choice(equipment, 1, index))

        skills = ttk.LabelFrame(gear, text="三魂与三类技能", padding=8)
        skills.pack(fill="x")
        for index, element in enumerate(ELEMENTS[:5], 1):
            ttk.Label(skills, text=element).grid(row=0, column=index, sticky="w", padx=3)
        self.loadouts = {}
        for row, kind in enumerate(LOADOUTS, 1):
            ttk.Label(skills, text=kind).grid(row=row, column=0, sticky="w", padx=(0, 8))
            self.loadouts[kind] = [self.choice(skills, row, index) for index in range(1, 6)]

        self.empty_label = "（空槽）"
        self.keep_label = "（保留当前）"
        self.run(self.load)

    @staticmethod
    def item_table(parent, columns, selectmode, on_sort, on_scroll=None):
        frame = ttk.Frame(parent)
        frame.pack(fill="both", expand=True)
        tree = ttk.Treeview(frame, columns=[name for name, _ in columns], show="headings", selectmode=selectmode)
        for name, width in columns:
            tree.heading(name, text=name, command=lambda column=name: on_sort(column))
            tree.column(name, width=width, anchor="e" if name in ("价值", "目标数量") else "w", stretch=name == "名称")
        scroll = ttk.Scrollbar(frame, command=tree.yview)
        def update_scroll(first, last):
            scroll.set(first, last)
            if on_scroll:
                on_scroll()

        tree.configure(yscrollcommand=update_scroll)
        scroll.pack(side="right", fill="y")
        tree.pack(fill="both", expand=True)
        return tree

    @staticmethod
    def choice(parent, row, column):
        box = ttk.Combobox(parent, width=18, state="readonly")
        box.grid(row=row, column=column, padx=3, pady=3, sticky="ew")
        parent.columnconfigure(column, weight=1)
        return box

    def load(self):
        self.data = read_preset()
        self.render()

    def connect(self, game):
        if self.backend and self.backend.game is game:
            return
        if self.backend:
            self.backend.inventory.finish_pending()
        draft = self.collect() if self.backend and self.data else self.data
        backend = Protagonist(game)
        self.backend = backend
        self.data = draft if draft is not None else read_preset()
        self.render()

    def finish_pending(self):
        self.finish_quantity()
        if self.backend:
            self.backend.inventory.finish_pending()

    def connected(self):
        if not self.backend or not self.backend.game.is_running():
            raise ValueError("请先连接游戏并打开主角页。")
        return self.backend

    def render(self):
        if not self.data:
            return
        for field, box in self.souls.items():
            box.delete(0, tk.END)
            value = self.data["souls"][field]
            if value is not None:
                box.insert(0, value)
        for key, box in self.crafting.items():
            level = self.data.get("crafting", {}).get(key)
            box.set("" if level is None else level)
        for index, (box, types) in enumerate(zip(self.equipment, EQUIPMENT_SLOTS.values())):
            options = {key: self.backend.inventory.items[key].name for key, kind in self.backend.gear.items()
                       if kind in types} if self.backend else {}
            self.fill_choices(box, options, self.data["equipment"][index], keep=True)
        for kind, boxes in self.loadouts.items():
            for index, box in enumerate(boxes):
                options = {key: ability.name for key, ability in self.backend.abilities[kind].items()
                           if ability.element == index or not 0 <= ability.element < 5} if self.backend else {}
                self.fill_choices(box, options, self.data["loadouts"][kind][index])
        self.render_items()
        self.filter_items()

    def fill_choices(self, box, names, selected, *, keep=False):
        if selected:
            names.setdefault(selected, selected)
        labels = {key: f"{name} [{key}]" for key, name in names.items()}
        controls = (self.keep_label, self.empty_label) if keep else (self.empty_label,)
        box["values"] = (*controls, *sorted(labels.values()))
        box.set(self.keep_label if keep and selected is None else labels.get(selected, self.empty_label))

    def render_items(self):
        rows = []
        for key, count in (self.data["items"].items() if self.data else ()):
            item = self.backend.inventory.items.get(key) if self.backend else None
            values = (item.name, item.value, count) if item else ("物品未载入", None, count)
            rows.append((key, values))
        self.render_table(self.items, rows, self.items_order)

    def filter_items(self, *_):
        query = self.search.get().strip().casefold()
        category = self.category.get()
        items = self.backend.inventory.items.items() if self.backend else ()
        rows = [(key, (item.name, item.kind, item.value)) for key, item in items
                if (category == "全部" or item.kind == category)
                and query in f"{item.name} {item.kind} {key}".casefold()]
        self.render_table(self.catalog, rows, self.catalog_order)

    @staticmethod
    def render_table(tree, rows, order):
        column, descending = order
        columns = tree["columns"]
        index = columns.index(column)
        for name in columns:
            arrow = (" ▼" if descending else " ▲") if name == column else ""
            tree.heading(name, text=name + arrow)
        selection = tree.selection()
        tree.delete(*tree.get_children())
        for key, values in sorted(rows, key=lambda row: (row[1][index] is not None, row[1][index]), reverse=descending):
            tree.insert("", "end", iid=key, values=tuple("—" if value is None else value for value in values))
        tree.selection_set([key for key in selection if tree.exists(key)])

    def sort_catalog(self, column):
        previous, descending = self.catalog_order
        self.catalog_order = (column, not descending if previous == column else column == "价值")
        self.filter_items()

    def sort_items(self, column):
        self.finish_quantity()
        previous, descending = self.items_order
        self.items_order = (column, not descending if previous == column else column in ("价值", "目标数量"))
        self.render_items()

    def add_items(self):
        self.connected()
        selection = self.catalog.selection()
        if not selection:
            raise ValueError("请先从总物品中选择物品。")
        quantities = self.data["items"].copy()
        for key in selection:
            quantities.setdefault(key, 1)
        self.save_items(quantities)
        self.items.selection_set(selection)
        self.items.see(selection[0])

    def remove_items(self):
        selection = self.items.selection()
        if selection:
            self.save_items({key: count for key, count in self.data["items"].items() if key not in selection})

    def edit_quantity(self, event):
        key = self.items.identify_row(event.y)
        if not key or self.items.identify_column(event.x) != "#3":
            return
        if self.quantity_editor:
            self.finish_quantity()
        entry = ttk.Entry(self.items, justify="right")
        self.quantity_editor = entry, key
        entry.insert(0, self.data["items"][key])
        entry.selection_range(0, tk.END)
        entry.bind("<Return>", self.finish_quantity)
        entry.bind("<FocusOut>", self.finish_quantity)
        entry.bind("<Escape>", lambda _: self.finish_quantity(save=False))
        self.position_quantity_editor()
        entry.focus_set()
        return "break"

    def position_quantity_editor(self, _=None):
        if self.quantity_editor:
            entry, key = self.quantity_editor
            bounds = self.items.bbox(key, "#3")
            if bounds:
                x, y, width, height = bounds
                entry.place(x=x, y=y, width=width, height=height)
            else:
                self.finish_quantity()

    def finish_quantity(self, _=None, *, save=True):
        if not self.quantity_editor:
            return
        entry, key = self.quantity_editor
        self.quantity_editor = None
        value = entry.get().strip()
        entry.destroy()
        if save:
            try:
                quantity = int(value)
                if not 1 <= quantity <= ITEM_LIMIT:
                    raise ValueError
            except ValueError:
                self.status.set(f"目标数量请输入 1 到 {ITEM_LIMIT} 之间的整数。")
            else:
                if quantity != self.data["items"][key]:
                    self.run(lambda: self.save_items({**self.data["items"], key: quantity}))
        return "break"

    def save_items(self, quantities):
        if quantities == self.data["items"]:
            return
        persisted = read_preset()
        save_preset({**persisted, "items": quantities})
        self.data["items"] = quantities
        self.render_items()
        self.status.set("背包配置已自动保存。")

    def collect(self):
        def key(box):
            label = box.get()
            if label == self.keep_label:
                return None
            return "" if label == self.empty_label else label.rsplit("[", 1)[-1].rstrip("]")

        try:
            souls = {}
            for name, box in self.souls.items():
                value = box.get().strip()
                souls[name] = None if name == "武魂点" and not value else int(value)
        except ValueError:
            raise ValueError("三魂点数和重数请输入整数。武魂点也可以留空。") from None
        try:
            crafting = {key: int(value) if (value := box.get().strip()) else None
                        for key, box in self.crafting.items()}
        except ValueError:
            raise ValueError("制造特性等级请输入整数，或留空。") from None
        return {**self.data, "equipment": [key(box) for box in self.equipment], "souls": souls,
                "crafting": crafting,
                "loadouts": {kind: [key(box) for box in boxes] for kind, boxes in self.loadouts.items()}}

    def save(self):
        self.finish_quantity()
        backend = self.connected()
        draft = self.collect()
        backend.validate(draft)
        save_preset(draft)
        self.data = draft
        self.status.set("主角配置已保存，下次打开修改器可直接套用。")

    def apply(self):
        backend = self.connected()
        self.save()
        added = backend.apply(self.data)
        crafting = "制造特性已套用，请重开制造界面查看。" if any(
            level is not None for level in self.data["crafting"].values()
        ) else ""
        self.status.set(f"装备和魂技已套用，背包补入 {added} 件物品。{crafting}")
