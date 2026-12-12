"""Live city management for Heroes Vow 1.1.1. Preview is strictly read-only."""

from dataclasses import dataclass
import struct
from time import monotonic

from county import County, FOCUS, counties_for
from domestic_strategy import allocate, classify, family_links
from domestic_plan import Build, District, Post, Worker, JOBS, aptitude, construction, dispatch, needs, posts_for
from live import (CITY_MANAGER, CITY_PROFILE, EMPTY_GAME_STRING, GARRISONED_PRIVATE_TROOPS, OFFICER_MANAGER,
                  PLAYER_STATE, PROFILE, LiveCity, LiveTroop)
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine


SET_OFFICER_JOB = 0x323B610
SET_OFFICER_TASK = 0x32B3BA0
MANAGED_REFERENCE_BARRIER = 0x2A2120
PRIVATE_ARMY_TASK = 114
CHANGE_CITY = 0x327E1C0
APPOINT_CHIEF = 0x3770D90
EXPAND_COUNTY = 0x37662A0
FORTIFY_COUNTY = 0x376C1C0
PLACE_BUILDING = 0x2E780C0
TASKS = {101: "外交", 102: "外交", 103: "外交", 104: "调动途中", 105: "出征", 106: "同行",
         107: "科技研发", 108: "招募", 109: "招募", 110: "招募", 111: "计谋", 112: "计谋",
         113: "计谋", 114: "私军", 115: "经商"}


def city_routine(action):
    """One city operation after rechecking player, ownership and the specific record."""
    blocks = (
        ("enter", "53 56 48 83 EC 38 48 89 CB FF 13 48 85 C0", "84", "failed"),
        ("attach", "48 89 C1 FF 53 08 48 89 C6 48 85 C0", "84", "failed"),
        # Check the main character and faction again inside the game process.
        ("player", "48 8B 43 30 48 8B 53 38 48 39 50 28", "85", "changed"),
        ("active_officer", "48 8B 50 30 48 3B 53 48", "85", "changed"),
        ("player_profile", "48 8B 82 20 01 00 00 48 3B 43 50", "85", "changed"),
        ("player_faction", "48 8B 53 58 48 39 50 18", "85", "changed"),
        ("city", "48 8B 4B 20 48 8B 43 28 48 39 81 D8 00 00 00", "85", "changed"),
        ("owner", "48 8B 53 40 48 39 50 10", "85", "changed"),
    )
    if action in (SET_OFFICER_JOB, SET_OFFICER_TASK, CHANGE_CITY):
        # Officer, task, work, original job/active, new job. Skip the game's
        # city-wide rematch: only the specific approved teams are linked below.
        blocks += (
            ("task", "48 8B 4B 60 48 8B 43 68 48 39 81 90 02 00 00", "85", "changed"),
            ("idle", "83 78 10 64", "85", "changed"),
            ("work", "48 8B 43 70 48 39 81 88 02 00 00", "85", "changed"),
            ("prev", "48 8B 53 78 48 39 50 10", "85", "changed"),
        )
        if action == SET_OFFICER_JOB:
            blocks += (("job", "8B 93 80 00 00 00 41 B8 01 00 00 00 45 31 C9 FF 53 18", "", ""),)
        elif action == SET_OFFICER_TASK:
            # Same task arguments as the private-army UI. Link exactly the
            # vacant unit rather than rematching every enlisted officer.
            blocks += (
                ("who", "48 8B 81 20 01 00 00 48 3B 83 80 00 00 00", "85", "changed"),
                ("origin", "48 8B 50 40 48 3B 93 88 00 00 00", "85", "changed"),
                ("allegiance", "48 8B 50 18 48 3B 93 90 00 00 00", "85", "changed"),
                ("eligible", "83 78 30 02", "85", "changed"),
                ("free", "80 B9 F8 01 00 00 00", "85", "changed"),
                ("key", "48 8B 51 30 48 3B 93 C8 00 00 00", "85", "changed"),
                ("roster", "48 8B 43 20 48 8B 80 08 01 00 00 48 3B 83 A0 00 00 00", "85", "changed"),
                ("version", "48 8B 50 18 48 3B 93 A8 00 00 00", "85", "changed"),
                ("troop", "4C 8B 83 98 00 00 00 41 80 78 10 01", "85", "changed"),
                ("identity", "8B 93 D8 00 00 00 41 39 50 28", "85", "changed"),
                ("troop_owner", "48 8B 93 B0 00 00 00 49 39 50 18", "85", "changed"),
                ("garrison", "48 8B 93 B8 00 00 00 49 39 50 20", "85", "changed"),
                ("vacancy", "48 8B 93 C0 00 00 00 49 39 50 40", "85", "changed"),
                ("flags", "66 8B 93 E0 00 00 00 66 41 39 50 48", "85", "changed"),
                ("current_mode", "8B 93 E4 00 00 00 41 39 50 4C", "85", "changed"),
                ("enlist", "48 C7 44 24 20 00 00 00 00 48 C7 44 24 28 00 00 00 00 "
                 "BA 72 00 00 00 41 B8 01 00 00 00 45 89 C1 FF 53 18", "", ""),
                ("enlisted", "48 8B 43 68 83 78 10 72", "85", "changed"),
                ("link_unit", "48 8B 8B 98 00 00 00 48 8B 93 C8 00 00 00 48 89 51 40 "
                 "8B 83 DC 00 00 00 89 41 4C 48 83 C1 40 FF 93 D0 00 00 00", "", ""),
            )
        else:
            # The game's direct reassignment mode, with no governor appointment.
            # Keep the officer in the original city if either profile changed.
            blocks += (
                ("who", "48 8B 81 20 01 00 00 48 3B 83 80 00 00 00", "85", "changed"),
                ("origin", "48 8B 50 40 48 3B 93 88 00 00 00", "85", "changed"),
                ("allegiance", "48 8B 50 18 48 3B 93 90 00 00 00", "85", "changed"),
                ("eligible", "83 78 30 02", "85", "changed"),
                ("free", "80 B9 F8 01 00 00 00", "85", "changed"),
                ("dest", "48 8B 83 98 00 00 00 48 8B 90 D8 00 00 00 48 3B 93 A0 00 00 00", "85", "changed"),
                ("lord", "48 8B 52 10 48 3B 93 A8 00 00 00", "85", "changed"),
                ("target", "48 8B 50 28 48 3B 93 B0 00 00 00", "85", "changed"),
                ("move", "48 C7 44 24 20 00 00 00 00 45 31 C0 41 B9 01 00 00 00 FF 53 18", "", ""),
            )
    elif action in (APPOINT_CHIEF, EXPAND_COUNTY, FORTIFY_COUNTY):
        blocks += (
            ("county", "48 8B 4B 60 48 8B 43 68 48 39 81 90 00 00 00", "85", "changed"),
            ("chief", "48 8B 43 70 48 39 81 A0 00 00 00", "85", "changed"),
        )
        if action == APPOINT_CHIEF:
            blocks += (("appoint", "48 8B 53 78 41 B8 01 00 00 00 45 31 C9 FF 53 18", "", ""),)
        else:
            # Check the same eligibility predicate used by the two county buttons.
            blocks += (
                ("size", "8B 83 88 00 00 00 39 81 88 00 00 00", "85", "changed"),
                ("fort", "8B 83 8C 00 00 00 39 81 B0 00 00 00", "85", "changed"),
                ("queue", "48 83 B9 B4 00 00 00 00", "85", "changed"),
                ("allowed", "31 D2 FF 93 90 00 00 00 84 C0", "84", "changed"),
                ("funds", "48 8B 43 28 8B 93 84 00 00 00 39 50 28", "8C", "changed"),
                ("start", "48 8B 4B 60 31 D2 FF 53 18 48 8B 4B 60 48 83 B9 B4 00 00 00 00", "84", "changed"),
                ("pay", "48 8B 43 28 8B 93 80 00 00 00 29 50 28", "", ""),
            )
    elif action == PLACE_BUILDING:
        # Same call and charge as the city AI. Don't invoke scene creation on
        # this thread. Check both city views and both list versions before use.
        blocks += (
            ("scene", "48 8B 53 30 80 BA B8 01 00 00 00", "85", "budget"),
            ("current", "48 39 8A 98 01 00 00", "84", "changed"),
            ("visiting", "48 39 8A A0 01 00 00", "84", "changed"),
            ("budget", "8B 53 7C 39 50 28", "8C", "changed"),
            ("district", "4C 8B 43 60 49 39 48 20", "85", "changed"),
            ("public", "41 83 78 34 01", "85", "changed"),
            ("plots", "49 8B 80 90 00 00 00 48 3B 83 80 00 00 00", "85", "changed"),
            ("plots_version", "8B 50 1C 3B 93 88 00 00 00", "85", "changed"),
            ("buildings", "49 8B 40 78 48 3B 83 90 00 00 00", "85", "changed"),
            ("build_version", "48 8B 50 18 48 3B 93 98 00 00 00", "85", "changed"),
            ("place", "48 8B 4B 60 48 8B 53 68 4C 8B 43 70 45 31 C9 FF 53 18", "", ""),
            ("added", "48 8B 83 90 00 00 00 8B 93 98 00 00 00 FF C2 39 50 18", "85", "changed"),
            ("charge", "48 8B 43 28 8B 53 78 29 50 28", "", ""),
        )
    else:
        raise ValueError("未知内政操作。")
    blocks += (
        ("done", "48 89 F1 FF 53 10 31 C0 48 83 C4 38 5E 5B C3", "", ""),
        ("changed", "48 89 F1 FF 53 10 B8 02 00 00 00 48 83 C4 38 5E 5B C3", "", ""),
        ("failed", "B8 01 00 00 00 48 83 C4 38 5E 5B C3", "", ""),
    )
    routine = bytearray()
    labels = {}
    branches = []
    for label, code, branch, destination in blocks:
        labels[label] = len(routine)
        routine.extend(bytes.fromhex(code))
        if branch:
            routine.extend(bytes.fromhex(f"0F {branch}"))
            branches.append((len(routine), destination))
            routine.extend(bytes(4))
    for address, label in branches:
        struct.pack_into("<i", routine, address, labels[label] - address - 4)
    return bytes(routine)


@dataclass
class Review:
    city: LiveCity
    workers: list[Worker]
    troops: list[LiveTroop]
    districts: list[District]
    build: Build | None
    posts: list[Post]
    plan: dict[str, Post]
    modes: dict[int, int]


@dataclass(frozen=True)
class PrivateAssignment:
    troop: LiveTroop
    mode: int
    officer: Worker | None
    reason: str


def private_work(troop):
    if troop.recruiting and troop.strength < troop.capacity:
        return 1
    if troop.training and (troop.experience < troop.experience_limit or troop.morale < troop.morale_limit):
        return 2
    return 0


class Domestic:
    def __init__(self, game):
        self.game = game
        self.remote = RemoteRoutine(game)
        self.cooldown = {}
        self.catalog = {r["id"]: r for r in game._installed_rows("Ci_Building")}
        self.tech = {r["id"]: r["name"] for r in game._installed_rows("Technology")}

    def _owned(self, city):
        if not self.game.owns_city(city):
            raise ValueError("城池归属或剧本已变化，已中止本城操作。")

    def _str(self, field):
        return self.game.string(self.game.pointer(field))

    def _list(self, field):
        return self.game.list(self.game.pointer(field))

    def _busy(self, owner):
        g = self.game
        state = g.static(PLAYER_STATE)
        busy = {g.string(k): "同行" for k in self._list(state + 0x40)}
        busy.update({t.officer_id: "负责私军" for t in g.private_troops() if t.officer_id})
        if self._counties_enabled():
            for county in self._list(g.static(CITY_MANAGER) + 0x118):
                if self._str(county + 0x90) == owner:
                    chief = self._str(county + 0xA0)
                    if chief:
                        busy[chief] = self._str(county + 0x18) + "县令"
        power = g.dictionary(g.pointer(state + 0x20)).get(owner, (0, 0))[1]
        if not power:
            raise ValueError("未读到主角势力，暂停派工。")
        for label, field in (("势力", power + 0x90), ("家族", state + 0x88)):
            projects = g.dictionary(g.pointer(field))
            if not projects:
                raise ValueError(f"{label}科技名单未就绪，暂停派工。")
            for key, (_, project) in projects.items():
                for officer in self._list(project + 0x28):
                    if not officer or g.pointer(officer) != g.officer_class:
                        raise ValueError("研发人员名单变化，暂停派工。")
                    busy[self._str(officer + 0x30)] = label + "研发 · " + self.tech.get(key, key)
        busy[owner] = "主角自行行动"
        return busy

    def _workers(self, city, busy=None):
        g = self.game
        if busy is None:
            busy = self._busy(city.owner)
        workers = {}
        for o in self._list(city.address + 0x110):
            if not o or g.pointer(o) != g.officer_class:
                continue
            p = g.pointer(o + PROFILE)
            if not p or self._str(p + 0x18) != city.owner or self._str(p + 0x40) != city.identifier:
                continue
            key = self._str(o + 0x30)
            work, task = g.pointer(o + 0x288), g.pointer(o + 0x290)
            job = g.integer(work + 0x10) if work else -1
            action = g.integer(task + 0x10) if task else -1
            reason = busy.get(key, "")
            if not reason:
                if action != 100:
                    reason = TASKS.get(action, f"其他任务 {action}")
                elif g.integer(p + 0x30) != 2 or g.read(o + 0x1F8, 1) != bytes(1):
                    reason = "身份或状态不允许"
                elif job not in JOBS or (job and g.integer(work + 0x14) != 1):
                    reason = "岗位暂停或未知"
            attrs = g.array(g.pointer(p + 0x48), "i", limit=6)
            skills = g.array(g.pointer(p + 0x70), "i", limit=64)
            if len(attrs) != 6 or len(skills) < 16:
                reason = reason or "能力资料不全"
            if key:
                workers[key] = Worker(key, self._str(o + 0x38), o, job, attrs, skills, reason)
        return sorted(workers.values(), key=lambda w: (bool(w.blocked), w.name))

    def _sites(self, s):
        g = self.game
        for t in self._list(s + 0x90):
            if not t or g.pointer(t + 0x10) != s:
                continue
            w, h = struct.unpack("<ii", g.read(t + 0x18, 8))
            if w not in (1, 2) or h not in (1, 2):
                continue
            points = g.array(g.pointer(t + 0x28), "Q")[:w*h]
            if len(set(points)) != w*h or any(
                not p or g.pointer(p + 0x20) != s or g.integer(p + 0x28) != 0
                or g.integer(p + 0x38) != -9999 for p in points
            ):
                continue
            coords = {struct.unpack("<ii", g.read(p + 0x30, 8)) for p in points}
            if len(coords) != w*h:
                continue
            xs, ys = zip(*coords)
            if max(xs)-min(xs)+1 == w and max(ys)-min(ys)+1 == h:
                yield t, w*h, g.read(t + 0x20, 1) == bytes([1])

    def _districts(self, city):
        g = self.game
        for s in self._list(city.address + 0x120):
            if (not s or g.pointer(s + 0x20) != city.address or g.read(s + 0x30, 1) != bytes(1)
                    or g.integer(s + 0x34) != 1):
                continue
            mode, x, y, _, _, mx, my = struct.unpack("<7i", g.read(s + 0x58, 28))
            if mode not in (0, 1, 2):
                raise ValueError("街区类型未知，暂停本城管理。")
            buildings, projects = [], []
            for b in self._list(s + 0x78):
                key = self._str(g.pointer(b + 0x60) + 0x10)
                buildings.append(key)
                done, total = struct.unpack("<ff", g.read(b + 0x44, 8))
                if done < total and total > 0:
                    projects.append((key, 100*done/total))
            yield District(s, self._str(s + 0x18), self._str(s + 0x38), mode, (x, y),
                           (mx, my), tuple(buildings), tuple(projects), tuple(self._sites(s)))

    def review(self, city, busy=None):
        g = self.game
        troops = g.city_troops(city)
        workers = self._workers(city, busy)
        districts = list(self._districts(city))
        state = g.static(PLAYER_STATE)
        viewing = (city.address in (g.pointer(state + 0x198), g.pointer(state + 0x1A0))
                   and g.read(state + 0x1B8, 1) == bytes(1))
        size = g.integer(city.address + 0x78)
        if size not in range(4):
            raise ValueError("未识别城市规模。")
        build = construction(city, troops, districts, self.catalog, size, viewing)
        posts = posts_for(city, workers, troops, districts, build)
        modes = {t.address: g.integer(t.address + 0x4C) for t in troops}
        return Review(city, workers, troops, districts, build, posts, dispatch(workers, posts), modes)

    def private_assignments(self, review, reserved=()):
        g, city = self.game, review.city
        family = {g.string(k) for k in self._list(g.static(PLAYER_STATE) + 0x38)}
        troops = [t for t in g.private_troops() if t.city_id == city.identifier
                  and self._str(t.address + 0x18) == city.owner]
        protected = set(review.plan) | set(reserved)
        protected.update(t.officer_id for t in review.troops)
        protected.update(d.manager for d in review.districts)
        protected.update(self._str(city.profile + field) for field in (0x18, 0x20))
        available = []
        for w in review.workers:
            if w.blocked or w.job or w.key not in family or w.key in protected:
                continue
            position = g.pointer(w.address + 0x200)
            if position and g.integer(position + 0x10) <= 1 and self._str(position + 0x18) == city.identifier:
                available.append(w)
        troops.sort(key=lambda t: (private_work(t) != 1, -(t.capacity-t.strength), t.identifier))
        assignments = []
        for troop in troops:
            mode, officer = private_work(troop), None
            if troop.officer_id:
                reason = "保留当前负责人"
            elif not mode:
                reason = "已满编满训" if not troop.needs_training else "需要的征兵或训练开关已关闭"
            elif not available:
                reason = "暂无本城空闲家将，保留其他岗位"
            else:
                skill = "征兵" if mode == 1 else "训练"
                officer = max(available, key=lambda w: (aptitude(w, skill)[0], aptitude(w, "训练")[0], w.key))
                available.remove(officer)
                _, basis = aptitude(officer, skill)
                reason = f"{officer.name}是本城空闲家将，{basis}"
            assignments.append(PrivateAssignment(troop, mode, officer, reason))
        return assignments

    def manage_private(self, city, enabled):
        if not enabled():
            return []
        g = self.game
        plan = self.private_assignments(self.review(city))
        changed = []
        for assignment in plan:
            if not enabled():
                break
            troop, worker, mode = assignment.troop, assignment.officer, assignment.mode
            switching_to_training = bool(troop.officer_id and mode == 2
                                         and g.integer(troop.address + 0x4C) == 1)
            if not worker and not switching_to_training:
                continue
            current = next((t for t in g.private_troops() if t.address == troop.address
                            and (t.city_id, t.identifier) == (city.identifier, troop.identifier)), None)
            if (not current or current.officer_id != troop.officer_id or private_work(current) != mode
                    or self._str(troop.address + 0x18) != city.owner):
                continue
            if worker:
                if worker not in self._workers(city):
                    continue
                if self._staff_private(city, current, worker, mode, enabled):
                    changed.append(f"{worker.name}负责私军{troop.kind}{'征兵' if mode == 1 else '训练'}")
            elif switching_to_training:
                # Keep the same officer once recruitment has finished.
                officer = next((w for w in self._workers(city, {}) if w.key == current.officer_id), None)
                if (officer and g.integer(g.pointer(officer.address + 0x290) + 0x10) == PRIVATE_ARMY_TASK
                        and enabled()):
                    self._owned(city)
                    if (troop.address in self._list(city.address + GARRISONED_PRIVATE_TROOPS)
                            and self._str(troop.address + 0x40) == officer.key):
                        g._commit_bytes([(troop.address + 0x4C, struct.pack("<i", 1), struct.pack("<i", 2))],
                                        lambda: g.owns_city(city) and self._str(troop.address + 0x40) == officer.key)
                        changed.append(f"私军{troop.kind}转训练")
        return changed

    def _staff_private(self, city, troop, worker, mode, enabled):
        g, o, t = self.game, worker.address, troop.address
        p, task, work, key = (g.pointer(o + offset) for offset in (PROFILE, 0x290, 0x288, 0x30))
        town, faction = (g.pointer(p + offset) for offset in (0x40, 0x18))
        owner, garrison, previous = (g.pointer(t + offset) for offset in (0x18, 0x20, 0x40))
        listing = g.pointer(city.address + GARRISONED_PRIVATE_TROOPS)
        version = g.pointer(listing + 0x18)
        flags, current_mode = struct.unpack("<H2xi", g.read(t + 0x48, 8))
        position = g.pointer(o + 0x200)
        family = {g.string(k) for k in self._list(g.static(PLAYER_STATE) + 0x38)}
        required_flag = 1 if mode == 1 else 0x100
        if (g.string(key) != worker.key or g.string(town) != city.identifier or g.string(faction) != city.owner
                or g.string(owner) != city.owner or g.string(garrison) != city.identifier or g.string(previous)
                or not position or g.integer(position + 0x10) > 1 or self._str(position + 0x18) != city.identifier
                or current_mode != 0 or g.pointer(work + 0x10) != 0
                or worker.key not in family or t not in g.list(listing)
                or g.pointer(listing + 0x18) != version or not flags & required_flag):
            raise ValueError(f"{worker.name}或私军{troop.kind}状态变化，暂停派工。")
        args = struct.pack("<15Q4I", o, task, work, 0, p, town, faction, t, listing, version, owner, garrison,
                           previous, key, g.base + MANAGED_REFERENCE_BARRIER, troop.identifier, mode, flags, current_mode)
        if not enabled():
            return False
        self._call(city, SET_OFFICER_TASK, args)
        if (g.integer(task + 0x10) != PRIVATE_ARMY_TASK or self._str(t + 0x40) != worker.key
                or g.integer(t + 0x4C) != mode):
            raise ValueError(f"{worker.name}的私军派工结果未确认。")
        return True

    def _counties(self, cities):
        g = self.game
        by_city = {c.address: c.identifier for c in cities}
        result = {c.identifier: [] for c in cities}
        chiefs = set()
        if not cities or not self._counties_enabled():
            return result, chiefs
        caps = g.array(g.pointer(g.static(0x6012A30) + 0x38), "i")
        if len(caps) < 2:
            raise ValueError("未识别县城扩建条件。")
        for v in self._list(g.static(CITY_MANAGER) + 0x118):
            chief = self._str(v + 0xA0)
            if chief:
                chiefs.add(chief)
            if self._str(v + 0x90) != cities[0].owner:
                continue
            # Same first matching lord as the village's host-city lookup.
            host = next((by_city[a] for a in self._list(v + 0x38) if a in by_city), None)
            if not host:
                continue
            size = g.integer(v + 0x88)
            monthly, focus, fort, expand, upgrade = struct.unpack("<5i", g.read(v + 0xA8, 20))
            if (size not in range(3) or fort not in range(3) or focus not in range(3)
                    or not 0 <= monthly <= 500 or min(expand, upgrade) < 0):
                raise ValueError("县城管理数据结构已变化。")
            result[host].append(County(
                v, self._str(v + 0x18), chief, g.integer(v + 0x98), size,
                struct.unpack("<f", g.read(v + 0x84, 4))[0], fort, monthly, focus, expand, upgrade,
                caps[size] - (7000 if size == 0 else 10000) if size < 2 else 0))
        return result, chiefs

    def _counties_enabled(self):
        return self.game.read(self.game.static(0x5FBC810) + 0x39, 1) == bytes([1])

    def _borders(self, cities):
        g = self.game
        directory = {v: k for k, (_, v) in g._city_directory().items()}
        owners, names, roads = {}, {}, {}
        for address, key in directory.items():
            owners[key] = self._str(g.pointer(address + CITY_PROFILE) + 0x10)
            names[key] = self._str(g.pointer(address + 0x10) + 0x10)
            edges = self._list(address + 0x148)
            if not edges or any(n not in directory for n in edges):
                raise ValueError("道路信息不完整，暂缓跨城调任。")
            roads[key] = {directory[n] for n in edges}
        result = classify(roads, owners, names, cities[0].owner)
        if result.keys() != {c.identifier for c in cities}:
            raise ValueError("城池归属有变化，暂缓调任。")
        return result

    def _relations(self, reviews):
        g = self.game
        records = {}

        def values(field):
            return {k: struct.unpack("<i", struct.pack("<I", raw & 0xffffffff))[0]
                    for k, (_, raw) in g.dictionary(g.pointer(field)).items()}

        for r in reviews.values():
            for w in r.workers:
                o = w.address
                p = g.pointer(o + PROFILE)
                records[w.key] = (
                    (self._str(o + 0xF0), self._str(o + 0x100)),
                    values(o + 0x110), values(o + 0x118), values(p + 0x110),
                    values(p + 0x118), [g.string(k) for k in self._list(p + 0x120)], values(p + 0x128))
        return family_links(records)

    def strategy(self, cities):
        borders = self._borders(cities)
        counties, chiefs = self._counties(cities)
        busy = self._busy(cities[0].owner)
        reviews = {c.identifier: self.review(c, busy) for c in cities}
        protected = chiefs | {self._str(c.profile + offset) for c in cities for offset in (0x18, 0x20)}
        decisions = {k: counties_for(r, counties[k], borders[k], protected) for k, r in reviews.items()}
        protected.update(p.officer.key for plans in decisions.values() for p in plans if p.officer)
        result = allocate(reviews, borders, self._relations(reviews), protected, self.cooldown)
        return reviews, result, decisions

    def transfer(self, move, cities, floor, enabled):
        g, w = self.game, move.worker
        src, dest = cities[move.source], cities[move.dest]
        if src.owner != dest.owner or src.address == dest.address or w.key == src.owner:
            raise ValueError("调任城市或武将身份异常。")
        self._owned(dest)
        self._owned(src)
        r = self.review(src)
        o = w.address
        p, task, work = (g.pointer(o + offset) for offset in (PROFILE, 0x290, 0x288))
        target = g.pointer(dest.address + 0x28)
        if (w.blocked or w not in r.workers or sum(not a.blocked for a in r.workers) <= floor
                or any(w.key == self._str(src.profile + off) for off in (0x18, 0x20))
                or any(t.officer_id == w.key and t.needs_training for t in r.troops)
                or any(d.manager == w.key and d.projects for d in r.districts)
                or self._str(o + 0x30) != w.key or g.string(target) != dest.identifier
                or self._str(p + 0x40) != src.identifier or self._str(p + 0x18) != src.owner
                or self._str(dest.profile + 0x10) != src.owner):
            raise ValueError(f"{w.name} 的任务或驻地变化，暂停调任。")
        args = struct.pack("<11Q", o, task, work, g.pointer(work + 0x10), p, g.pointer(p + 0x40),
                           g.pointer(p + 0x18), dest.address, dest.profile, g.pointer(dest.profile + 0x10), target)
        if not enabled():
            return
        self._call(src, CHANGE_CITY, args)
        if (self._str(p + 0x40) != dest.identifier or o not in self._list(dest.address + 0x110)
                or o in self._list(src.address + 0x110)):
            raise ValueError(f"{w.name} 调任结果未确认，暂缓后续调任。")
        self.cooldown[w.key] = monotonic() + 600

    def govern_counties(self, city, cities, plans, enabled):
        g = self.game
        changes = []
        for plan in plans:
            v = plan.county
            if not enabled():
                break
            self._owned(city)
            actual, chiefs = self._counties(cities)
            if v not in actual[city.identifier]:
                raise ValueError(f"{v.name}县的归属或工程已变化。")
            if plan.officer:
                w = plan.officer
                if w.key in chiefs or w not in self._workers(city) or w.blocked or w.job not in (0, 4, 5) or v.chief:
                    raise ValueError(f"{w.name} 当前不能担任县令。")
                if not enabled():
                    break
                if w.job:
                    self._job(city, w, 0)
                if self._str(v.address + 0xA0) or self._str(w.address + 0x30) != w.key:
                    raise ValueError("县令或候选武将已变化。")
                args = self._county_args(city, v, g.pointer(w.address + 0x30), 0)
                self._call(city, APPOINT_CHIEF, args)
                if self._str(v.address + 0xA0) != w.key:
                    raise ValueError(f"{v.name}县任命结果未确认。")
                changes.append(f"{w.name}任{v.name}县令")
            if (v.money, v.focus) != (plan.monthly, plan.focus) and enabled():
                def owned():
                    return (g.owns_city(city) and self._str(v.address + 0x90) == city.owner
                            and city.address in self._list(v.address + 0x38))
                if not owned():
                    raise ValueError("县城已易主。")
                g._commit_bytes([(v.address + 0xA8, struct.pack("<ii", v.money, v.focus),
                                  struct.pack("<ii", plan.monthly, plan.focus))], owned)
                changes.append(f"{v.name}县{FOCUS[plan.focus]} {plan.monthly} 金/月")
            if plan.project and enabled():
                action = EXPAND_COUNTY if plan.project == "规模扩建" else FORTIFY_COUNTY
                guard = needs(city, g.city_troops(city))[0] + sum(p.monthly*3 for p in plans)
                args = self._county_args(city, v, 0, plan.cost, guard)
                gate = 0x3777530 if action == EXPAND_COUNTY else 0x3769B90
                self._call(city, action, args + struct.pack('<Q', g.base + gate))
                if g.integer(v.address + (0xB4 if action == EXPAND_COUNTY else 0xB8)) <= 0:
                    raise ValueError(f"{v.name}县开工结果未确认。")
                changes.append(f"{v.name}县{plan.project}（{plan.cost} 金）")
        return changes

    def _county_args(self, city, v, chief, cost, reserve=0):
        g, a = self.game, v.address
        owner = g.pointer(a + 0x90)
        if (not self._counties_enabled() or g.string(owner) != city.owner
                or city.address not in self._list(a + 0x38)):
            raise ValueError("县城已不属于本城。")
        return struct.pack("<4Q4I", a, owner, g.pointer(a + 0xA0), chief,
                           cost, cost+reserve, v.size, v.fort)

    def _call(self, city, action, args):
        g = self.game
        self._owned(city)
        state = g.static(PLAYER_STATE)
        _, player, profile = g.locate(city.owner)
        keys = (g.pointer(state + 0x28), g.pointer(city.profile + 0x10), g.pointer(profile + 0x18))
        if any(g.string(k) != city.owner for k in keys) or player != g.pointer(state + 0x30):
            raise ValueError("主角或城市归属已变化。")
        context = struct.pack(
            "<12Q", *(g.base + rva for rva in (DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, action)),
            city.address, city.profile, state, keys[0], keys[1], player, profile, keys[2],
        )
        if self.remote.execute(city_routine(action), context + args):
            raise ValueError("游戏状态已变化，停止本城操作，请核对当前分工和工程。")

    def _job(self, city, worker, job):
        g, o = self.game, worker.address
        if worker not in self._workers(city) or worker.blocked:
            raise ValueError(f"{worker.name} 的任务有变化，重新评估前不调动。")
        work, task = g.pointer(o + 0x288), g.pointer(o + 0x290)
        original = g.pointer(work + 0x10)
        if original & 0xFFFFFFFF != worker.job:
            raise ValueError("岗位已变动。")
        self._call(city, SET_OFFICER_JOB, struct.pack("<4QI", o, task, work, original, job))
        if g.integer(work + 0x10) != job or (job and g.integer(work + 0x14) != 1):
            raise ValueError(f"{worker.name} 未能到岗。")

    def _link(self, review, enabled):
        """Only change named managers, work modes and switches. Never write troop stats."""
        g, city, plan = self.game, review.city, review.plan
        workers = {w.key: w for w in self._workers(city) if not w.blocked}
        expected = {w.key: w for w in review.workers if not w.blocked}
        if workers.keys() != expected.keys() or any(
            w.address != expected[k].address or (k in plan and w.job != plan[k].job)
            for k, w in workers.items()
        ):
            raise ValueError("武将名单或任务已变化，暂停关联。")
        targets = {p.address: k for k, p in plan.items() if p.address}
        empty = g.pointer(g.base + EMPTY_GAME_STRING)
        if not empty or g.string(empty):
            raise ValueError("游戏内空岗位尚未就绪。")
        changes = []

        def change(field, value):
            before = g.read(field, len(value))
            if before != value:
                changes.append((field, before, value))

        def link(field, old, address):
            if self._str(field) != old:
                raise ValueError("岗位负责人已变化。")
            new = targets.get(address)
            ptr = g.pointer(workers[new].address + 0x30) if new else empty
            if g.string(ptr) != (new or ""):
                raise ValueError("武将身份已变化。")
            change(field, struct.pack("<Q", ptr))
            return new

        troops = g.city_troops(city)
        if {(t.address, t.identifier) for t in troops} != {(t.address, t.identifier) for t in review.troops}:
            raise ValueError("驻军已变化。")
        old = {t.address: t for t in review.troops}
        for t in troops:
            if t.officer_id and t.officer_id not in workers:
                if t.address in targets:
                    raise ValueError("部队已有其他负责人。")
                continue
            if t.officer_id and old[t.address].officer_id != t.officer_id:
                raise ValueError("军政分工已变化。")
            if t.needs_training:
                change(t.address + 0x48, bytes([1, 1]))
            key = link(t.address + 0x40, t.officer_id, t.address)
            mode = (1 if t.strength < t.capacity else 2) if key else 0
            change(t.address + 0x4C, struct.pack("<i", mode))
        current = {d.address: d for d in self._districts(city)}
        for d in review.districts:
            if d.manager and d.manager not in workers:
                continue
            live = current.get(d.address)
            if not live or live.key != d.key or live.manager not in ("", d.manager):
                raise ValueError("街区分工已变化。")
            link(d.address + 0x38, live.manager, d.address)
        if changes and enabled():
            self._owned(city)
            g._commit_bytes(changes, lambda: g.owns_city(city))
            if any(g.read(field, len(after)) != after for field, _, after in changes):
                raise ValueError("游戏已重新调整分工，下一轮复核。")
        return bool(changes)

    def _build(self, review):
        g, city, choice = self.game, review.city, review.build
        if not choice or choice.delay:
            raise ValueError("本轮建造条件未满足。")
        row = self.catalog[choice.key]
        s = choice.district.address
        buildings, plots = g.pointer(s + 0x78), g.pointer(s + 0x90)
        version, counts = g.integer(plots + 0x1C), g.pointer(buildings + 0x18)
        definition = g.dictionary(g.pointer(g.static(OFFICER_MANAGER) + 0x120)).get(choice.key, (0, 0))[1]
        if (not definition or self._str(definition + 0x10) != choice.key
                or g.integer(definition + 0x88) != choice.price
                or g.integer(definition + 0x90)*g.integer(definition + 0x94) != int(row["width"])*int(row["length"])
                or g.read(definition + 0x80, 1)[0] != int(row["needStreet"])
                or g.array(g.pointer(definition + 0xD0), "i") != tuple(map(int, row["cityLimit"].split("/")))
                or g.read(definition + 0x10C, 8) != bytes(8)):
            raise ValueError("设施价格、规格或限制变化，暂不开工。")
        reserve = needs(city, review.troops)[0]
        if (list(self._districts(city)) != review.districts
                or g.integer(city.profile + 0x28) != city.values["资金"]):
            raise ValueError("地块、队列或预算变化，暂不开工。")
        args = struct.pack("<3QIIQi4xQQ", s, definition, choice.site, choice.price, reserve + choice.price,
                           plots, version, buildings, counts)
        self._call(city, PLACE_BUILDING, args)
        if not any(d.address == s and d.buildings.count(choice.key) > choice.district.buildings.count(choice.key)
                   for d in self._districts(city)):
            raise ValueError("未确认新工程，请核对建筑队列。")

    def manage(self, city, enabled, history):
        review = self.review(city)
        changed = 0
        for w in review.workers:
            if not enabled():
                return ""
            if w.blocked:
                continue
            post = review.plan.get(w.key)
            job = post.job if post else (0 if w.job in (1, 2) else w.job)
            if w.job != job:
                self._job(city, w, job)
                changed += 1
        if not enabled():
            return ""
        linked = self._link(review, enabled)
        note = f"调整 {changed} 人" + ("，已更新具体分工" if linked else "")
        if review.build and not review.build.delay and enabled():
            fresh = next((c for c in self.game.owned_cities() if c.address == city.address and
                          c.profile == city.profile and c.owner == city.owner), None)
            if not fresh:
                raise ValueError("城市归属变化。")
            latest = self.review(fresh)
            choice = latest.build
            if (choice and not choice.delay and choice.key == review.build.key
                    and choice.site == review.build.site and enabled()):
                self._build(latest)
                history[city.address, choice.district.address, choice.key] = choice.reason
                note += f"，{choice.district.label}开工{self.catalog[choice.key]['name']}（{choice.price} 金）"
        return note
