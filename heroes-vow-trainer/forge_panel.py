"""Crafting materials and the maximum crafting power controls."""

import tkinter as tk
from tkinter import ttk

from forge import MAX_CRAFT_POWER, ForgePower, ForgeSoul, add_materials, recipes


RANDOM_SOUL = "按游戏随机"


class ForgePanel:
    def __init__(self, frame, run, status, on_power_changed):
        self.run = run
        self.status = status
        self.on_power_changed = on_power_changed
        self.inventory = None
        self.power = None
        self.affix = None
        self.soul_recipe = None
        self.soul_options = {}
        self.recipes = {}
        self.counts = {}
        self.options = {}
        bar = ttk.Frame(frame)
        bar.pack(fill="x", pady=(0, 10))
        self.maximum = tk.BooleanVar()
        ttk.Checkbutton(bar, text="制造能力满值",
                        variable=self.maximum, command=lambda: run(self.toggle_power)).pack(side="left")
        ttk.Label(bar, text=f"锻造力、纺织力各 {MAX_CRAFT_POWER}，精力和心情保持满值。").pack(
            side="left", padx=12
        )

        selection = ttk.Frame(frame)
        selection.pack(fill="x", pady=(0, 10))
        ttk.Label(selection, text="搜索装备").pack(side="left")
        self.query = tk.StringVar()
        ttk.Entry(selection, width=18, textvariable=self.query).pack(side="left", padx=(6, 12))
        self.equipment = ttk.Combobox(selection, state="readonly", width=30)
        self.equipment.pack(side="left", padx=(0, 12))
        ttk.Label(selection, text="打造份数").pack(side="left")
        self.copies = tk.StringVar(value="1")
        ttk.Spinbox(selection, from_=1, to=999, textvariable=self.copies, width=7).pack(side="left", padx=6)
        ttk.Button(selection, text="添加材料", command=lambda: run(self.add)).pack(side="left", padx=(0, 6))
        self.equipment.bind("<<ComboboxSelected>>", lambda _: run(self.refresh_recipe))
        self.copies.trace_add("write", self.render_materials)
        self.query.trace_add("write", self.filter_equipment)

        soul_bar = ttk.Frame(frame)
        soul_bar.pack(fill="x", pady=(0, 10))
        ttk.Label(soul_bar, text="成品武魂").pack(side="left")
        self.soul_choice = ttk.Combobox(soul_bar, state="disabled", width=18, values=(RANDOM_SOUL,))
        self.soul_choice.set(RANDOM_SOUL)
        self.soul_choice.pack(side="left", padx=(6, 12))
        self.soul_choice.bind("<<ComboboxSelected>>", lambda _: run(self.select_soul))
        ttk.Label(soul_bar, text="仅对主角成功打造上方所选装备时生效。").pack(side="left")

        table_frame = ttk.Frame(frame)
        table_frame.pack(fill="both", expand=True)
        columns = (("材料", 200), ("每份用量", 90), ("本次添加", 100), ("背包持有", 100))
        self.materials = ttk.Treeview(table_frame, columns=[name for name, _ in columns],
                                      show="headings", selectmode="none")
        for index, (name, width) in enumerate(columns):
            self.materials.heading(name, text=name)
            self.materials.column(name, width=width, stretch=index == 0, anchor="w" if index == 0 else "e")
        scroll = ttk.Scrollbar(table_frame, command=self.materials.yview)
        scroll.pack(side="right", fill="y")
        self.materials.configure(yscrollcommand=scroll.set)
        self.materials.pack(fill="both", expand=True)

    def connect_power(self, game):
        if self.power is None:
            self.power = ForgePower(game)

    def connect(self, inventory):
        if self.inventory is not inventory:
            self.connect_power(inventory.game)
            if self.affix is None:
                self.affix = ForgeSoul(inventory.game)
            self.recipes = recipes(inventory)
            self.inventory = inventory
        self.counts = inventory.quantities()
        self.filter_equipment()

    def disconnect(self):
        if self.affix:
            self.affix.close()
        if self.power:
            self.power.close()
        self.maximum.set(False)
        self.inventory = self.power = None
        self.affix = None
        self.recipes = {}
        self.counts = {}
        self.filter_equipment()

    def toggle_power(self):
        try:
            if self.power is None or not self.power.game.is_running():
                raise ValueError("请先连接游戏。")
            self.power.set_enabled(self.maximum.get())
        finally:
            self.maximum.set(bool(self.power and self.power.enabled))
        state = "已开启" if self.maximum.get() else "已关闭"
        self.status.set(f"制造能力满值{state}。请重新打开游戏的制造界面。")
        self.on_power_changed()

    def filter_equipment(self, *_):
        query = self.query.get().strip().casefold()
        selected = self.equipment.get()
        self.options = {
            self.inventory.items[key].name: key for key in self.recipes
            if query in f"{self.inventory.items[key].name} {key}".casefold()
        }
        self.equipment["values"] = labels = sorted(self.options)
        self.equipment.set(selected if selected in self.options else next(iter(labels), ""))
        self.run(self.refresh_recipe)

    def refresh_recipe(self):
        recipe = self.options.get(self.equipment.get())
        if recipe != self.soul_recipe:
            if self.affix:
                self.affix.clear()
            self.soul_options = self.affix.options(self.affix.equipment(recipe)) if recipe else {}
            self.soul_recipe = recipe
            self.soul_choice.configure(values=(RANDOM_SOUL, *self.soul_options),
                                       state="readonly" if self.soul_options else "disabled")
            self.soul_choice.set(RANDOM_SOUL)
        self.render_materials()

    def select_soul(self):
        label = self.soul_choice.get()
        if not self.affix or not self.affix.game.is_running() or self.soul_recipe is None:
            raise ValueError("请先连接游戏并选择要打造的装备。")
        try:
            if label == RANDOM_SOUL:
                self.affix.clear()
            else:
                self.affix.select(self.affix.equipment(self.soul_recipe), self.soul_options[label])
        except (OSError, ValueError):
            self.affix.clear()
            self.soul_choice.set(RANDOM_SOUL)
            raise
        self.status.set(f"「{self.equipment.get()}」的成品武魂已设为「{label}」。")

    def render_materials(self, *_):
        self.materials.delete(*self.materials.get_children())
        materials = self.recipes.get(self.options.get(self.equipment.get()), {})
        try:
            copies = int(self.copies.get())
        except ValueError:
            copies = 0
        for key, quantity in materials.items():
            item = self.inventory.items[key]
            self.materials.insert("", "end", values=(item.name, quantity, quantity * copies if copies > 0 else "—",
                                                      self.counts.get(key, 0)))

    def add(self):
        key = self.options.get(self.equipment.get())
        if key is None or self.inventory is None or not self.inventory.game.is_running():
            raise ValueError("请先连接游戏并选择要打造的装备。")
        try:
            copies = int(self.copies.get())
        except ValueError:
            raise ValueError("打造份数请输入正整数。") from None
        total = add_materials(self.inventory, self.recipes[key], copies)
        self.counts = self.inventory.quantities()
        self.render_materials()
        self.status.set(f"已为「{self.inventory.items[key].name}」添加 {copies} 份材料，共 {total} 件。")
