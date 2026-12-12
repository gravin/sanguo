"""Sortable live officer table and soul/skill equipment editor."""

import tkinter as tk
from dataclasses import replace
from tkinter import messagebox, ttk

from domestic import DOMESTIC_JOBS, Domestic
from forge_panel import ForgePanel
from inventory import ITEM_CATEGORIES, Inventory
from live import ATTRIBUTES, BATTLE_WEAPONS, CITY_FIELDS, ELEMENTS, LOADOUTS, SOULS, GameMemory, officer_field_bounds
from protagonist_panel import ProtagonistPanel
from social import SocialRules
from vitals import PlayerVitals


OFFICER_TEXT_COLUMNS = {
    "姓名": "name", "所在位置": "location", "身份": "status", "势力": "faction", "性别": "gender",
    "喜欢的话题": "liked_topics", "喜欢的礼物": "liked_gifts",
}
COLUMNS = (*OFFICER_TEXT_COLUMNS, *ATTRIBUTES, "金钱", "忠诚", *(f"{soul}重数" for soul in SOULS))
ABILITY_COLUMNS = ("名称", "品阶", "魂点")


class LiveTrainer:
    def __init__(self, root):
        self.root = root
        self.game = None
        self.social_rules = None
        self.vitals = None
        self.rows = {}
        self.identifier = None
        self.original = {}
        self.undo_record = None
        self.inventory = None
        self.private_troops = {}
        self.cities = {}
        self.domestic = None
        self.domestic_cities = {}
        self.social_timer = None
        self.vitals_timer = None
        self.unlimited_social = tk.BooleanVar(value=True)
        self.guaranteed_confession = tk.BooleanVar(value=False)
        self.item_counts = {}
        self.item_order = ("名称", False)
        self.order = ("姓名", False)
        self.catalogs = {}
        self.ability = None
        self.inputs = {}
        self.status = tk.StringVar(value="在游戏中进入剧本并暂停，然后连接。")
        self.officer_query = tk.StringVar()
        self.officer_gender = tk.StringVar(value="全部")
        self.officer_status_flags = {}
        self.all_officers = tk.BooleanVar()
        self.name = tk.StringVar(value="从左侧选择武将")
        self.kind = tk.StringVar(value="武魂")
        self.slot = tk.StringVar()
        self.ability_query = tk.StringVar()
        self.ability_weapon = tk.StringVar(value="全部")
        self.description = tk.StringVar()

        root.title("英雄立志传：三国志 · 实时修改器")
        root.geometry("1400x725")
        root.minsize(1120, 620)
        root.protocol("WM_DELETE_WINDOW", self.close)
        page = ttk.Frame(root, padding=12)
        page.pack(fill="both", expand=True)
        toolbar = ttk.Frame(page)
        toolbar.pack(fill="x", pady=(0, 10))
        ttk.Button(toolbar, text="连接游戏", command=lambda: self.run(self.attach)).pack(side="left")
        ttk.Checkbutton(toolbar, text="无限互动", variable=self.unlimited_social,
                        command=self.toggle_unlimited_social).pack(side="left", padx=(12, 0))
        ttk.Checkbutton(toolbar, text="表白／求婚／结义必定成功", variable=self.guaranteed_confession,
                        command=lambda: self.run(self.toggle_guaranteed_confession)).pack(side="left", padx=(12, 0))
        workspace = ttk.Notebook(page)
        workspace.pack(fill="both", expand=True)
        officer_page = ttk.Frame(workspace, padding=9)
        item_page = ttk.Frame(workspace, padding=9)
        self.forge_page = ttk.Frame(workspace, padding=9)
        troop_page = ttk.Frame(workspace, padding=9)
        city_page = ttk.Frame(workspace, padding=9)
        domestic_page = ttk.Frame(workspace, padding=9)
        self.protagonist_page = ttk.Frame(workspace, padding=9)
        workspace.add(officer_page, text="武将")
        workspace.add(self.protagonist_page, text="主角")
        workspace.add(item_page, text="物品")
        workspace.add(self.forge_page, text="打造")
        workspace.add(troop_page, text="私军")
        workspace.add(city_page, text="城市")
        workspace.add(domestic_page, text="内政")
        officer_bar = ttk.Frame(officer_page)
        officer_bar.pack(fill="x", pady=(0, 8))
        ttk.Button(officer_bar, text="刷新武将", command=lambda: self.run(self.refresh)).pack(side="left")
        ttk.Button(officer_bar, text="撤销上次武将修改", command=lambda: self.run(self.undo)).pack(side="right")
        ttk.Checkbutton(officer_bar, text="包含生成武将", variable=self.all_officers,
                        command=lambda: self.run(self.refresh)).pack(side="right", padx=12)
        ttk.Label(officer_bar, text="搜索姓名或编号").pack(side="left", padx=(12, 4))
        ttk.Entry(officer_bar, textvariable=self.officer_query, width=22).pack(side="left")
        self.officer_query.trace_add("write", self.render_officers)
        ttk.Label(officer_bar, text="性别").pack(side="left", padx=(12, 4))
        self.officer_gender_box = ttk.Combobox(officer_bar, textvariable=self.officer_gender,
                                              values=("全部",), width=8, state="readonly")
        self.officer_gender_box.pack(side="left")
        self.officer_gender_box.bind("<<ComboboxSelected>>", self.render_officers)
        status_bar = ttk.Frame(officer_page)
        status_bar.pack(fill="x", pady=(0, 8))
        ttk.Label(status_bar, text="身份").pack(side="left", padx=(0, 8))
        ttk.Button(status_bar, text="全部身份", command=self.clear_officer_statuses).pack(side="left")
        self.officer_status_options = ttk.Frame(status_bar)
        self.officer_status_options.pack(side="left", padx=8)

        panels = ttk.Panedwindow(officer_page, orient="horizontal")
        panels.pack(fill="both", expand=True)
        left = ttk.Frame(panels, width=640)
        left.grid_propagate(False)
        right = ttk.Frame(panels, padding=(10, 0, 0, 0), width=375)
        panels.add(left, weight=4)
        panels.add(right, weight=2)
        self.officers = self.scrolling_table(left, COLUMNS)
        for column in COLUMNS:
            self.officers.heading(column, text=column, command=lambda col=column: self.sort(col))
            width = {"姓名": 95, "所在位置": 115, "势力": 85, "金钱": 95,
                     "喜欢的话题": 165, "喜欢的礼物": 165}.get(column, 60)
            self.officers.column(column, width=width, minwidth=48,
                                 anchor="w" if column in OFFICER_TEXT_COLUMNS else "e")
        self.officers.bind("<<TreeviewSelect>>", lambda _: self.run(self.select_officer))

        ttk.Label(right, textvariable=self.name, font=("Microsoft YaHei UI", 13, "bold")).pack(anchor="w")
        tabs = ttk.Notebook(right)
        tabs.pack(fill="both", expand=True, pady=(8, 0))
        numbers = ttk.Frame(tabs, padding=10)
        gear = ttk.Frame(tabs, padding=10)
        tabs.add(numbers, text="数值")
        tabs.add(gear, text="魂与技能")
        self.make_number_panel(numbers)
        self.make_gear_panel(gear)
        self.make_items_panel(item_page)
        self.make_troop_panel(troop_page)
        self.make_city_panel(city_page)
        self.make_domestic_panel(domestic_page)
        self.protagonist = ProtagonistPanel(self.protagonist_page, self.run, self.status)
        self.forge = ForgePanel(self.forge_page, self.run, self.status, self.restart_vitals)
        page_refresh = {
            str(self.protagonist_page): lambda: self.protagonist.connect(self.game),
            str(item_page): self.refresh_items,
            str(self.forge_page): self.refresh_forge,
            str(troop_page): self.refresh_private_troops,
            str(city_page): self.refresh_cities,
            str(domestic_page): self.refresh_domestic,
        }

        def refresh_current_page(_):
            refresh = page_refresh.get(workspace.select())
            if self.game and refresh:
                self.run(refresh)

        workspace.bind("<<NotebookTabChanged>>", refresh_current_page)
        ttk.Label(page, textvariable=self.status, wraplength=1300).pack(anchor="w", pady=(10, 0))

    @staticmethod
    def scrolling_table(parent, columns):
        parent.rowconfigure(0, weight=1)
        parent.columnconfigure(0, weight=1)
        table = ttk.Treeview(parent, columns=columns, show="headings", selectmode="browse")
        table.grid(row=0, column=0, sticky="nsew")
        vertical = ttk.Scrollbar(parent, command=table.yview)
        vertical.grid(row=0, column=1, sticky="ns")
        horizontal = ttk.Scrollbar(parent, orient="horizontal", command=table.xview)
        horizontal.grid(row=1, column=0, sticky="ew")
        table.configure(yscrollcommand=vertical.set, xscrollcommand=horizontal.set)
        return table

    def make_number_panel(self, form):
        def limit_label(field):
            return f"最多 {officer_field_bounds(field)[1]:,}"

        def heading(row, labels):
            for column, (label, field) in enumerate(labels):
                text = f"{label}（{limit_label(field)}）" if field else label
                ttk.Label(form, text=text).grid(row=row, column=column, padx=5, sticky="sw")

        def entry(field, row, column):
            value = tk.StringVar()
            box = ttk.Entry(form, textvariable=value, width=12, state="disabled")
            box.grid(row=row, column=column, padx=5, pady=1, sticky="ew")
            self.inputs[field] = value, box

        heading(0, (("属性", None), ("基础值", ATTRIBUTES[0]), ("资质", f"{ATTRIBUTES[0]}资质")))
        for row, label in enumerate(ATTRIBUTES, 1):
            ttk.Label(form, text=label).grid(row=row, column=0, sticky="w")
            entry(label, row, 1)
            entry(f"{label}资质", row, 2)
        ttk.Separator(form).grid(row=7, columnspan=3, sticky="ew", pady=4)
        heading(8, (("三魂", None), ("魂点", f"{SOULS[0]}点"), ("重数", f"{SOULS[0]}重数")))
        for row, label in enumerate(SOULS, 9):
            ttk.Label(form, text=label).grid(row=row, column=0, sticky="w")
            entry(f"{label}点", row, 1)
            entry(f"{label}重数", row, 2)
        for row, label in enumerate(("金钱", "忠诚"), 12):
            ttk.Label(form, text=label).grid(row=row, column=0, sticky="w")
            entry(label, row, 1)
            ttk.Label(form, text=limit_label(label)).grid(row=row, column=2, padx=5, sticky="w")
        ttk.Button(form, text="写入当前游戏", command=lambda: self.run(self.write_values)).grid(
            row=14, columnspan=3, sticky="ew", pady=(8, 0)
        )

    def make_gear_panel(self, frame):
        ttk.Label(frame, text="类别").pack(anchor="w")
        kind_box = ttk.Combobox(frame, textvariable=self.kind, values=tuple(LOADOUTS), state="readonly")
        kind_box.pack(fill="x", pady=(3, 8))
        kind_box.bind("<<ComboboxSelected>>", lambda _: self.run(self.show_gear))
        ttk.Label(frame, text="当前装备槽").pack(anchor="w")
        self.slots = ttk.Combobox(frame, textvariable=self.slot, state="readonly")
        self.slots.pack(fill="x", pady=(3, 8))
        ttk.Label(frame, text="搜索魂技名称或编号").pack(anchor="w")
        ttk.Entry(frame, textvariable=self.ability_query).pack(fill="x", pady=(3, 6))
        self.weapon_filter = ttk.Frame(frame)
        ttk.Label(self.weapon_filter, text="武器类型").pack(side="left")
        weapons = ttk.Combobox(self.weapon_filter, textvariable=self.ability_weapon,
                               values=("全部", "不限武器", *BATTLE_WEAPONS.values()),
                               state="readonly", width=14)
        weapons.pack(side="left", padx=(8, 0))
        weapons.bind("<<ComboboxSelected>>", self.render_abilities)
        container = ttk.Frame(frame)
        container.pack(fill="both", expand=True)
        self.ability_container = container
        self.abilities = self.scrolling_table(container, (*ABILITY_COLUMNS, "武器要求"))
        self.abilities.configure(displaycolumns=ABILITY_COLUMNS)
        for column, width in (("名称", 150), ("品阶", 48), ("魂点", 52), ("武器要求", 165)):
            self.abilities.heading(column, text=column)
            self.abilities.column(column, width=width, minwidth=45,
                                  anchor="w" if column in {"名称", "武器要求"} else "e")
        self.abilities.bind("<<TreeviewSelect>>", self.select_ability)
        self.ability_query.trace_add("write", self.render_abilities)
        ttk.Label(frame, textvariable=self.description, wraplength=340).pack(fill="x", pady=6)
        ttk.Button(frame, text="装备到当前槽", command=lambda: self.run(self.equip)).pack(fill="x")

    def make_items_panel(self, frame):
        self.item_query = tk.StringVar()
        self.item_kind = tk.StringVar(value="全部")
        self.item_owner = tk.StringVar(value="连接游戏后显示主角背包")
        self.item_quantity = tk.StringVar(value="1")
        self.item_detail = tk.StringVar()
        bar = ttk.Frame(frame)
        bar.pack(fill="x", pady=(0, 9))
        ttk.Label(bar, text="搜索名称或编号").pack(side="left")
        ttk.Entry(bar, textvariable=self.item_query, width=24).pack(side="left", padx=6)
        kinds = ttk.Combobox(bar, textvariable=self.item_kind, state="readonly", width=12,
                             values=ITEM_CATEGORIES)
        kinds.pack(side="left", padx=6)
        ttk.Button(bar, text="刷新背包", command=lambda: self.run(self.refresh_items)).pack(side="left")
        ttk.Label(bar, textvariable=self.item_owner).pack(side="right")
        listing = ttk.Frame(frame)
        listing.pack(fill="both", expand=True)
        self.item_columns = ("名称", "类别", "品阶", "价值", "持有")
        self.item_list = self.scrolling_table(listing, self.item_columns)
        for column, width in zip(self.item_columns, (280, 125, 80, 110, 95)):
            self.item_list.heading(column, text=column, command=lambda col=column: self.sort_items(col))
            self.item_list.column(column, width=width, minwidth=65,
                                  anchor="w" if column in self.item_columns[:2] else "e")
        self.item_list.bind("<<TreeviewSelect>>", self.select_item)
        self.item_query.trace_add("write", self.render_items)
        self.item_kind.trace_add("write", self.render_items)
        bottom = ttk.Frame(frame)
        bottom.pack(fill="x", pady=(9, 0))
        ttk.Label(bottom, textvariable=self.item_detail, wraplength=760).pack(side="left")
        ttk.Button(bottom, text="添加到主角背包", command=lambda: self.run(self.add_item)).pack(side="right")
        ttk.Spinbox(bottom, from_=1, to=999, textvariable=self.item_quantity, width=6).pack(side="right", padx=8)
        ttk.Label(bottom, text="数量").pack(side="right")

    def make_city_panel(self, frame):
        ttk.Button(frame, text="刷新城市", command=lambda: self.run(self.refresh_cities)).pack(anchor="w")
        listing = ttk.Frame(frame)
        listing.pack(fill="both", expand=True, pady=8)
        self.city_table = self.scrolling_table(listing, ("城市", *CITY_FIELDS))
        for field in ("城市", *CITY_FIELDS):
            self.city_table.heading(field, text=field)
            self.city_table.column(field, width=125, anchor="w" if field == "城市" else "e")
        self.city_table.bind("<<TreeviewSelect>>", lambda _: self.run(self.show_city))
        form = ttk.Frame(frame)
        form.pack(fill="x")
        self.city_inputs = {}
        for field in CITY_FIELDS:
            ttk.Label(form, text=field).pack(side="left")
            value = tk.StringVar()
            entry = ttk.Entry(form, textvariable=value, width=13, state="disabled")
            entry.pack(side="left", padx=(5, 15))
            self.city_inputs[field] = value, entry
        self.city_write_button = ttk.Button(form, text="写入选中城市", state="disabled",
                                            command=lambda: self.run(self.write_city))
        self.city_write_button.pack(side="right")
        troops = ttk.LabelFrame(frame, text="正式部队", padding=8)
        troops.pack(fill="both", expand=True, pady=(10, 0))
        self.city_fill_button = ttk.Button(troops, text="补满本城正式部队", state="disabled",
                                           command=lambda: self.run(self.fill_city_troops))
        self.city_fill_button.pack(anchor="e", pady=(0, 5))
        troop_listing = ttk.Frame(troops)
        troop_listing.pack(fill="both", expand=True)
        columns = ("部队编号", "兵种", "军政负责人", "兵力", "士气", "经验", "征兵", "训练")
        self.city_troop_table = self.scrolling_table(troop_listing, columns)
        for label in columns:
            self.city_troop_table.heading(label, text=label)
            self.city_troop_table.column(label, width=105, anchor="center")

    def refresh_cities(self):
        self.connected()
        selected = self.city_table.selection()
        self.cities = {city.identifier: city for city in self.game.owned_cities()}
        self.city_table.delete(*self.city_table.get_children())
        for city in self.cities.values():
            self.city_table.insert("", "end", iid=city.identifier,
                                   values=(city.name, *(self.city_value_text(city.values[field])
                                                        for field in CITY_FIELDS)))
        if selected and selected[0] in self.cities:
            self.city_table.selection_set(selected[0])
        self.show_city()
        self.status.set(f"主角名下有 {len(self.cities)} 座城市。" if self.cities else "主角名下没有城市。")

    @staticmethod
    def city_value_text(value):
        return str(round(value, 2)) if isinstance(value, float) else str(value)

    def selected_city(self):
        selected = self.city_table.selection()
        return self.cities.get(selected[0]) if selected else None

    def show_city(self):
        city = self.selected_city()
        state = "normal" if city else "disabled"
        for field, (value, entry) in self.city_inputs.items():
            value.set(self.city_value_text(city.values[field]) if city else "")
            entry.configure(state=state)
        self.city_write_button.configure(state=state)
        self.city_fill_button.configure(state="disabled")
        self.city_troop_table.delete(*self.city_troop_table.get_children())
        if city is None:
            return
        troops = self.game.city_troops(city)
        for troop in troops:
            self.city_troop_table.insert("", "end", values=(
                troop.identifier, troop.kind, troop.officer or "—", f"{troop.strength}/{troop.capacity}",
                f"{troop.morale:.1f}/{troop.morale_limit}", f"{troop.experience}/{troop.experience_limit}",
                "开" if troop.recruiting else "关", "开" if troop.training else "关",
            ))
        if troops:
            self.city_fill_button.configure(state="normal")

    def fill_city_troops(self):
        self.connected()
        city = self.selected_city()
        if city is None:
            raise ValueError("请先选择主角名下的城市。")
        troops = self.game.fill_city_troops(city)
        self.show_city()
        reaches_limit = sum(not troop.needs_training for troop in troops)
        self.status.set(f"「{city.name}」{reaches_limit}/{len(troops)} 支正式部队的兵力、士气和经验已达上限。")

    def write_city(self):
        self.connected()
        city = self.selected_city()
        if city is None:
            raise ValueError("请先选择主角名下的城市。")
        values = {}
        for field, (variable, _) in self.city_inputs.items():
            text = variable.get().strip()
            if text == self.city_value_text(city.values[field]):
                continue
            parse = float if CITY_FIELDS[field][1] == "<f" else int
            try:
                values[field] = parse(text)
            except ValueError:
                raise ValueError(f"{field}请输入{'数值' if parse is float else '整数'}。") from None
        count = self.game.set_city_values(city, values)
        self.refresh_cities()
        self.status.set(f"已写入「{city.name}」的 {count} 项属性。" if count else "城市属性没有变化。")

    def make_domestic_panel(self, frame):
        bar = ttk.Frame(frame)
        bar.pack(fill="x")
        ttk.Label(bar, text="城市").pack(side="left")
        self.domestic_city_box = ttk.Combobox(bar, state="readonly", width=22)
        self.domestic_city_box.pack(side="left", padx=8)
        self.domestic_city_box.bind("<<ComboboxSelected>>", lambda _: self.run(self.show_domestic))
        ttk.Button(bar, text="刷新内政", command=lambda: self.run(self.refresh_domestic)).pack(side="left")
        self.auto_staff_button = ttk.Button(bar, text="自动分配", state="disabled",
                                            command=lambda: self.run(self.auto_staff))
        self.auto_staff_button.pack(side="right")
        listing = ttk.Frame(frame)
        listing.pack(fill="both", expand=True, pady=8)
        self.domestic_table = self.scrolling_table(listing, ("内政事项", "人数", "当前武将"))
        for name, width in (("内政事项", 145), ("人数", 65), ("当前武将", 685)):
            self.domestic_table.heading(name, text=name)
            self.domestic_table.column(name, width=width, anchor="center" if name == "人数" else "w")
        ttk.Label(
            frame, wraplength=1000,
            text="先按游戏规则分配内政，再按未满正式部队的数量补派军政负责人。优先用空闲武将，再从多人岗位调配，"
                 "比较统率、魅力、征兵和练兵。逐队开启征兵与训练，已满的部队无需补派。建议暂停游戏后执行。",
        ).pack(anchor="w")

    def refresh_domestic(self):
        self.connected()
        selected = self.domestic_city_box.get()
        self.domestic_cities = {f"{city.name} [{city.identifier}]": city for city in self.game.owned_cities()}
        self.domestic_city_box["values"] = tuple(self.domestic_cities)
        self.domestic_city_box.set(selected if selected in self.domestic_cities else "")
        self.show_domestic()
        if not self.domestic_cities:
            self.status.set("主角名下没有可分配内政的城市。")

    def show_domestic(self):
        city = self.domestic_cities.get(self.domestic_city_box.get())
        self.domestic_table.delete(*self.domestic_table.get_children())
        self.auto_staff_button.configure(state="disabled")
        if city is None:
            return
        jobs = {job: [] for job in (*DOMESTIC_JOBS, 0)}
        for name, job, state in self.domestic.assignments(city):
            jobs.setdefault(job, []).append(name if state == "执行中" else f"{name}（{state}）")
        for job, names in jobs.items():
            label = DOMESTIC_JOBS.get(job, f"岗位 {job}" if job else "未分配内政")
            self.domestic_table.insert("", "end", values=(label, len(names), "、".join(names) or "—"))
        for troop in self.game.city_troops(city):
            recruit = "开" if troop.recruiting else "关"
            train = "开" if troop.training else "关"
            self.domestic_table.insert("", "end", values=(
                f"{troop.kind} #{troop.identifier}", int(bool(troop.officer)),
                f"{troop.officer or '未派负责人'}　征兵 {recruit}　训练 {train}",
            ))
        if not self.domestic.pending:
            self.auto_staff_button.configure(state="normal")

    def auto_staff(self):
        self.connected()
        city = self.domestic_cities.get(self.domestic_city_box.get())
        if city is None:
            raise ValueError("请先选择主角名下的城市。")
        self.domestic.auto_staff(city)
        self.auto_staff_button.configure(state="disabled")
        self.status.set(f"正在为「{city.name}」分配内政。")
        self.root.after(100, lambda: self.run(lambda: self.read_staffing_result(city)))

    def read_staffing_result(self, city):
        try:
            complete = self.domestic.finish_pending()
        except (OSError, ValueError):
            self.refresh_domestic()
            raise
        if complete:
            troops = self.game.city_troops(city)
            needs_work = [troop for troop in troops if troop.needs_training]
            assigned = sum(bool(troop.officer and troop.recruiting and troop.training) for troop in needs_work)
            self.refresh_domestic()
            self.status.set(f"「{city.name}」已更新实际分工，{assigned}/{len(needs_work)} 支待补正式部队已安排征兵和训练。")
        else:
            self.root.after(200, lambda: self.run(lambda: self.read_staffing_result(city)))

    def finish_domestic_before_disconnect(self):
        if self.domestic and self.domestic.pending:
            raise ValueError("游戏还在分配内政，请等操作结束。")

    def make_troop_panel(self, frame):
        bar = ttk.Frame(frame)
        bar.pack(fill="x", pady=(0, 9))
        ttk.Button(bar, text="刷新驻城私军", command=lambda: self.run(self.refresh_private_troops)).pack(side="left")
        ttk.Button(bar, text="补满选中部队", command=lambda: self.run(self.fill_private_troop)).pack(side="right")
        listing = ttk.Frame(frame)
        listing.pack(fill="both", expand=True)
        columns = ("驻地", "部队编号", "兵种", "军政负责人", "兵力", "经验", "士气")
        self.troops = self.scrolling_table(listing, columns)
        for column in columns:
            self.troops.heading(column, text=column)
            self.troops.column(column, width=125, anchor="center")

    def refresh_private_troops(self):
        self.connected()
        selection = self.troops.selection()
        self.private_troops = {f"{t.city_id}:{t.identifier}": t for t in self.game.private_troops()}
        self.troops.delete(*self.troops.get_children())
        for identifier, troop in self.private_troops.items():
            self.troops.insert("", "end", iid=identifier, values=(
                troop.city, troop.identifier, troop.kind, troop.officer or "—",
                f"{troop.strength}/{troop.capacity}", f"{troop.experience}/{troop.experience_limit}",
                f"{troop.morale:.1f}/{troop.morale_limit}",
            ))
        if selection and selection[0] in self.private_troops:
            self.troops.selection_set(selection[0])
        self.status.set("请选择驻城私军。写入后重新打开游戏中的私军界面可查看。"
                        if self.private_troops else "当前没有驻城的私军部队。")

    def fill_private_troop(self):
        self.connected()
        selection = self.troops.selection()
        if not selection:
            raise ValueError("请先选中一支驻城私军部队。")
        troop = self.game.fill_private_troop(self.private_troops[selection[0]])
        self.refresh_private_troops()
        self.status.set(f"{troop.city} · {troop.kind} #{troop.identifier} · 兵力、经验和士气已补足。")

    def prepare_inventory(self):
        self.connected()
        if self.inventory:
            self.inventory.finish_pending()
        if self.inventory is None or self.inventory.player() != self.inventory.owner:
            self.inventory = Inventory(self.game)

    def refresh_forge(self):
        self.prepare_inventory()
        self.forge.connect(self.inventory)

    def refresh_items(self):
        self.prepare_inventory()
        identifier, address = self.inventory.owner
        name = self.game.string(self.game.pointer(address + 0x38))
        self.item_counts = self.inventory.quantities()
        self.item_owner.set(f"当前主角 · {name} [{identifier}]")
        self.render_items()

    def sort_items(self, column):
        old, reverse = self.item_order
        self.item_order = column, not reverse if old == column else column in ("品阶", "价值", "持有")
        self.render_items()

    def render_items(self, *_):
        selected = self.item_list.selection()
        self.item_list.delete(*self.item_list.get_children())
        self.item_detail.set("")
        if self.inventory is None:
            return
        query = self.item_query.get().strip().casefold()
        kind = self.item_kind.get()
        column, reverse = self.item_order
        index = self.item_columns.index(column)
        rows = [
            (i.identifier, (i.name, i.kind, i.level, i.value, self.item_counts.get(i.identifier, 0)))
            for i in self.inventory.items.values()
            if (kind == "全部" or i.kind == kind) and query in f"{i.name} {i.identifier}".casefold()
        ]
        for name in self.item_columns:
            arrow = (" ▼" if reverse else " ▲") if name == column else ""
            self.item_list.heading(name, text=name + arrow)
        for key, values in sorted(rows, key=lambda row: row[1][index], reverse=reverse):
            self.item_list.insert("", "end", iid=key, values=values)
        if selected and self.item_list.exists(selected[0]):
            self.item_list.selection_set(selected[0])

    def select_item(self, _):
        selection = self.item_list.selection()
        if selection and self.inventory:
            item = self.inventory.items[selection[0]]
            self.item_detail.set(item.description or item.name)

    def add_item(self):
        self.connected()
        selection = self.item_list.selection()
        if not selection or self.inventory is None:
            raise ValueError("请先选择一种物品。")
        if self.inventory.player() != self.inventory.owner:
            raise ValueError("当前主角已变化，请先刷新背包。")
        try:
            quantity = int(self.item_quantity.get())
        except ValueError:
            raise ValueError("数量请输入整数。") from None
        item = self.inventory.items[selection[0]]
        total = self.inventory.add(item.identifier, quantity)
        self.refresh_items()
        self.status.set(f"已添加 {quantity} 个「{item.name}」，背包现有 {total} 个。")

    def stop_unlimited_social(self):
        if self.social_timer is not None:
            self.root.after_cancel(self.social_timer)
            self.social_timer = None

    def toggle_guaranteed_confession(self):
        enabled = self.guaranteed_confession.get()
        if self.game is None or not self.game.is_running():
            self.status.set("已勾选表白／求婚／结义必定成功，连接游戏后自动生效。"
                            if enabled else "表白／求婚／结义必定成功已关闭。")
            return
        try:
            self.social_rules.set_enabled(enabled)
        except (OSError, ValueError):
            self.guaranteed_confession.set(not enabled)
            raise
        self.status.set("已开启表白、求婚、结义必成，以及饮酒加成和主角恢复。请重新展开游戏里的提案。"
                        if enabled else "已恢复原有社交判定。请重新展开游戏里的提案。")
        self.restart_vitals()

    def restart_vitals(self):
        self.stop_vitals()
        self.tick_vitals()

    def stop_vitals(self):
        if self.vitals_timer is not None:
            self.root.after_cancel(self.vitals_timer)
            self.vitals_timer = None

    def tick_vitals(self):
        self.vitals_timer = None
        social = self.guaranteed_confession.get()
        forge = bool(self.forge.power and self.forge.power.enabled)
        if not (social or forge) or self.game is None or not self.game.is_running():
            return
        try:
            self.vitals.maintain(social=social, forge=forge)
        except (OSError, ValueError) as error:
            self.status.set(f"暂时无法恢复主角，稍后重试。{error}")
        else:
            if self.status.get().startswith("暂时无法恢复主角，稍后重试。"):
                self.status.set("已恢复主角自动恢复功能。")
        self.vitals_timer = self.root.after(400, self.tick_vitals)

    def toggle_unlimited_social(self):
        self.stop_unlimited_social()
        if not self.unlimited_social.get():
            self.status.set("无限互动已关闭。")
            return
        if self.game is None:
            self.status.set("已勾选无限互动，连接游戏后自动生效。")
            return
        self.status.set("已开启无限互动：话题、送礼和社交兴趣同时生效。")
        self.tick_unlimited_social()

    def tick_unlimited_social(self):
        self.social_timer = None
        if not self.unlimited_social.get():
            return
        try:
            target = self.game.conversation_officer()
            if target:
                self.game.refill_social_actions(target, True, True, social_interest=True)
        except (OSError, ValueError) as error:
            if not self.game.is_running():
                self.status.set("游戏连接已断开，重新连接后恢复无限互动。")
                return
            self.status.set(f"暂时无法读取对话，稍后重试。{error}")
        else:
            if self.status.get().startswith("暂时无法读取对话，稍后重试。"):
                self.status.set("已恢复无限互动。")
        self.social_timer = self.root.after(400, self.tick_unlimited_social)

    def run(self, callback):
        try:
            callback()
        except (OSError, ValueError) as error:
            self.status.set(str(error))
            messagebox.showerror("操作未完成", str(error), parent=self.root)

    def close(self):
        try:
            self.finish_domestic_before_disconnect()
            if self.inventory:
                self.inventory.finish_pending()
            self.protagonist.finish_pending()
            if self.game and self.game.is_running():
                self.vitals.remote.finish_pending()
                self.social_rules.remote.finish_pending()
                if self.guaranteed_confession.get():
                    self.social_rules.set_enabled(False)
            self.forge.disconnect()
        except (OSError, ValueError) as error:
            self.status.set(str(error))
            return
        self.stop_unlimited_social()
        self.stop_vitals()
        if self.game:
            self.game.close()
        self.root.destroy()

    def attach(self):
        self.finish_domestic_before_disconnect()
        if self.inventory:
            self.inventory.finish_pending()
        self.protagonist.finish_pending()
        if self.social_rules:
            self.social_rules.remote.finish_pending()
            self.vitals.remote.finish_pending()
        game = GameMemory(writable=True)
        social_rules = SocialRules(game)
        try:
            rows = game.roster(self.all_officers.get())
            social_rules.set_enabled(self.guaranteed_confession.get())
            self.forge.disconnect()
        except (OSError, ValueError):
            game.close()
            raise
        if self.game:
            self.game.close()
        self.stop_unlimited_social()
        self.stop_vitals()
        self.game = game
        self.social_rules = social_rules
        self.vitals = PlayerVitals(game)
        self.domestic = Domestic(game)
        self.domestic_cities.clear()
        self.domestic_city_box["values"] = ()
        self.domestic_city_box.set("")
        self.show_domestic()
        self.inventory = None
        self.private_troops = {}
        self.troops.delete(*self.troops.get_children())
        self.cities.clear()
        self.city_table.delete(*self.city_table.get_children())
        self.show_city()
        self.item_counts = {}
        self.item_owner.set("切换到物品页或点击刷新背包")
        self.render_items()
        self.catalogs.clear()
        self.undo_record = None
        self.identifier = None
        self.load_rows(rows)
        if self.unlimited_social.get():
            self.tick_unlimited_social()
        if self.guaranteed_confession.get():
            self.tick_vitals()
        if self.protagonist_page.winfo_ismapped():
            self.protagonist.connect(game)
        if self.forge_page.winfo_ismapped():
            self.refresh_forge()
        if self.city_table.winfo_ismapped():
            self.refresh_cities()
        if self.domestic_table.winfo_ismapped():
            self.refresh_domestic()

    def connected(self, needs_officer=False):
        if not self.game:
            raise ValueError("请先连接游戏。")
        if needs_officer and not self.identifier:
            raise ValueError("请先从左侧选择武将。")

    def refresh(self):
        self.connected()
        self.load_rows(self.game.roster(self.all_officers.get()))

    def load_rows(self, rows):
        self.rows = {row.identifier: row for row in rows}
        genders = ({row.gender for row in self.rows.values()} | {self.officer_gender.get()}) - {"全部"}
        self.officer_gender_box["values"] = ("全部", *sorted(genders))
        selected_statuses = {status for status, value in self.officer_status_flags.items() if value.get()}
        statuses = sorted({row.status for row in self.rows.values()} | selected_statuses)
        if statuses != list(self.officer_status_flags):
            for box in self.officer_status_options.winfo_children():
                box.destroy()
            self.officer_status_flags.clear()
            for status in statuses:
                value = tk.BooleanVar(value=status in selected_statuses)
                self.officer_status_flags[status] = value
                ttk.Checkbutton(self.officer_status_options, text=status, variable=value,
                                command=self.render_officers).pack(side="left", padx=(0, 8))
        if self.identifier not in self.rows:
            self.identifier = None
            self.name.set("从左侧选择武将")
            self.slots["values"] = ()
            self.slot.set("")
            for var, box in self.inputs.values():
                var.set("")
                box.configure(state="disabled")
        self.render_officers()
        if self.identifier:
            self.show_officer()
        self.status.set(f"已连接 · {len(self.rows)} 名武将 · 建议暂停游戏后修改")

    def clear_officer_statuses(self):
        for value in self.officer_status_flags.values():
            value.set(False)
        self.render_officers()

    def sort(self, column):
        previous, reverse = self.order
        self.order = column, not reverse if previous == column else column not in OFFICER_TEXT_COLUMNS
        self.render_officers()

    def render_officers(self, *_):
        selected = self.identifier
        column, reverse = self.order
        query = self.officer_query.get().strip().casefold()
        gender = self.officer_gender.get()
        statuses = {status for status, value in self.officer_status_flags.items() if value.get()}
        matches = [row for row in self.rows.values()
                   if query in f"{row.name} {row.identifier}".casefold()
                   and (gender == "全部" or row.gender == gender)
                   and (not statuses or row.status in statuses)]
        text_field = OFFICER_TEXT_COLUMNS.get(column)
        key = (lambda row: getattr(row, text_field)) if text_field else (lambda row: row.values.get(column, -1))
        self.officers.delete(*self.officers.get_children())
        for field in COLUMNS:
            arrow = (" ▼" if reverse else " ▲") if field == column else ""
            self.officers.heading(field, text=field + arrow)
        for row in sorted(matches, key=key, reverse=reverse):
            cells = (*(getattr(row, field) or "—" for field in OFFICER_TEXT_COLUMNS.values()),
                     *(row.values.get(field, "—") for field in COLUMNS[len(OFFICER_TEXT_COLUMNS):]))
            self.officers.insert("", "end", iid=row.identifier, values=cells)
        if selected and self.officers.exists(selected):
            self.officers.selection_set(selected)

    def select_officer(self):
        matches = self.officers.selection()
        if matches and matches[0] != self.identifier:
            self.identifier = matches[0]
            self.show_officer()

    def show_officer(self):
        row = self.rows[self.identifier]
        self.original = self.game.snapshot(self.identifier)
        self.name.set(f"{row.name} · {row.identifier}")
        for field, (value, box) in self.inputs.items():
            value.set(str(self.original.get(field, "")))
            box.configure(state="normal" if field in self.original else "disabled")
        self.show_gear()

    def write_values(self):
        self.connected(True)
        numbers = {}
        for field, (value, _) in self.inputs.items():
            if field in self.original:
                try:
                    numbers[field] = int(value.get())
                except ValueError:
                    raise ValueError(f"{field}请输入整数。") from None
        record = self.game.set_values(self.identifier, self.original, numbers)
        if not record[1]:
            self.status.set("数值没有变化。")
            return
        self.undo_record = record
        row = self.rows[self.identifier]
        self.show_officer()
        self.rows[self.identifier] = replace(row, values=self.original)
        self.render_officers()
        self.status.set(f"已写入 {row.name}的 {len(record[1])} 项数值。")

    def show_gear(self):
        kind = self.kind.get()
        if kind == "武斗技":
            self.weapon_filter.pack(fill="x", pady=(0, 6), before=self.ability_container)
            self.abilities.configure(displaycolumns=(*ABILITY_COLUMNS, "武器要求"))
        else:
            self.weapon_filter.pack_forget()
            self.abilities.configure(displaycolumns=ABILITY_COLUMNS)
        if not self.identifier:
            return
        if kind not in self.catalogs:
            self.catalogs[kind] = {ability.identifier: ability for ability in self.game.catalog(kind)}
        catalog = self.catalogs[kind]
        self.equipment = self.game.equipped(self.identifier, kind)
        labels = [f"{ELEMENTS[index] if index < 5 else index + 1} · {catalog[key].name if key in catalog else key or '空'}"
                  for index, key in enumerate(self.equipment)]
        self.slots["values"] = labels
        if labels:
            self.slots.current(next((i for i, key in enumerate(self.equipment) if not key), 0))
        else:
            self.slot.set("")
        self.render_abilities()

    def render_abilities(self, *_):
        kind = self.kind.get()
        catalog = self.catalogs.get(kind, {})
        weapon_filter = self.ability_weapon.get() if kind == "武斗技" else "全部"
        query = self.ability_query.get().strip().casefold()
        self.abilities.delete(*self.abilities.get_children())
        self.ability = None
        self.description.set("")
        for ability in catalog.values():
            if query not in f"{ability.name} {ability.identifier}".casefold():
                continue
            if weapon_filter == "不限武器" and ability.weapon_requirements:
                continue
            if weapon_filter not in ("全部", "不限武器") and not any(
                weapon == weapon_filter for weapon, _ in ability.weapon_requirements
            ):
                continue
            element = ELEMENTS[ability.element] if 0 <= ability.element < len(ELEMENTS) else "—"
            self.abilities.insert("", "end", iid=ability.identifier,
                                  values=(f"[{element}] {ability.name}", ability.rank, ability.cost,
                                          ability.weapon_requirement_text if kind == "武斗技" else ""))

    def select_ability(self, _):
        selection = self.abilities.selection()
        if selection:
            self.ability = self.catalogs[self.kind.get()][selection[0]]
            if 0 <= self.ability.element < min(5, len(self.equipment)):
                self.slots.current(self.ability.element)
            desc = self.ability.description.replace("\r", " ").replace("\n", " ").strip()
            desc = desc[:145] + ("…" if len(desc) > 145 else "")
            if self.kind.get() == "武斗技":
                desc = f"武器要求　{self.ability.weapon_requirement_text}\n{desc}".rstrip()
            self.description.set(desc)

    def equip(self):
        self.connected(True)
        slot = self.slots.current()
        if self.ability is None or slot < 0:
            raise ValueError("请选择一个装备槽和魂技。")
        ability = self.ability
        self.undo_record = self.game.equip(self.identifier, self.kind.get(), slot,
                                           ability, self.equipment[slot])
        self.show_gear()
        self.status.set(f"已替换第 {slot + 1} 槽为「{ability.name}」。在游戏中重开三魂界面查看。")

    def undo(self):
        self.connected()
        if not self.undo_record:
            self.status.set("当前没有可撤销的修改。")
            return
        self.game.commit(*self.undo_record)
        self.undo_record = None
        self.refresh()
        self.status.set("已恢复上次修改前的数值或装备。")


if __name__ == "__main__":
    app = tk.Tk()
    LiveTrainer(app)
    app.mainloop()
