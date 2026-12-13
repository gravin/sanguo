"""Pure planning for a single city. No game reads or writes here."""

from collections import Counter
from dataclasses import dataclass, replace

JOBS = {0: "待命", 1: "街区管理", 2: "军政", 3: "治安", 4: "巡访", 5: "探索",
        6: "城防（东）", 7: "城防（南）", 8: "城防（西）", 9: "城防（北）"}
DISTRICTS = ("商业", "农业", "综合")
ATTRS = ("统率", "武力", "智略", "政略", "魅力", "意志")
# Base aptitude before temporary modifiers, equipment and titles.
SKILLS = {"农业": (7, 3, 2), "商业": (8, 3, 2), "征兵": (10, 0, 4),
          "训练": (11, 0, 5), "治安": (12, 1, 5), "巡访": (13, 2, 5),
          "城防": (14, 1, 5), "探索": (15, 2, 3)}


@dataclass(frozen=True)
class Worker:
    key: str
    name: str
    address: int
    job: int
    attrs: tuple
    skills: tuple
    blocked: str = ""


@dataclass(frozen=True)
class District:
    address: int
    key: str
    manager: str
    mode: int
    levels: tuple
    limits: tuple
    buildings: tuple
    projects: tuple
    sites: tuple

    @property
    def label(self):
        return f"{DISTRICTS[self.mode]}区 {self.key}"


@dataclass(frozen=True)
class Post:
    job: int
    address: int
    title: str
    skill: str
    urgency: int
    reason: str
    current: str = ""


@dataclass(frozen=True)
class Build:
    district: District
    site: int
    key: str
    price: int
    reason: str
    delay: str


def aptitude(worker, skill):
    index, a, b = SKILLS[skill]
    x, y = worker.attrs[a], worker.attrs[b]
    level = worker.skills[index]
    base = (4*x + y) // 5
    detail = f"{ATTRS[a]}{x}、{ATTRS[b]}{y}"
    if skill == "探索":
        base = (2*x + 2*y + worker.attrs[5]) // 5
        detail += f"、意志{worker.attrs[5]}"
    return base + 6*level, f"{detail}、{skill}{level}级"


def matching(cost):
    """Minimum-cost assignment, rectangular Hungarian algorithm, rows <= columns."""
    n, m = len(cost), len(cost[0])
    u, v = [0]*(n+1), [0]*(m+1)
    owner, prev = [0]*(m+1), [0]*(m+1)
    for i in range(1, n+1):
        owner[0] = i
        j = 0
        best, seen = [float("inf")]*(m+1), [False]*(m+1)
        while owner[j]:
            seen[j] = True
            r = owner[j]
            step = float("inf")
            for k in range(1, m+1):
                if seen[k]:
                    continue
                loss = cost[r-1][k-1] - u[r] - v[k]
                if loss < best[k]:
                    best[k], prev[k] = loss, j
                if best[k] < step:
                    step, nxt = best[k], k
            for k in range(m+1):
                if seen[k]:
                    u[owner[k]] += step
                    v[k] -= step
                else:
                    best[k] -= step
            j = nxt
        while j:
            owner[j] = owner[prev[j]]
            j = prev[j]
    return [(r-1, j-1) for j, r in enumerate(owner) if j and r]


def needs(city, troops):
    capacity = sum(t.capacity for t in troops)
    missing = sum(max(0, t.capacity-t.strength) for t in troops)
    # Policy targets, not game requirements. Keep funds for recruitment and wages.
    return max(1500, len(troops)*400 + missing//20), max(10000, capacity//2), missing


def formation_budget(troops, capacity, added=1):
    count = len(troops) + added
    missing = sum(max(0, t.capacity - t.strength) for t in troops) + added*capacity
    return max(1500, count*400 + missing//20), max(1, count*capacity//2)


def recruitment_shortages(city, reserve, grain):
    supplies = (("缺钱", "城内资金", "资金", reserve), ("缺粮", "城内军粮", "军粮", grain))
    missing = [(label, caption, city.values[field], target) for label, caption, field, target in supplies
               if city.values[field] < target]
    return (" · ".join(label for label, _, _, _ in missing),
            "，".join(f"{caption} {value:,}，需 {target:,}，差 {target-value:,}"
                     for _, caption, value, target in missing))


def posts_for(city, workers, troops, districts, build=None):
    free = {w.key for w in workers if not w.blocked}
    reserve, grain, _ = needs(city, troops)
    security = city.values["治安"]
    posts = []
    for t in troops:
        if not t.needs_training or (t.officer_id and t.officer_id not in free):
            continue
        gap = t.capacity - t.strength
        if gap > 0:
            skill, level = "征兵", 125 + 25*gap//t.capacity
            why = f"缺 {gap} 人，优先并行征兵，补齐后转训练"
        else:
            skill = "训练"
            level = 60 + int(20*max(1-t.experience/t.experience_limit, 1-t.morale/t.morale_limit))
            why = f"兵已满，经验 {t.experience}/{t.experience_limit}、士气 {t.morale:.0f}/{t.morale_limit}"
        posts.append(Post(2, t.address, f"{t.kind} #{t.identifier} · {skill}", skill, level, why, t.officer_id))
    if security < 1000:
        priority = 160 if security < 500 else 108 if security < 700 else 78 if security < 850 else 45
        posts.append(Post(3, 0, "治安", "治安", priority,
                          f"治安 {security:.0f}/1000，" + ("低于警戒线 500，先稳住城内" if security < 500 else "逐步提高治安")))
    for d in districts:
        if d.manager and d.manager not in free:
            continue
        building = d.projects or (build and not build.delay and build.district == d)
        mode = d.mode
        if mode == 2:
            if not building:
                continue
            mode = int(city.values["军粮"] < grain)
        skill = DISTRICTS[mode]
        actual, limit = d.levels[mode], d.limits[mode]
        if actual >= limit and not building:
            continue
        pressure = city.values["军粮"] < grain if mode else city.values["资金"] < reserve
        level = 50 + 9*max(0, limit-actual)//max(1, limit)
        why = f"{skill} {actual}/{limit}"
        if pressure:
            stock, target = (city.values["军粮"], grain) if mode else (city.values["资金"], reserve)
            level += 42 + 22*(target-stock)//target
            why += "，" + ("军粮低于储备目标" if mode else "资金低于军费预留")
        if building:
            level = max(level, 84)
            why += "，兼顾本区工程"
        posts.append(Post(1, d.address, d.label, skill, level, why, d.manager))
    for job in (4, 5, 6, 7, 8, 9):
        skill = JOBS[job] if job < 6 else "城防"
        why = {4: "巡访民情", 5: "寻找在野人才"}.get(job, "维护本方向城防")
        posts.append(Post(job, 0, JOBS[job], skill, 40 if job < 6 else 35, why))
    # One of each essential economic post before duplicating scarce labour.
    ordered = sorted(posts, key=lambda p: -p.urgency)
    seen = set()
    for i, p in enumerate(ordered):
        if p.job == 1 and p.skill in seen:
            ordered[i] = replace(p, urgency=min(p.urgency, 54))
        seen.add(p.skill)
    return sorted(ordered, key=lambda p: -p.urgency)


def dispatch(workers, posts):
    free = [w for w in workers if not w.blocked]
    if not free or not posts:
        return {}
    # Select urgent posts first. Optimise aptitude across those posts, prefer
    # keeping incumbents when scores tie, including at the cutoff between teams.
    cutoff = posts[min(len(posts), len(free))-1].urgency
    choices = [p for p in posts if p.urgency >= cutoff]

    def cost(p, w):
        score = aptitude(w, p.skill)[0]
        stable = p.current == w.key if p.address else p.job == w.job
        return -(10**10 * (p.urgency > cutoff) + score*p.urgency*1000 + int(stable))

    if len(free) < len(choices):
        pairs = matching([[cost(p, w) for p in choices] for w in free])
        return {free[i].key: choices[j] for i, j in pairs}
    pairs = matching([[cost(p, w) for w in free] for p in choices])
    return {free[j].key: choices[i] for i, j in pairs}


# Base public facilities only. No demolition, private land, upgrades or rare materials.
FACILITIES = {
    "JZ40003": (2, 97), "JZ40004": (2, 74), "JZ30001": (2, 80), "JZ40001": (2, 65),
    "JZ30002": (2, 62), "JZ60001": (2, 60), "JZ60002": (2, 45), "JZ30004": (2, 48),
    "JZ10005": (0, 84), "JZ10001": (0, 55), "JZ10002": (0, 56), "JZ10006": (0, 42),
    "JZ20001": (1, 55), "JZ20009": (1, 41), "JZ20010": (1, 30), "JZ20003": (1, 59),
    "JZ20005": (1, 42), "JZ50015": (1, 51),
}


def construction(city, troops, districts, catalog, size):
    reserve, grain, missing = needs(city, troops)
    money, food, order = (city.values[k] for k in ("资金", "军粮", "治安"))
    stock = Counter(catalog[k]["baseBuilding"] or k for d in districts for k in d.buildings)
    choices = []
    for d in districts:
        if d.projects:
            continue
        local = Counter(catalog[k]["baseBuilding"] or k for k in d.buildings)
        for key, (mode, weight) in FACILITIES.items():
            row = catalog.get(key)
            if not row or any(int(row[k]) for k in ("availableType", "banAI", "costTechPoint",
                                                     "costStrategyPoint", "costItemNum")):
                continue
            if row["needBuilding"] or row["baseBuilding"] or any(map(int, row["materialPrice"].split("/"))):
                continue
            cap = int(row["cityLimit"].split("/")[size])
            if cap >= 0 and stock[key] >= cap:
                continue
            if local[key] and key not in ("JZ10001", "JZ20001", "JZ20009", "JZ20010"):
                continue
            if mode != 2 and d.mode != mode:
                continue
            price = int(row["cost"])
            if price <= 0:
                continue
            area = int(row["length"])*int(row["width"])
            fits = [(street, tile) for tile, cells, street in d.sites if cells == area
                    and (street or row["needStreet"] == "0")]
            if not fits:
                continue
            street, site = min(fits)
            weight += 12 if mode == d.mode else 0
            location = f"{area} 格" + ("临街" if street else "非临街")
            if key in ("JZ40003", "JZ40004"):
                if order >= 850:
                    continue
                weight += 60 if order < 500 else 20 if order < 700 else 0
                if key == "JZ40004":
                    weight -= 8*max(0, stock[key]-1)
                why = f"治安 {order:.0f}/1000"
            elif key == "JZ40001":
                if stock[key] and (missing or not troops or len(troops) < 2*stock[key]+2):
                    continue
                why = "预留扩军名额"
            elif mode == 1:
                weight += 60 if food < grain else 12 if food < 2*grain else 0
                why = f"军粮 {food}，储备目标 {grain}"
                if key in ("JZ20003", "JZ50015"):
                    base = sum(int(catalog[k]["foodIncome"]) for k in d.buildings)
                    if not base and key == "JZ50015":
                        continue
                    weight += min(18, base//1000)
                    why += f"，本区基础产粮 {base}"
                elif local["JZ20003"] or local["JZ50015"]:
                    weight += 5
                    why += "，可利用本区增产设施"
            elif mode == 0:
                weight += 60 if money < reserve*2 else 10 if missing else 0
                why = f"补充{'征兵' if missing else '日常'}开支"
                if local["JZ10002"] and int(row["moneyIncome"]):
                    weight += 5
                    why += "，利用本区客栈增收"
            else:
                why = "本城尚缺该设施" if not stock[key] else "补强本城配套"
            effect = row['description'].split('。')[0]
            if key in ("JZ20001", "JZ20009", "JZ20010"):
                effect = f"基础季产粮 {row['foodIncome']}，受季节影响"
            reason = f"{why}。{effect}。{location}，花费 {price}，预留 {reserve}"
            choices.append((weight, money-price >= reserve, -price, Build(d, site, key, price, reason, "")))
    if not choices:
        return None
    # Do not fill a critical building's last available site with a cheap fallback.
    _, funded, _, choice = max(choices, key=lambda r: r[:3])
    delay = ""
    if not funded:
        delay = f"预留军费后还差 {reserve + choice.price - money} 金"
    elif any(d.projects for d in districts):
        delay = "等本城已有工程完工"
    return replace(choice, delay=delay)
