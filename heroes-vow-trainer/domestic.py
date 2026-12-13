"""Live city management for Heroes Vow 1.1.1. Preview is strictly read-only."""

from dataclasses import dataclass, replace
import json
from pathlib import Path
import struct
from time import monotonic

from county import County, FOCUS, counties_for
from domestic_strategy import (Move, allocate, classify, divided_members, family_links, friendship_links,
                               follow_delay, grouped_officers, unassigned)
from domestic_plan import Build, District, Post, Worker, JOBS, aptitude, construction, dispatch, formation_budget, needs, posts_for
from estate import purchased_plot, read_estates, vacant_plan
from housing import Housing
from live import (ACTIVE_ROSTER, ARMY_CLASS, ARMY_SETTINGS, CITY_MANAGER, CITY_PROFILE, CITY_TROOPS, EMPTY_GAME_STRING,
                  GARRISONED_PRIVATE_TROOPS, OFFICER_MANAGER, PLAYER_STATE, PROFILE, LiveCity, LiveTroop)
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine


SET_OFFICER_JOB = 0x323B610
SET_OFFICER_TASK = 0x32B3BA0
RECRUIT_OFFICER = 0x32B68C0
RECRUIT_CHANCE = 0x3275160
RECRUIT_TASKS = (108, 109, 110)
MANAGED_REFERENCE_BARRIER = 0x2A2120
PRIVATE_ARMY_TASK = 114
CHANGE_CITY = 0x327E1C0
APPOINT_CHIEF = 0x3770D90
EXPAND_COUNTY = 0x37662A0
FORTIFY_COUNTY = 0x376C1C0
PLACE_BUILDING = 0x2E780C0
# Keep construction plans visible while investigating duplicate scene building IDs.
AUTO_CONSTRUCTION = False
REGISTER_ESTATE = 0xAA1180
PERSONAL_FUNDS = 0xA80480
INITIALIZE_FORMATION = 0x1836DF0
ALLOCATE_FORMATION = 0x2A2740
FORMATION_CONSTRUCTOR = 0x1841BE0
RESOLVE_METADATA = 0x2A25F0
ADD_FORMATION_METADATA = 0x6034CC0
ADD_MANAGED_LIST_ITEM = 0x37ECB0
CITY_FORMATION_LIMIT = 0x1CA90B0
CITY_FORMATION_LIST = 0x1C82A90
FACTION_KIND_LIMIT = 0x261BD40
FACTION_KIND_COUNT = 0x2626DE0
MIN_FORMATION_PRICE = 1000
WORLD_ARMIES = 0x600AF90
DEPLOYED_TEAM_CLASS = 0x6003810
TASKS = {101: "外交", 102: "外交", 103: "外交", 104: "调动途中", 105: "出征", 106: "同行",
         107: "科技研发", 108: "招募", 109: "招募", 110: "招募", 111: "计谋", 112: "计谋",
         113: "计谋", 114: "私军", 115: "经商"}


def city_routine(action, *, private=False):
    """One city operation after rechecking player, ownership and the specific record."""
    if action in (PLACE_BUILDING, INITIALIZE_FORMATION):
        # The Unity callback is already on the attached main thread.
        blocks = (("enter", "53 56 48 83 EC 38 48 89 CB", "", ""),)
        detach = ""
    else:
        blocks = (
            ("enter", "53 56 48 83 EC 38 48 89 CB FF 13 48 85 C0", "84", "failed"),
            ("attach", "48 89 C1 FF 53 08 48 89 C6 48 85 C0", "84", "failed"),
        )
        detach = "48 89 F1 FF 53 10 "
    blocks += (
        # Check the main character and faction again inside the game process.
        ("player", "48 8B 43 30 48 8B 53 38 48 39 50 28", "85", "changed"),
        ("active_officer", "48 8B 50 30 48 3B 53 48", "85", "changed"),
        ("player_profile", "48 8B 82 20 01 00 00 48 3B 43 50", "85", "changed"),
        ("player_faction", "48 8B 53 58 48 39 50 18", "85", "changed"),
        ("city", "48 8B 4B 20 48 8B 43 28 48 39 81 D8 00 00 00", "85", "changed"),
        ("owner", "48 8B 53 40 48 39 50 10", "85", "changed"),
    )
    if action in (SET_OFFICER_JOB, SET_OFFICER_TASK, CHANGE_CITY, RECRUIT_OFFICER):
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
        elif action == RECRUIT_OFFICER:
            blocks += (
                ("who", "48 8B 81 20 01 00 00 48 3B 83 80 00 00 00", "85", "changed"),
                ("origin", "48 8B 50 40 48 3B 93 88 00 00 00", "85", "changed"),
                ("allegiance", "48 8B 50 18 48 3B 93 90 00 00 00", "85", "changed"),
                ("eligible", "83 78 30 02", "85", "changed"),
                ("free", "80 B9 F8 01 00 00 00", "85", "changed"),
                ("world", "48 8B 43 30 80 B8 B8 01 00 00 00", "85", "changed"),
                ("target", "48 8B 8B 98 00 00 00 48 8B 83 A0 00 00 00 48 39 81 20 01 00 00",
                 "85", "changed"),
                ("target_status", "83 78 30 02", "85", "changed"),
                ("target_faction", "48 8B 50 18 48 3B 93 A8 00 00 00", "85", "changed"),
                ("target_town", "48 8B 50 40 48 3B 93 B0 00 00 00", "85", "changed"),
                ("target_free", "80 B9 F8 01 00 00 00", "85", "changed"),
                ("target_task", "48 8B 83 B8 00 00 00 48 39 81 90 02 00 00", "85", "changed"),
                ("target_idle", "83 78 10 64", "85", "changed"),
                ("target_key", "48 8B 41 30 48 3B 83 C0 00 00 00", "85", "changed"),
                ("possibility", "48 8B 93 90 00 00 00 48 8B 43 60 4C 8B 40 30 45 31 C9 "
                 "FF 93 C8 00 00 00 83 F8 14", "8C", "done"),
                # RecruitUI confirms through this method with three option flags.
                ("send", "48 8B 4B 60 48 8B 93 C0 00 00 00 45 31 C0 45 31 C9 "
                 "48 C7 44 24 20 00 00 00 00 48 C7 44 24 28 00 00 00 00 FF 53 18", "", ""),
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
    elif action == INITIALIZE_FORMATION:
        blocks += (
            ("world", "48 8B 53 30 80 BA B8 01 00 00 00", "85", "changed"),
            ("garrison", "48 8B 50 40 48 3B 53 60", "85", "changed"),
            ("list_version", "48 8B 52 18 48 3B 53 68", "85", "changed"),
            ("city_key", "48 8B 51 28 48 3B 53 70", "85", "changed"),
            ("budget", "8B 93 C4 00 00 00 39 50 28", "8C", "changed"),
            ("grain", "83 78 2C 00", "8E", "changed"),
            ("recruit_order", "81 78 34 00 00 FA 43", "8C", "changed"),  # 500.0f
            ("kind", "48 8B 53 78 8B 8B C0 00 00 00 39 8A 90 00 00 00", "85", "changed"),
            ("city_limit", "48 8B 4B 20 31 D2 FF 93 D0 00 00 00 89 C6", "", ""),
            ("city_formations", "48 8B 4B 20 BA 01 00 00 00 45 31 C0 FF 93 D8 00 00 00 48 85 C0",
             "84", "changed"),
            ("city_quota", "39 70 18", "8D", "changed"),
            ("kind_limit", "48 8B 8B C8 00 00 00 48 8B 53 78 45 31 C0 FF 93 E0 00 00 00 89 C6",
             "", ""),
            ("kind_count", "48 8B 8B C8 00 00 00 48 8B 53 78 45 31 C0 FF 93 E8 00 00 00 39 F0",
             "8D", "changed"),
            # Use the same managed constructor, initialization and registry as 新建部队.
            ("metadata", "48 8B 8B B0 00 00 00 FF 93 A8 00 00 00", "", ""),
            ("allocate", "48 8B 8B 88 00 00 00 FF 93 90 00 00 00 48 89 C6 48 85 C0", "84", "changed"),
            ("initialize", "48 89 F1 31 D2 FF 93 98 00 00 00 "
             "48 8B 93 80 00 00 00 48 89 56 30 48 8D 4E 30 FF 93 A0 00 00 00 "
             "48 8B 53 70 48 89 56 20 48 8D 4E 20 FF 93 A0 00 00 00 "
             "48 89 F1 31 D2 FF 53 18", "", ""),
            ("register", "48 8B 4B 60 48 89 F2 48 8B 83 B0 00 00 00 4C 8B 00 FF 93 B8 00 00 00", "", ""),
            ("charge", "48 8B 43 28 8B 93 C0 00 00 00 29 50 28", "", ""),
        )
    elif action == PLACE_BUILDING:
        # Run on Unity's main thread so the native call can also create the
        # building's scene object when this city is open.
        if private:
            blocks += (
                ("personal_budget", "48 8B 43 48 8B 53 78 39 90 08 03 00 00", "8C", "changed"),
                ("deeds", "48 8B 43 30 48 8B 40 60 48 3B 83 A8 00 00 00", "85", "changed"),
                ("deed_version", "48 8B 50 18 48 3B 93 B0 00 00 00", "85", "changed"),
                ("tile_list", "48 8B 43 70 48 8B 40 28 48 3B 83 A0 00 00 00", "85", "changed"),
                ("tile_count", "8B 93 C8 00 00 00 48 39 50 18", "82", "changed"),
                ("tile_start", "4C 8B 43 60 45 31 C9", "", ""),
                ("tile", "4E 8B 54 C8 20 4D 85 D2", "84", "changed"),
                ("tile_district", "4D 39 42 20", "85", "changed"),
                ("tile_type", "41 83 7A 28 00", "85", "changed"),
                ("tile_vacant", "41 81 7A 38 F1 D8 FF FF", "85", "changed"),
                ("tile_purchased", "41 80 7A 40 01", "85", "changed"),
                ("next_tile", "41 FF C1 41 39 D1", "82", "tile"),
            )
        else:
            blocks += (("budget", "8B 53 7C 39 50 28", "8C", "changed"),)
        blocks += (
            ("district", "4C 8B 43 60 49 39 48 20", "85", "changed"),
            ("zone", "41 83 78 34 " + ("02" if private else "01"), "85", "changed"),
            ("plots", "49 8B 80 90 00 00 00 48 3B 83 80 00 00 00", "85", "changed"),
            ("plots_version", "8B 50 1C 3B 93 88 00 00 00", "85", "changed"),
            ("buildings", "49 8B 40 78 48 3B 83 90 00 00 00", "85", "changed"),
            ("build_version", "48 8B 50 18 48 3B 93 98 00 00 00", "85", "changed"),
            ("place", "48 8B 4B 60 48 8B 53 68 4C 8B 43 70 45 31 C9 FF 53 18", "", ""),
            ("added", "48 8B 83 90 00 00 00 8B 93 98 00 00 00 FF C2 39 50 18", "85", "changed"),
        )
        if private:
            blocks += (
                ("new_estate", "48 8B 40 10 FF CA 48 8B 4C D0 20 48 85 C9", "84", "changed"),
                ("definition", "48 8B 53 68 48 39 51 60", "85", "changed"),
                ("register", "31 D2 FF 93 B8 00 00 00", "", ""),
                ("deed_added", "48 8B 83 A8 00 00 00 8B 93 B0 00 00 00 FF C2 39 50 18",
                 "85", "changed"),
                ("charge", "8B 4B 78 F7 D9 31 D2 FF 93 C0 00 00 00", "", ""),
            )
        else:
            blocks += (("charge", "48 8B 43 28 8B 53 78 29 50 28", "", ""),)
    else:
        raise ValueError("未知内政操作。")
    blocks += (
        ("done", detach + "31 C0 48 83 C4 38 5E 5B C3", "", ""),
        ("changed", detach + "B8 02 00 00 00 48 83 C4 38 5E 5B C3", "", ""),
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
    awaiting_transfer: set[str]


@dataclass(frozen=True)
class PrivateAssignment:
    troop: LiveTroop
    mode: int
    officer: Worker | None
    reason: str


@dataclass(frozen=True)
class CityAttack:
    leaders: tuple[str, ...]
    soldiers: int
    fighting: bool

    @property
    def description(self):
        names = "、".join(self.leaders) or "敌军"
        return names + (f" · {self.soldiers:,} 敌兵" if self.soldiers else " · 已开战")


@dataclass(frozen=True)
class FormationKind:
    key: int
    address: int
    name: str
    price: int
    special: bool
    mounted: bool
    elite: float


# Read the same city and faction quotas that the native new-formation screen uses.
# Context holds four methods, city, faction, model count, model pointers, and results.
FORMATION_QUOTAS = bytes.fromhex(
    "53 56 57 41 56 48 83 EC 28 48 89 CB 4C 8B 73 30 48 8D 73 38 4A 8D 3C F6 "
    "48 8B 4B 20 31 D2 FF 13 89 07 "
    "48 8B 4B 20 BA 01 00 00 00 45 31 C0 FF 53 08 8B 40 18 89 47 04 48 83 C7 08 "
    "48 8B 4B 28 48 8B 16 45 31 C0 FF 53 10 89 07 "
    "48 8B 4B 28 48 8B 16 45 31 C0 FF 53 18 89 47 04 "
    "48 83 C6 08 48 83 C7 08 49 FF CE 75 D4 "
    "31 C0 48 83 C4 28 41 5E 5F 5E 5B C3"
)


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
        self.construction_remote = RemoteRoutine(game)
        self.cooldown = {}
        self.catalog = {r["id"]: r for r in game._installed_rows("Ci_Building")}
        self.army_kinds = {r["id"]: r for r in game._installed_rows("ArmyKind")}
        self.housing = Housing(game, self.catalog)
        self.tech = {r["id"]: r["name"] for r in game._installed_rows("Technology")}
        self.recruitable = {r["id"] for r in game._installed_rows("Hero") if r["recruit"] == "1"}
        with Path(__file__).with_name("gathering_factions.json").open(encoding="utf-8") as stream:
            groups = json.load(stream)["factions"]
        self.faction_names = {group["leader"]: group["name"] for group in groups}
        self.affiliations = {key: group["leader"] for group in groups for key in group["members"]}
        with Path(__file__).with_name("gathering_relationships.json").open(encoding="utf-8") as stream:
            relations = json.load(stream)
        self.fixed_groups = grouped_officers(relations)

    def _owned(self, city):
        if not self.game.owns_city(city):
            raise ValueError("城池归属或剧本已变化，已中止本城操作。")

    def _str(self, field):
        return self.game.string(self.game.pointer(field))

    def _list(self, field):
        return self.game.list(self.game.pointer(field))

    def _household(self, owner):
        g = self.game
        _, lord, profile = g.locate(owner)
        spouses = {g.string(k) for k in self._list(profile + 0x120) if k}
        if g.read(lord + 0x1F8, 1) != bytes(1):
            return spouses, ""
        position = g.pointer(lord + 0x200)
        current = self._str(position + 0x18) if position and g.integer(position + 0x10) in (0, 1) else ""
        station = self._str(profile + 0x40)
        directory = g._city_directory()
        for city in dict.fromkeys((current, station)):
            address = directory.get(city, (0, 0))[1]
            city_profile = g.pointer(address + CITY_PROFILE) if address else 0
            if city_profile and self._str(city_profile + 0x10) == owner:
                return spouses, city
        return spouses, ""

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
                elif job == 2 and g.integer(work + 0x14) == 0:
                    reason = "军政已暂停"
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

    def review(self, city, busy=None, household=None):
        g = self.game
        troops = g.city_troops(city)
        workers = self._workers(city, busy)
        districts = list(self._districts(city))
        size = g.integer(city.address + 0x78)
        if size not in range(4):
            raise ValueError("未识别城市规模。")
        build = construction(city, troops, districts, self.catalog, size)
        posts = posts_for(city, workers, troops, districts, build)
        modes = {t.address: g.integer(t.address + 0x4C) for t in troops}
        spouses, lord_city = household if household is not None else self._household(city.owner)
        # Don't give a waiting spouse a new assignment between transfer batches.
        waiting = set()
        if lord_city and lord_city != city.identifier:
            occupied = {t.officer_id for t in troops if t.needs_training}
            occupied.update(d.manager for d in districts if d.projects)
            occupied.update(self._str(city.profile + off) for off in (0x18, 0x20))
            waiting = spouses - occupied
        plan = dispatch([w for w in workers if w.key not in waiting], posts)
        return Review(city, workers, troops, districts, build, posts, plan, modes, waiting)

    def private_assignments(self, review, reserved=()):
        g, city = self.game, review.city
        family = {g.string(k) for k in self._list(g.static(PLAYER_STATE) + 0x38)}
        troops = [t for t in g.private_troops() if t.city_id == city.identifier
                  and self._str(t.address + 0x18) == city.owner]
        protected = set(review.plan) | set(reserved) | review.awaiting_transfer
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

    def manage_private(self, city, enabled, reserved=()):
        if not enabled():
            return []
        g = self.game
        plan = self.private_assignments(self.review(city), reserved)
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

    def recruitment(self, review, reserved=()):
        """One local appointment at a time, with spare personnel only."""
        g, city = self.game, review.city
        roster = g.dictionary(g.pointer(g.static(OFFICER_MANAGER) + ACTIVE_ROSTER))
        booked = set()
        for _, officer in roster.values():
            task = g.pointer(officer + 0x290)
            if task and g.integer(task + 0x10) in RECRUIT_TASKS:
                profile = g.pointer(officer + PROFILE)
                if profile and self._str(profile + 0x18) == city.owner:
                    origin = self._str(task + 0x18)
                    if origin == city.identifier:
                        return None, [], "本城已有登庸任务"
                booked.add(self._str(task + 0x28))
        inactive = set(reserved) | set(review.plan) | review.awaiting_transfer
        inactive.update(t.officer_id for t in review.troops)
        inactive.update(d.manager for d in review.districts)
        inactive.update(self._str(city.profile + off) for off in (0x18, 0x20))

        def local(officer):
            pos = g.pointer(officer + 0x200)
            return (pos and g.integer(pos + 0x10) in (0, 1)
                    and self._str(pos + 0x18) == city.identifier)

        staff = [w for w in review.workers if not w.blocked and not w.job
                 and w.key not in inactive and local(w.address)]
        if not staff:
            return None, [], "暂无可离岗的本城空闲武将"
        worker = max(staff, key=lambda w: (w.attrs[4]+w.attrs[2], w.attrs[4], w.key))
        targets = []
        for o in self._list(city.address + 0x110):
            if not o or g.pointer(o) != g.officer_class:
                continue
            p, task = (g.pointer(o + off) for off in (PROFILE, 0x290))
            if (not p or not task or g.integer(p + 0x30) != 2 or self._str(p + 0x18)
                    or self._str(p + 0x40) != city.identifier or g.integer(task + 0x10) != 100
                    or g.read(o + 0x1F8, 1) != b"\x00"):
                continue
            key = self._str(o + 0x30)
            if key not in self.recruitable or key in booked or roster.get(key, (None, None))[1] != o or not local(o):
                continue
            attrs = g.array(g.pointer(p + 0x48), "i", limit=6)
            if len(attrs) == 6:
                score = sum(sorted(attrs[:5], reverse=True)[:3])
                targets.append((score, key, self._str(o + 0x38), o))
        targets.sort(reverse=True)
        return worker, targets, "等候原生登庸判定" if targets else "本城暂无已发现且可登庸的在野武将"

    def manage_recruitment(self, city, enabled, reserved=()):
        g = self.game
        if not enabled() or g.read(g.static(PLAYER_STATE) + 0x1B8, 1) != b"\x00":
            return ""
        worker, targets, _ = self.recruitment(self.review(city), reserved)
        if not worker:
            return ""
        for _, key, name, target in targets:
            if not enabled():
                break
            o = worker.address
            p, task, work = (g.pointer(o + off) for off in (PROFILE, 0x290, 0x288))
            tp, tt, tk = (g.pointer(target + off) for off in (PROFILE, 0x290, 0x30))
            if (not all((p, task, work, tp, tt, tk)) or g.string(tk) != key
                    or g.pointer(work + 0x10) != 0 or worker not in self._workers(city)
                    or self._str(p + 0x40) != city.identifier or self._str(p + 0x18) != city.owner
                    or self._str(tp + 0x18) or self._str(tp + 0x40) != city.identifier):
                raise ValueError("登庸人选或任务已变化，暂停委派。")
            args = struct.pack("<14Q", o, task, work, 0, p, g.pointer(p + 0x40), g.pointer(p + 0x18),
                               target, tp, g.pointer(tp + 0x18), g.pointer(tp + 0x40), tt, tk,
                               g.base + RECRUIT_CHANCE)
            self._call(city, RECRUIT_OFFICER, args)
            task = g.pointer(o + 0x290)
            if g.integer(task + 0x10) in RECRUIT_TASKS and self._str(task + 0x28) == key:
                return f"{worker.name}开始登庸{name}"
            if g.integer(task + 0x10) != 100:
                raise ValueError(f"{worker.name}的登庸任务状态已变化。")
        return ""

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

    def subject_powers(self, ruler):
        """Read the suzerain ID used by the game's faction information panel."""
        state = self.game.static(PLAYER_STATE)
        powers = self.game.dictionary(self.game.pointer(state + 0x20))
        return {key for key, (_, address) in powers.items()
                if key != ruler and address and self._str(address + 0x20) == ruler}

    def _borders(self, cities, attacks=()):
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
        lord = cities[0].owner
        result = classify(roads, owners, names, lord, subjects=self.subject_powers(lord), threatened=attacks)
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
        return family_links(records), friendship_links(records)

    def attacks(self, cities):
        if not cities:
            return {}
        g = self.game
        world = g.static(WORLD_ARMIES)
        army_class = g.pointer(g.base + DEPLOYED_TEAM_CLASS)
        owned = {c.identifier: c for c in cities}
        addresses = {c.address: c.identifier for c in cities}
        targets = {}
        deployed = g.pointer(world + 0x60)
        if deployed:
            entries, count = struct.unpack("<Qi", g.read(deployed + 0x18, 12))
            if not 0 <= count <= (g.pointer(entries + 0x18) if entries else 0) <= 20000:
                raise ValueError("出征部队名单正在变化。")
            records = g.read(entries + 0x20, count * 24) if count else b""
            for _, link, _, team in struct.iter_unpack("<Iii4xQ", records):
                if not team or link < -1 or g.pointer(team) != army_class:
                    continue
                target = self._str(team + 0x108)
                state = g.integer(team + 0xF4)
                if (target not in owned or state not in (1, 4)
                        or self._str(team + 0xE0) == owned[target].owner or g.read(team + 0x110, 1) != b"\x00"):
                    continue
                soldiers = sum(max(0, g.integer(unit + 0x50))
                               for _, batch in g.dictionary(g.pointer(team + 0x168)).values()
                               for unit in g.list(batch) if unit)
                if state == 1 and not soldiers:
                    continue
                roster = self._list(team + 0x160)
                leader = self._str(roster[0] + 0x38) if roster and roster[0] else ""
                old = targets.get(target, CityAttack((), 0, False))
                leaders = (*old.leaders, leader) if leader and leader not in old.leaders else old.leaders
                targets[target] = CityAttack(leaders,
                                             old.soldiers + soldiers, old.fighting or state == 4)
        for war in self._list(world + 0xB8):
            if not war:
                continue
            target = addresses.get(g.pointer(war + 0x30))
            if target:
                old = targets.get(target, CityAttack((), 0, False))
                targets[target] = replace(old, fighting=True)
        return targets

    def evacuation_orders(self, cities, attacks):
        if not attacks:
            return {}
        g = self.game
        cities = {c.identifier: c for c in cities}
        private = g.private_troops()
        orders = {}
        for key, attack in attacks.items():
            city = cities[key]
            troops = g.city_troops(city) + [t for t in private
                                           if t.city_id == key and self._str(t.address + 0x18) == city.owner]
            if any(t.strength > 0 for t in troops):
                continue
            neighbours = set(self._list(city.address + 0x148))
            safe = [c for c in cities.values() if c.identifier not in attacks and c.address in neighbours]
            if attack.fighting or not safe:
                orders[key] = None
            else:
                orders[key] = max(safe, key=lambda c: (sum(t.strength for t in g.city_troops(c)),
                                                       c.values["军粮"], c.identifier))
        return orders

    def evacuate(self, city, dest, enabled):
        g = self.game
        moved, remaining = [], []
        for candidate in self._workers(city):
            if not enabled():
                break
            cities = {c.identifier: c for c in g.owned_cities()}
            current = self.evacuation_orders(cities.values(), self.attacks(cities.values())).get(city.identifier)
            if not current or current.address != dest.address:
                break
            review = self.review(city)
            worker = next((w for w in review.workers if w.key == candidate.key), None)
            if not worker:
                continue
            o = worker.address
            pos, p, task = (g.pointer(o + offset) for offset in (0x200, PROFILE, 0x290))
            if (not pos or not p or not task or g.integer(pos + 0x10) not in (0, 1)
                    or self._str(pos + 0x18) != city.identifier):
                continue
            if (g.integer(task + 0x10) != 100 or g.read(o + 0x1F8, 1) != b"\x00"
                    or g.integer(p + 0x30) != 2 or worker.key == city.owner
                    or any(worker.key == self._str(city.profile + off) for off in (0x18, 0x20))):
                remaining.append(worker.name)
                continue
            counties, _ = self._counties(list(cities.values()))
            county = next((v for v in counties[city.identifier] if v.chief == worker.key), None)
            if worker.blocked and not county and worker.blocked != "军政已暂停":
                remaining.append(worker.name)
                continue
            if not enabled():
                break
            if county:
                empty = g.pointer(g.base + EMPTY_GAME_STRING)
                if not empty or g.string(empty):
                    raise ValueError("未读到空县令字段，暂停撤离。")
                self._call(city, APPOINT_CHIEF, self._county_args(city, county, empty, 0))
                if self._str(county.address + 0xA0):
                    raise ValueError(f"{worker.name}仍任县令，请核对撤离。")
            projects = [d for d in review.districts if d.manager == worker.key and d.projects]
            if projects:
                if worker.job:
                    self._job(city, worker, 0)
                review = self.review(city)
                self._link(replace(review, plan={}, districts=projects), enabled)
            worker = next(w for w in self._workers(city) if w.key == worker.key)
            self.transfer(Move(worker, city.identifier, dest.identifier, "无守军且敌军进攻", "避险"),
                          cities, 0, enabled)
            pos = g.pointer(o + 0x200)
            if enabled() and self._str(pos + 0x18) == dest.identifier and g.read(o + 0x1F8, 1) == b"\x00":
                moved.append(worker.name)
            elif enabled():
                remaining.append(worker.name)
        return moved, remaining

    def strategy(self, cities, attacks=None):
        if attacks is None:
            attacks = self.attacks(cities)
        borders = self._borders(cities, attacks)
        counties, chiefs = self._counties(cities)
        busy = self._busy(cities[0].owner)
        spouses, lord_city = self._household(cities[0].owner)
        if lord_city and lord_city not in borders:
            raise ValueError("君主驻地归属变化，暂停本轮调任。")
        reviews = {c.identifier: self.review(c, busy, (spouses, lord_city)) for c in cities}
        protected = chiefs | {self._str(c.profile + offset) for c in cities for offset in (0x18, 0x20)}
        where = {w.key: k for k, r in reviews.items() for w in r.workers}
        divided = divided_members(self.fixed_groups, where, cities[0].owner, lord_city)
        decisions = {k: counties_for(r, counties[k], borders[k], protected | spouses | divided)
                     for k, r in reviews.items()}
        protected.update(p.officer.key for plans in decisions.values() for p in plans if p.officer)
        for r in reviews.values():
            protected.update(a.officer.key for a in self.private_assignments(r, protected | divided) if a.officer)
        bonds, friendships = self._relations(reviews)
        result = allocate(reviews, borders, bonds, protected, self.cooldown,
                          spouses=spouses, lord_city=lord_city, affiliations=self.affiliations,
                          faction_names=self.faction_names, fixed_groups=self.fixed_groups,
                          friendships=friendships, divided_groups=divided)
        result.moves[:] = [move for move in result.moves if move.dest not in attacks]
        return reviews, result, decisions

    def transfer(self, move, cities, floor, enabled, *, residence=None):
        g, w = self.game, move.worker
        src, dest = cities[move.source], cities[move.dest]
        if src.owner != dest.owner or src.address == dest.address or w.key == src.owner:
            raise ValueError("调任城市或武将身份异常。")
        self._owned(dest)
        self._owned(src)
        spouses, lord_city = self._household(src.owner)
        if ((move.purpose not in ("同组归队", "避险") and (w.key in spouses) != (move.purpose == "夫人"))
                or (move.purpose in ("夫人", "待命") and lord_city != dest.identifier)
                or (move.purpose in ("加权互调", "同组归队") and lord_city != residence)):
            raise ValueError(f"{w.name} 的婚姻关系或君主位置变化，暂停调任。")
        if dest.identifier in self.attacks((dest,)):
            raise ValueError(f"{dest.name}有敌军来攻，暂停调入。")
        r = self.review(src, household=(spouses, lord_city))
        o = w.address
        p, task, work = (g.pointer(o + offset) for offset in (PROFILE, 0x290, 0x288))
        target = g.pointer(dest.address + 0x28)
        if (w not in r.workers or follow_delay(r, w)
                or (move.purpose == "待命" and not unassigned(r, w))
                or (move.purpose == "调配" and (w.blocked or sum(not a.blocked for a in r.workers) <= floor))
                or any(w.key == self._str(src.profile + off) for off in (0x18, 0x20))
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
        execute = (self.construction_remote.execute_on_main if action in (PLACE_BUILDING, INITIALIZE_FORMATION)
                   else self.remote.execute)
        if execute(city_routine(action), context + args):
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
        if not AUTO_CONSTRUCTION:
            raise ValueError("自动开工已暂停，当前仅显示公共设施规划。")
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

    def _build_estate(self, estate, addition, enabled):
        if not AUTO_CONSTRUCTION:
            raise ValueError("自动开工已暂停，当前仅显示私人地产规划。")
        g = self.game
        state = g.static(PLAYER_STATE)
        player = self._str(state + 0x28)
        _, hero, profile = g.locate(player)
        city, district, site = estate.city_address, estate.address, addition.site
        city_profile = g.pointer(city + CITY_PROFILE)
        row = self.catalog[addition.key]
        plots = g.pointer(district + 0x90)
        buildings = g.pointer(district + 0x78)
        deeds = g.pointer(state + 0x60)
        version = g.integer(plots + 0x1C)
        counts = g.pointer(buildings + 0x18)
        deeds_count = g.pointer(deeds + 0x18)
        definition = g.dictionary(g.pointer(g.static(OFFICER_MANAGER) + 0x120)).get(addition.key, (0, 0))[1]
        if (g.pointer(state + 0x30) != hero or not city_profile
                or g._city_directory().get(estate.city_id, (0, 0))[1] != city
                or district not in self._list(city + 0x120) or site.address not in g.list(plots)
                or purchased_plot(g, district, site.address) != site
                or g.pointer(buildings + 0x18) != counts or g.integer(plots + 0x1C) != version
                or not definition or self._str(definition + 0x10) != addition.key
                or g.integer(definition + 0x88) != addition.price
                or g.integer(definition + 0x58) not in (0, 2)
                or sorted((g.integer(definition + 0x90), g.integer(definition + 0x94))) != sorted((site.width, site.height))
                or g.read(definition + 0x80, 1)[0] != int(row["needStreet"])
                or g.array(g.pointer(definition + 0xD0), "i") != tuple(map(int, row["cityLimit"].split("/")))
                or g.read(definition + 0x10C, 8) != bytes(8)):
            raise ValueError("私产、地块或建筑条件已变化，下一轮重新规划。")
        context = struct.pack("<12Q", *(g.base + rva for rva in (DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, PLACE_BUILDING)),
                              city, city_profile, state, g.pointer(state + 0x28), g.pointer(city_profile + 0x10),
                              hero, profile, g.pointer(profile + 0x18))
        args = struct.pack("<3QIIQi4xQQ5QI", district, definition, site.address, addition.price, 0,
                           plots, version, buildings, counts, g.pointer(site.address + 0x28), deeds, deeds_count,
                           g.base + REGISTER_ESTATE, g.base + PERSONAL_FUNDS, len(site.tiles))
        if not enabled():
            return ""
        if self.construction_remote.execute_on_main(city_routine(PLACE_BUILDING, private=True), context + args):
            raise ValueError("私产或预算已变化，已暂停自动建造。")
        new = set(self._list(district + 0x78)) & set(self._list(state + 0x60))
        if not any(b not in {p.address for p in estate.properties} and
                   g.pointer(b + 0x60) == definition for b in new):
            raise ValueError("未确认新私人地产，请核对工程队列。")
        return f"{estate.city}开工{row['name']}，个人金钱 {addition.price:,}"

    def manage_estates(self, goal, enabled):
        if not AUTO_CONSTRUCTION:
            return "自动开工已暂停，当前仅显示私人地产规划"
        if not enabled():
            return ""
        money, estates = read_estates(self.game, self.catalog)
        capacity = {}
        working = set()
        for estate in estates:
            capacity.setdefault(estate.city_id, 0)
            capacity[estate.city_id] += sum(int(self.catalog[p.key]["armyCapacity"]) for p in estate.properties)
            if any(p.progress < 100 for p in estate.properties):
                working.add(estate.city_id)
        candidates = []
        for estate in estates:
            if estate.city_id not in working:
                addition = vacant_plan(estate, self.catalog, money, goal, city_capacity=capacity[estate.city_id])
                if addition:
                    candidates.append((estate, addition))
        if not candidates:
            return ""
        estate, addition = max(candidates, key=lambda pair: (pair[1].score, -pair[1].price, pair[0].city_id))
        return self._build_estate(estate, addition, enabled)

    def garrison_limit(self, city):
        """Read the city limit without requesting a Unity frame."""
        g = self.game
        bases = g.array(g.pointer(g.static(ARMY_SETTINGS) + 0x10), "i")
        size = 1 if g.integer(city.address + 0x2DC) == 1 else g.integer(city.address + 0x78)
        if not 0 <= size < len(bases):
            raise ValueError("未识别城市编制上限。")
        limit = max(1, bases[size])
        for district in self._list(city.address + 0x120):
            if not district or g.integer(district + 0x34) != 1:
                continue
            for building in self._list(district + 0x78):
                definition = g.pointer(building + 0x60)
                if not definition:
                    continue
                done, total = struct.unpack("<ff", g.read(building + 0x44, 8))
                if done < total:
                    # While an upgrade is in progress, the old building still supplies its slots.
                    original = self.catalog.get(self._str(definition + 0x70))
                    if original:
                        limit += int(original["armyCapacity"])
                else:
                    limit += g.integer(definition + 0xD8)
        return limit

    def garrison_start(self, review, *, limit=None):
        g, city = self.game, review.city
        if len(review.troops) >= (self.garrison_limit(city) if limit is None else limit):
            return False, "本城驻军编制已满"
        if g.read(g.static(PLAYER_STATE) + 0x1B8, 1) != b"\x00":
            return False, "等大地图恢复后复核"
        if city.values["治安"] < 500:
            return False, "治安低于 500，先稳住城内"
        if city.values["军粮"] <= 0:
            return False, "军粮已用尽，先补充军粮"
        if not any(not w.blocked and w.key not in review.awaiting_transfer for w in review.workers):
            return False, "等本城有可负责征兵的武将"
        if city.values["资金"] < MIN_FORMATION_PRICE + needs(city, review.troops)[0]:
            return False, "资金不足，优先保障现有部队征兵"
        return True, "按游戏编制及兵种配额组队，优先特殊兵种和骑兵"

    def _formation_quotas(self, city):
        g = self.game
        state = g.static(PLAYER_STATE)
        power = g.dictionary(g.pointer(state + 0x20)).get(city.owner, (0, 0))[1]
        if not power:
            raise ValueError("势力编制资料尚未就绪。")
        defs = g.dictionary(g.pointer(g.static(OFFICER_MANAGER) + 0xD0), keys=self.army_kinds)
        options = []
        for ident, row in self.army_kinds.items():
            if ident not in defs or row["banAI"] != "0":
                continue
            key, model = defs[ident]
            price = g.integer(model + 0x90)
            if price != int(row["createFee"]) or price <= 0:
                continue
            options.append(FormationKind(key, model, self._str(model + 0x28), price, int(row["limit"]) >= 0,
                                         int(row["type"]) in (2, 4), float(row["elite"])))
        if not options:
            raise ValueError("未读到可核对的原生兵种。")
        context = struct.pack("<7Q", *(g.base + rva for rva in (CITY_FORMATION_LIMIT, CITY_FORMATION_LIST,
                           FACTION_KIND_LIMIT, FACTION_KIND_COUNT)), city.address, power, len(options))
        context += b"".join(struct.pack("<Q", k.address) for k in options)
        output = 8 * (1 + len(options))
        result, data = self.construction_remote.execute_on_main(FORMATION_QUOTAS, context + bytes(output),
                                                                reply=(len(context), output))
        if result:
            raise ValueError("未读取到原生编制。")
        (limit, used), *quotas = struct.iter_unpack("<ii", data)
        if not 0 < limit <= 100 or not 0 <= used <= 100:
            raise ValueError("城池编制上限或已用编制无效。")
        available = [(kind, cap-count) for kind, (cap, count) in zip(options, quotas) if 0 <= count < cap]
        return limit, used, power, sorted(available,
                    key=lambda item: (not item[0].special, not item[0].mounted, -item[0].elite, item[0].price))

    def _create_formation(self, city, kind, power, reserve):
        g = self.game
        self._owned(city)
        troops = g.pointer(city.profile + CITY_TROOPS)
        version = g.pointer(troops + 0x18)
        city_key = g.pointer(city.address + 0x28)
        army_class = g.pointer(g.base + ARMY_CLASS)
        if (g.string(city_key) != city.identifier or not army_class
                or g.string(g.pointer(kind.address + 0x20)) != g.string(kind.key)
                or g.integer(kind.address + 0x90) != kind.price):
            raise ValueError("正式军编制或兵种资料已变化。")
        previous = {t.address for t in g.city_troops(city)}
        args = struct.pack("<12Q2i5Q", troops, version, city_key, kind.address, kind.key, army_class,
                           *(g.base + rva for rva in (ALLOCATE_FORMATION, FORMATION_CONSTRUCTOR,
                              MANAGED_REFERENCE_BARRIER, RESOLVE_METADATA, ADD_FORMATION_METADATA,
                              ADD_MANAGED_LIST_ITEM)), kind.price, kind.price + reserve, power,
                           *(g.base + rva for rva in (CITY_FORMATION_LIMIT, CITY_FORMATION_LIST,
                                                      FACTION_KIND_LIMIT, FACTION_KIND_COUNT)))
        self._call(city, INITIALIZE_FORMATION, args)
        new = [t for t in g.city_troops(city) if t.address not in previous]
        if len(new) != 1 or g.pointer(new[0].address + 0x38) != kind.address:
            raise ValueError("未确认新编制，请核对军政。")
        return new[0]

    def start_garrison(self, city, enabled):
        g = self.game
        if not enabled():
            return ""
        review = self.review(city)
        if not self.garrison_start(review)[0]:
            return ""
        limit, used, power, options = self._formation_quotas(city)
        if used >= limit or not options:
            return ""
        available = {w.key for w in review.workers if not w.blocked and w.key not in review.awaiting_transfer}
        vacancies = sum(t.strength < t.capacity and (not t.officer_id or t.officer_id in available)
                        for t in review.troops)
        target = min(limit - used, len(available) - vacancies)
        if target <= 0:
            return ""
        capacity = g._troop_limits()[0]
        formations = []
        for kind, quota in options:
            for _ in range(min(quota, target - len(formations))):
                if not enabled():
                    return "、".join(formations)
                reserve, grain = formation_budget(review.troops, capacity, len(formations) + 1)
                if (g.integer(city.profile + 0x28) < kind.price + reserve
                        or g.integer(city.profile + 0x2C) < grain):
                    break
                troop = self._create_formation(city, kind, power, reserve)
                formations.append(f"{troop.kind} #{troop.identifier}（{kind.price:,} 金）")
            if len(formations) >= target:
                break
        return (f"已组建 {'、'.join(formations)}，编制 {used+len(formations)}/{limit}"
                if formations else "")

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
        if AUTO_CONSTRUCTION and review.build and not review.build.delay and enabled():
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
