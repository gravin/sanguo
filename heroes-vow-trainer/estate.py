"""Read purchased property and plan private construction."""

from collections import Counter, defaultdict
from dataclasses import dataclass
import struct

from live import PLAYER_STATE
from housing import house_at


ARMY_HOUSE = "JZ40010"
PRIVATE_BUILDINGS = (ARMY_HOUSE, "JZ100123", "JZ10002", "JZ10003", "JZ10001",
                     "JZ20001", "JZ20003", "JZ20009", "JZ20010", "JZ30001")
PROJECT_GOALS = ("均衡", "私军优先", "收益优先", "军粮优先")


@dataclass(frozen=True)
class Property:
    address: int
    key: str
    number: int
    footprint: tuple[int, int]
    street: bool
    occupants: int
    progress: float


@dataclass(frozen=True)
class Estate:
    city: str
    district: str
    size: int
    properties: tuple
    city_buildings: tuple
    whole_district: bool
    private_armies: int
    city_id: str
    city_address: int
    address: int
    sites: tuple


@dataclass(frozen=True)
class Plot:
    address: int
    width: int
    height: int
    x: int
    y: int
    street: bool
    tiles: tuple


@dataclass(frozen=True)
class Addition:
    key: str
    site: Plot
    score: float
    price: int


@dataclass(frozen=True)
class Step:
    building: Property
    action: str
    proposal: str
    reason: str


def purchased_plot(game, district, site):
    if not site or game.pointer(site + 0x10) != district:
        return None
    width, height = struct.unpack("<ii", game.read(site + 0x18, 8))
    if width not in (1, 2) or height not in (1, 2):
        return None
    tiles = game.array(game.pointer(site + 0x28), "Q")[:width*height]
    if len(tiles) != width*height or not all(tiles):
        return None
    coords = set()
    for tile in tiles:
        if game.pointer(tile + 0x20) != district:
            return None
        kind, x, y, building, _, bought = struct.unpack("<i4xiiiiB", game.read(tile + 0x28, 25))
        if kind or building != -9999 or bought != 1:
            return None
        coords.add((x, y))
    if len(coords) != len(tiles):
        return None
    xs, ys = zip(*coords)
    if max(xs)-min(xs)+1 != width or max(ys)-min(ys)+1 != height:
        return None
    return Plot(site, width, height, min(xs), min(ys), game.read(site + 0x20, 1) == b"\x01", tiles)


def read_estates(game, catalog):
    state = game.static(PLAYER_STATE)

    def listing(field):
        return game.list(game.pointer(field))

    def string(field):
        return game.string(game.pointer(field))

    hero = game.pointer(state + 0x30)
    player = string(state + 0x28)
    if not player or not hero or string(hero + 0x30) != player:
        raise ValueError("未读到当前主角。")
    grouped = defaultdict(set)
    for building in listing(state + 0x60):
        district = game.pointer(building + 0x10) if building else 0
        if district and game.integer(district + 0x34) == 2:
            grouped[district].add(building)
    directory = {city: ident for ident, (_, city) in game._city_directory().items()}
    troop_counts = Counter(t.city_id for t in game.private_troops())
    city_cache = {}
    estates = []

    def definition(building):
        model = game.pointer(building + 0x60)
        return string(model + 0x10) if model else ""

    districts = {}
    for city in directory:
        for district in listing(city + 0x120):
            if district and game.integer(district + 0x34) == 2 and game.pointer(district + 0x20) == city:
                sites = tuple(plot for site in listing(district + 0x90)
                              if (plot := purchased_plot(game, district, site)))
                if sites or district in grouped:
                    districts[district] = city, sites
    for district, (city, sites) in districts.items():
        owned = grouped[district]
        standing = set(listing(district + 0x78)) - {0}
        if not owned <= standing:
            raise ValueError("地产清单正在变化，请刷新规划。")
        if city not in city_cache:
            keys = tuple(definition(b) for s in listing(city + 0x120) if s
                         for b in listing(s + 0x78) if b)
            city_cache[city] = (string(game.pointer(city + 0x10) + 0x10), game.integer(city + 0x78), keys)
        city_name, size, city_buildings = city_cache[city]
        quads = defaultdict(list)
        for line in listing(district + 0x88):
            for tile in game.list(line):
                if tile and game.pointer(tile + 0x20) == district and game.integer(tile + 0x28) == 0:
                    x, y, number = struct.unpack("<3i", game.read(tile + 0x30, 12))
                    quads[number].append((x, y, game.read(tile + 0x2C, 1) == b"\x01"))
        properties = []
        for building in owned:
            key = definition(building)
            if key not in catalog:
                continue
            number = game.integer(building + 0x18)
            cells = quads[number]
            size_xy = (0, 0)
            if cells:
                xs, ys, _ = zip(*cells)
                width, height = max(xs)-min(xs)+1, max(ys)-min(ys)+1
                if width*height == len({(x, y) for x, y, _ in cells}) == len(cells):
                    size_xy = width, height
            progress, total = struct.unpack("<ff", game.read(building + 0x44, 8))
            properties.append(Property(building, key, number, size_xy, any(c[2] for c in cells),
                                       len(listing(building + 0x50)), min(100, max(0, progress*100/total))
                                       if total > 0 else 100))
        if 0 <= size < 4:
            estates.append(Estate(city_name, string(district + 0x18), size,
                                  tuple(sorted(properties, key=lambda p: p.number)),
                                  city_buildings, owned == standing, troop_counts[directory[city]],
                                  directory[city], city, district, sites))
    if game.pointer(state + 0x30) != hero or string(state + 0x28) != player:
        raise ValueError("主角已经变化，请刷新规划。")
    return game.integer(hero + 0x308), sorted(estates, key=lambda e: (e.city, e.district))


def building_stock(estate, catalog):
    return Counter(catalog[k]["baseBuilding"] or k for k in estate.city_buildings if k in catalog)


def shape(row):
    return tuple(sorted((int(row["width"]), int(row["length"]))))


def value(row, goal):
    priorities = {"均衡": (120, 1, .06), "私军优先": (260, .7, .04),
                  "收益优先": (0, 1.5, .025), "军粮优先": (0, .5, .2)}
    army, income, grain = priorities[goal]
    return army * int(row["armyCapacity"]) + income * int(row["moneyIncome"]) + grain * int(row["foodIncome"])


def vacant_plan(estate, catalog, money, goal, *, city_capacity=None):
    if not estate.sites or any(b.progress < 100 for b in estate.properties):
        return None
    stock = building_stock(estate, catalog)
    capacity = (sum(int(catalog[b.key]["armyCapacity"]) for b in estate.properties)
                if city_capacity is None else city_capacity)
    target = max(estate.private_armies + 2, 4) if goal in ("均衡", "私军优先") else estate.private_armies
    choices = []
    for key in PRIVATE_BUILDINGS:
        row = catalog.get(key)
        if (not row or row["onlyPublic"] == "1" or row["baseBuilding"] or row["needBuilding"]
                or int(row["armyCapacity"]) and capacity >= target or not 0 < int(row["cost"]) <= money
                or any(int(row[k]) for k in ("costTechPoint", "costStrategyPoint", "costItemNum"))
                or any(map(int, row["materialPrice"].split("/")))):
            continue
        limit = int(row["cityLimit"].split("/")[estate.size])
        if limit >= 0 and stock[key] >= limit:
            continue
        score = value(row, goal)
        if score <= 0:
            continue
        for site in estate.sites:
            if tuple(sorted((site.width, site.height))) == shape(row) and (site.street or row["needStreet"] == "0"):
                choices.append(Addition(key, site, score, int(row["cost"])))
    if not choices:
        return None
    return max(choices, key=lambda p: (p.score, not p.site.street, -p.price, p.key, -p.site.x, -p.site.y))


def rebuild_plan(estate, catalog, money, goal, *, city_capacity=None):
    stock = building_stock(estate, catalog)
    capacity = (sum(int(catalog[b.key]["armyCapacity"]) for b in estate.properties)
                if city_capacity is None else city_capacity)
    target = max(estate.private_armies + 2, 4) if goal in ("均衡", "私军优先") else estate.private_armies
    steps, choices = [], []
    addition = vacant_plan(estate, catalog, money, goal, city_capacity=capacity)
    if addition:
        site = addition.site
        row = catalog[addition.key]
        money -= addition.price
        stock[addition.key] += 1
        capacity += int(row["armyCapacity"])
        text = f"已购空地 ({site.x}, {site.y})，预计个人金钱 {addition.price:,}"
        steps.append(Step(Property(0, "", 0, (site.width, site.height), site.street, 0, 100),
                          "自动补建", row["name"], text))
    for b in estate.properties:
        old = catalog[b.key]
        if b.progress < 100:
            steps.append(Step(b, "等待完工", f"{b.progress:.0f}%", "完工后再复核用地和布局。"))
            continue
        if b.occupants or old["removable"] != "1":
            reason = f"有 {b.occupants} 人使用" if b.occupants else "设施不可拆"
            steps.append(Step(b, "保留", "原建筑", reason))
            continue
        options = []
        for key, row in catalog.items():
            upgrade = row["baseBuilding"] == b.key
            if key == b.key or (not upgrade and key not in PRIVATE_BUILDINGS):
                continue
            if row["onlyPublic"] == "1" or row["needBuilding"] or (
                    row["needStreet"] == "1" and not b.street):
                continue
            if not upgrade and (not estate.whole_district or not all(b.footprint)
                                or shape(row) != tuple(sorted(b.footprint))):
                continue
            if not upgrade and (old["availableType"] == "2" or int(old["armyCapacity"]) > 0
                                or b.key == "JZ30001" or int(old["npcCapacity"]) > 0
                                or int(row["armyCapacity"]) and capacity >= target):
                continue
            delta = value(row, goal) - value(old, goal)
            if delta > 0:
                options.append((delta, upgrade, key))
        if options:
            choices.append((max(options)[0], b, options))
        else:
            reason = "保留现有用途"
            if not estate.whole_district:
                reason += "。当前只购入该街区的部分地产"
            if not all(b.footprint):
                reason += "。地块形状待游戏场景确认"
            steps.append(Step(b, "保留", "原建筑", reason))
    for _, b, options in sorted(choices, key=lambda item: (-item[0], item[1].number)):
        old = catalog[b.key]
        for _, upgrade, key in sorted(options, reverse=True):
            row = catalog[key]
            limit = int(row["cityLimit"].split("/")[estate.size])
            count_key = row["baseBuilding"] or key
            price = int(row["cost"])
            if (not upgrade and ((limit >= 0 and stock[count_key] >= limit)
                                 or (int(row["armyCapacity"]) and capacity >= target))) or price > money:
                continue
            name = row["name"]
            gain = int(row["armyCapacity"]) - int(old["armyCapacity"])
            differences = [f"私军队数上限 +{gain}"] if gain else []
            for field, title in (("moneyIncome", "基础月收入"), ("foodIncome", "基础产粮")):
                diff = int(row[field]) - int(old[field])
                if diff:
                    differences.append(f"{title} {diff:+}")
            if not differences:
                continue
            conditions = []
            if int(row["costStrategyPoint"]):
                conditions.append(f"策术点 {row['costStrategyPoint']}")
            if int(row["costTechPoint"]):
                conditions.append(f"科技点 {row['costTechPoint']}")
            if row["costItemID"] and int(row["costItemNum"]):
                item = "改造之书" if row["costItemID"] == "XHP1000109" else row["costItemID"]
                conditions.append(f"{item} × {row['costItemNum']}")
            if any(map(int, row["materialPrice"].split("/"))):
                conditions.append("材料")
            reason = "、".join(differences) + f"。预计个人金钱 {price:,}"
            if conditions:
                reason += "，另需" + "、".join(conditions) + "，在游戏中核对"
            if not upgrade:
                reason += "。只使用原占地，拆除前在游戏确认"
                stock[count_key] += 1
                stock[old["baseBuilding"] or b.key] -= 1
            steps.append(Step(b, "建议升级" if upgrade else "候选重建", name, reason))
            capacity += gain
            money -= price
            break
        else:
            steps.append(Step(b, "保留", "原建筑", "个人预算不足、已到城市建造上限或当前私军容量已够。"))
    return sorted(steps, key=lambda p: ({"等待完工": 0, "自动补建": 1, "建议升级": 2,
                                         "候选重建": 3, "保留": 4}[p.action]))


class EstatePanel:
    def __init__(self, frame, app):
        import tkinter as tk
        from tkinter import ttk

        self.frame, self.app = frame, app
        self.game = None
        self.catalog = {}
        self.estates = {}
        self.houses = {}
        self.resident_names = {}
        self.money = 0
        self.goal = tk.StringVar(value=PROJECT_GOALS[0])
        self.summary = tk.StringVar(value="连接游戏后读取已购买的私人地产。")
        self.progress = tk.StringVar()
        self.detail = tk.StringVar()
        bar = ttk.Frame(frame)
        bar.pack(fill="x", pady=(0, 8))
        ttk.Button(bar, text="刷新地产", command=lambda: app.run(self.refresh)).pack(side="left")
        self.estate = ttk.Combobox(bar, state="readonly", width=25)
        self.estate.pack(side="left", padx=10)
        self.estate.bind("<<ComboboxSelected>>", lambda _: self.render())
        ttk.Label(bar, text="重建目标").pack(side="left")
        goals = ttk.Combobox(bar, textvariable=self.goal, values=PROJECT_GOALS, state="readonly", width=10)
        goals.pack(side="left", padx=6)
        goals.bind("<<ComboboxSelected>>", lambda _: self.render())
        ttk.Label(frame, textvariable=self.summary).pack(anchor="w", pady=(0, 8))
        ttk.Label(frame, textvariable=self.progress).pack(anchor="w")
        content = ttk.Frame(frame)
        content.pack(fill="both", expand=True)
        columns = ("建筑", "原占地", "安排", "建议", "收益与条件")
        self.table = app.scrolling_table(content, columns)
        for key, width in zip(columns, (170, 100, 100, 130, 580)):
            self.table.heading(key, text=key)
            self.table.column(key, width=width, stretch=key == columns[-1], anchor="w")
        self.table.bind("<<TreeviewSelect>>", self.select)
        ttk.Label(frame, textvariable=self.detail, wraplength=1050, justify="left").pack(anchor="w", pady=8)

    def select(self, _):
        selected = self.table.selection()
        self.detail.set(" · ".join(self.table.item(selected[0], "values")) if selected else "")

    def refresh(self):
        self.app.connected()
        game = self.app.game
        if game is not self.game:
            self.catalog = {r["id"]: r for r in game._installed_rows("Ci_Building")}
            self.game = game
        self.money, data = read_estates(game, self.catalog)
        self.houses = {p.address: home for e in data for p in e.properties
                       if (home := house_at(game, self.catalog, p.address, e.city_id))}
        self.resident_names = {}
        for key in {key for home in self.houses.values() for key in home.residents if key}:
            try:
                _, officer, _ = game.locate(key)
                self.resident_names[key] = game.string(game.pointer(officer + 0x38))
            except ValueError:
                self.resident_names[key] = key
        self.estates = {f"{e.city} · 街区 {e.district}": e for e in data}
        self.estate.configure(values=tuple(self.estates))
        if self.estate.get() not in self.estates:
            self.estate.set(next(iter(self.estates), ""))
        self.render()

    def render(self):
        self.table.delete(*self.table.get_children())
        estate = self.estates.get(self.estate.get())
        self.detail.set("自动内政每轮可在已购空地开工一项私产工程。点一行查看费用、用途和升级条件。")
        if not estate:
            self.summary.set("暂无已购入的私人地产。")
            return
        if not estate.properties:
            ownership = "仅有已购空地"
        else:
            ownership = "整个街区建筑已购入" if estate.whole_district else "仅购买了街区部分建筑"
        self.summary.set(f"{ownership} · 已购 {len(estate.properties)} 处 · "
                         f"个人金钱 {self.money:,} · 本城私军 {estate.private_armies} 队")
        capacity = sum(int(self.catalog[p.key]["armyCapacity"]) for e in self.estates.values()
                       if e.city_id == estate.city_id for p in e.properties)
        for step in rebuild_plan(estate, self.catalog, self.money, self.goal.get(), city_capacity=capacity):
            b = step.building
            size = "×".join(map(str, b.footprint)) if all(b.footprint) else "待核对"
            land = f"{size} · 临街" if b.street else size
            name = f"{self.catalog[b.key]['name']} #{b.number}" if b.key else "空地"
            reason = step.reason
            if (home := self.houses.get(b.address)):
                residents = "、".join(self.resident_names.get(key, key) for key in home.residents if key)
                reason = f"安全度 {home.security} · 入住 {len(home.residents) + home.hired}/{home.capacity} · " + reason
                if residents:
                    reason = "住户 " + residents + " · " + reason
            self.table.insert("", "end", values=(name, land, step.action,
                                                  step.proposal, reason))
