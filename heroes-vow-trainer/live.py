"""Windows process access and IL2CPP data views for Heroes' Vow v1.1.1."""

import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
from math import isfinite
from pathlib import Path
import struct
from dataclasses import dataclass

from savefile import ATTRIBUTES, SOULS, field_bounds


kernel = C.WinDLL("kernel32", use_last_error=True)
psapi = C.WinDLL("psapi", use_last_error=True)


def api(dll, name, result, *arguments):
    method = getattr(dll, name)
    method.restype = result
    method.argtypes = arguments
    return method


open_process = api(kernel, "OpenProcess", W.HANDLE, W.DWORD, W.BOOL, W.DWORD)
close_handle = api(kernel, "CloseHandle", W.BOOL, W.HANDLE)
get_exit_code_process = api(kernel, "GetExitCodeProcess", W.BOOL, W.HANDLE, C.POINTER(W.DWORD))
process_path = api(kernel, "QueryFullProcessImageNameW", W.BOOL, W.HANDLE, W.DWORD, W.LPWSTR, C.POINTER(W.DWORD))
read_memory = api(kernel, "ReadProcessMemory", W.BOOL, W.HANDLE, C.c_void_p, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t))
write_memory = api(kernel, "WriteProcessMemory", W.BOOL, W.HANDLE, C.c_void_p, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t))
enum_processes = api(psapi, "EnumProcesses", W.BOOL, C.POINTER(W.DWORD), W.DWORD, C.POINTER(W.DWORD))
enum_modules = api(psapi, "EnumProcessModulesEx", W.BOOL, W.HANDLE, C.POINTER(W.HMODULE), W.DWORD, C.POINTER(W.DWORD), W.DWORD)
module_path = api(psapi, "GetModuleFileNameExW", W.DWORD, W.HANDLE, W.HMODULE, W.LPWSTR, W.DWORD)

READ_ACCESS = 0x1010
MODULE_ACCESS = 0x0400
WRITE_ACCESS = 0x0028
BUILD_SHA = "64afc297d98ad6b8d8c1909a529395e921b6f9ac4d94c23eaedd04b7ad1b64d8"
OFFICER_MANAGER = 0x6032A08
OFFICER_CLASS = 0x5FA8370
STATIC_FIELDS = 0xB8
ACTIVE_ROSTER = 0x08
PROFILE = 0x120
PROFESSION_LEVELS = 0x70
INTERACTION_UI = 0x6008440
FORMULA_MANAGER = 0x5FCFB28
FORMULA_TABLE = 0x18
RELATIONSHIP_CHANCE_FORMULAS = (
    "1000208", "1000308", "1003419", "1003519",  # 恋爱表白、情爱表白及七夕分支
    "1012405", "1003319",                      # 求婚及七夕分支
)
WINE_RELATION_FORMULA = "1009005"
WINE_RELATION_BONUS = 80
SOCIAL_INTEREST = 0x2B8
GIFTS_THIS_QUARTER = 0x1D0
CITY_MANAGER = 0x6030080
PLAYER_STATE = 0x5FD72F0
ARMY_SETTINGS = 0x6012A30
ARMY_CLASS = 0x6010460
GARRISONED_PRIVATE_TROOPS = 0x108
CITY_PROFILE = 0xD8
CITY_TROOPS = 0x40
CITY_FIELDS = {
    "资金": (0x28, "<i", 2_147_483_647),
    "军粮": (0x2C, "<i", 2_147_483_647),
    "人口": (0x30, "<i", 2_147_483_647),
    "治安": (0x34, "<f", 1_000),
}
TROOP_STRENGTH = 0x50
TROOP_EXPERIENCE = 0x58
TROOP_MORALE = 0x5C
TROOP_RECRUIT = 0x48
TROOP_TRAIN = 0x49
EMPTY_GAME_STRING = 0x6021788
OFFICER_STATES = {0: "未登场", 1: "未发现", 3: "死亡"}
WORLD_TRAVEL_TASKS = {102, 103, 104, 109, 110, 112, 113}
OFFICER_TRAITS = 0xE8
HATES_WINE = 4
# Trait IDs from the current build's topic bonuses and gift events.
TOPIC_PREFERENCES = {
    0: "统率", 1: "武勇", 2: "智略", 42: "政略", 43: "魅力", 44: "意志",
    3: "饮酒", 45: "旅游", 6: "娱乐", 46: "财富", 5: "情色",
}
GIFT_PREFERENCES = {
    8: "书籍", 58: "衣物", 9: "马匹", 10: "武器", 57: "防具", 7: "宝物／礼物", 3: "酒",
}
ELEMENTS = ("金", "木", "水", "火", "土", "无")
BATTLE_WEAPONS = {
    "0": "徒手",
    "1": "长柄穿刺",
    "2": "长柄挥砍",
    "3": "短柄穿刺",
    "4": "短柄挥砍",
    "5": "弓箭",
    "6": "文官武器",
    "7": "乐器",
    "8": "盾牌",
}

# Profile array offset, live catalog offset, installed table.
LOADOUTS = {
    "军魂": (0xD0, 0xC8, "HeroWarSoul"),
    "武魂": (0xD8, 0x110, "HeroBattleSoul"),
    "智魂": (0xE0, 0x118, "HeroDebateSoul"),
    "军团技": (0xB8, 0xC0, "HeroWarSkill"),
    "武斗技": (0xC0, 0xF0, "HeroBattleCard"),
    "舌战技": (0xC8, 0x100, "HeroDebateCard"),
}


@dataclass(frozen=True)
class Ability:
    identifier: str
    name: str
    rank: int
    cost: int
    element: int
    description: str
    weapon_requirements: tuple[tuple[str, int], ...] = ()
    forbids_shield: bool = False

    @property
    def weapon_requirement_text(self):
        parts = [
            f"{weapon} ≥{minimum}" if minimum else weapon
            for weapon, minimum in self.weapon_requirements
        ]
        text = " / ".join(parts) or "不限武器"
        return f"{text}（禁用盾牌）" if self.forbids_shield else text


@dataclass(frozen=True)
class LiveOfficer:
    identifier: str
    name: str
    values: dict
    location: str
    status: str
    faction: str
    gender: str
    liked_topics: str
    liked_gifts: str


@dataclass(frozen=True)
class LiveCity:
    identifier: str
    name: str
    owner: str
    address: int
    profile: int
    values: dict


@dataclass(frozen=True)
class LiveTroop:
    city_id: str
    identifier: int
    address: int
    city: str
    kind: str
    officer: str
    strength: int
    capacity: int
    experience: int
    experience_limit: int
    morale: float
    morale_limit: int
    recruiting: bool = False
    training: bool = False
    officer_id: str = ""

    @property
    def needs_training(self):
        return (self.strength < self.capacity or self.experience < self.experience_limit
                or self.morale < self.morale_limit)


def game_process():
    pids = (W.DWORD * 16384)()
    size = W.DWORD()
    if not enum_processes(pids, C.sizeof(pids), C.byref(size)):
        raise C.WinError(C.get_last_error())
    games = []
    for pid in pids[:size.value // C.sizeof(W.DWORD)]:
        handle = open_process(0x1000, False, pid)
        if not handle:
            continue
        try:
            buf = C.create_unicode_buffer(32768)
            length = W.DWORD(len(buf))
            if process_path(handle, 0, buf, C.byref(length)):
                path = Path(buf.value)
                if path.name.casefold() == "threekingdom.exe":
                    games.append((pid, path))
        finally:
            close_handle(handle)
    if len(games) != 1:
        raise ValueError("请打开一个《英雄立志传：三国志》游戏进程。")
    return games[0]


def officer_field_bounds(field):
    if field in ATTRIBUTES:
        return 0, 300
    if field.endswith("资质"):
        return 0, 30
    return field_bounds(field)


class GameMemory:
    def __init__(self, writable=False):
        if C.sizeof(C.c_void_p) != 8:
            raise ValueError("请使用 64 位 Python。")
        self.pid, self.path = game_process()
        self.handle = open_process(
            READ_ACCESS | MODULE_ACCESS | (WRITE_ACCESS if writable else 0), False, self.pid
        )
        if not self.handle:
            raise C.WinError(C.get_last_error())
        try:
            modules = (W.HMODULE * 2048)()
            size = W.DWORD()
            if not enum_modules(self.handle, modules, C.sizeof(modules), C.byref(size), 3):
                raise C.WinError(C.get_last_error())
            name = C.create_unicode_buffer(32768)
            for address in modules[:size.value // C.sizeof(W.HMODULE)]:
                if module_path(self.handle, address, name, len(name)) and Path(name.value).name.casefold() == "gameassembly.dll":
                    self.base = address
                    self.assembly = Path(name.value)
                    break
            else:
                raise ValueError("游戏尚未完成加载。")
            with self.assembly.open("rb") as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != BUILD_SHA:
                    raise ValueError("当前仅支持已验证的 v1.1.1 Steam 版本。")
            self.officer_class = self.pointer(self.base + OFFICER_CLASS)
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.handle:
            close_handle(self.handle)
            self.handle = None

    def is_running(self):
        exit_code = W.DWORD()
        return bool(self.handle and get_exit_code_process(self.handle, C.byref(exit_code))
                    and exit_code.value == 259)  # STILL_ACTIVE

    def read(self, address, size):
        buf = C.create_string_buffer(size)
        transferred = C.c_size_t()
        if not read_memory(self.handle, address, buf, size, C.byref(transferred)) or transferred.value != size:
            raise C.WinError(C.get_last_error())
        return buf.raw

    def write(self, address, data):
        transferred = C.c_size_t()
        if not write_memory(self.handle, address, data, len(data), C.byref(transferred)) or transferred.value != len(data):
            raise C.WinError(C.get_last_error())
        if self.read(address, len(data)) != data:
            raise ValueError("无法回读修改后的数值。")

    def pointer(self, address):
        return struct.unpack("<Q", self.read(address, 8))[0]

    def integer(self, address):
        return struct.unpack("<i", self.read(address, 4))[0]

    def string(self, address):
        if not address:
            return ""
        size = self.integer(address + 0x10)
        if not 0 <= size <= 4096:
            raise ValueError("当前游戏的字符串结构无效。")
        return self.read(address + 0x14, size * 2).decode("utf-16-le") if size else ""

    def static(self, class_rva):
        klass = self.pointer(self.base + class_rva)
        if not klass:
            raise ValueError("请先在游戏中进入一个剧本。")
        base = self.pointer(klass + STATIC_FIELDS)
        if not base:
            raise ValueError("请先在游戏中进入一个剧本。")
        return base

    def array(self, address, item_format, length=None, limit=20000):
        if not address:
            return ()
        capacity = self.pointer(address + 0x18)
        length = capacity if length is None else length
        if not 0 <= length <= capacity <= limit:
            raise ValueError("当前游戏的数组结构无效。")
        data = self.read(address + 0x20, length * struct.calcsize("<" + item_format)) if length else b""
        return struct.unpack("<" + item_format * length, data)

    def list(self, address, item_format="Q"):
        if not address:
            return ()
        array, size = struct.unpack("<Qi", self.read(address + 0x10, 12))
        return self.array(array, item_format, size)

    def dictionary(self, address, *, keys=None, limit=20000):
        """Read Dictionary<string, object> entries with reference-type values."""
        if not address:
            return {}
        entries, count, _, _, _ = struct.unpack("<Qiiii", self.read(address + 0x18, 24))
        if not entries:
            return {}
        capacity = self.pointer(entries + 0x18)
        if not 0 <= count <= capacity <= limit:
            raise ValueError("当前游戏的字典结构无效。")
        raw = self.read(entries + 0x20, count * 24) if count else b""
        result = {}
        for _, chain, key, value in struct.iter_unpack("<IiQQ", raw):
            if chain >= -1 and key and value:
                identifier = self.string(key)
                if keys is None or identifier in keys:
                    result[identifier] = (key, value)
                    if keys is not None and len(result) == len(keys):
                        break
        return result

    def roster(self, all_officers=False):
        root = self.static(OFFICER_MANAGER)
        active = self.dictionary(self.pointer(root + ACTIVE_ROSTER))
        if not active:
            raise ValueError("当前没有已载入的武将。")
        player = self.static(PLAYER_STATE)
        player_id = self.string(self.pointer(player + 0x28))
        companions = {self.string(key) for key in self.list(self.pointer(player + 0x40))}
        cities = {}
        for city_id, (_, city) in self.dictionary(self.pointer(self.static(CITY_MANAGER) + 0x50)).items():
            label = self.pointer(city + 0x10)
            cities[city_id] = self.string(self.pointer(label + 0x10)) if label else city_id
        factions = {}
        for faction_id, (_, faction) in self.dictionary(self.pointer(player + 0x20)).items():
            leader = active.get(faction_id, (0, 0))[1]
            name = self.string(self.pointer(faction + 0x18))
            factions[faction_id] = name or (self.string(self.pointer(leader + 0x38)) if leader else faction_id)
        registered = set(self.list(self.pointer(root))) if not all_officers else None
        rows = []
        for identifier, (_, officer) in active.items():
            if registered is not None and officer not in registered and not identifier.startswith("NWJ"):
                continue
            if identifier == "DefaultHeroID" or self.pointer(officer) != self.officer_class:
                continue
            name = self.string(self.pointer(officer + 0x38))
            profile = self.pointer(officer + PROFILE)
            if name and profile and self.pointer(profile + 0x10) == officer:
                fields = self.fields(officer, profile)
                faction_id = self.string(self.pointer(profile + 0x18))
                state = self.integer(profile + 0x30)
                captive = self.read(officer + 0x1F8, 1) == b"\x01"
                status = OFFICER_STATES.get(state)
                if status is None:
                    if captive:
                        status = "俘虏"
                    elif faction_id == identifier:
                        status = "君主"
                    else:
                        status = "仕官" if faction_id else "在野"
                location = self.officer_location(officer, profile, cities, identifier == player_id,
                                                 identifier in companions, captive)
                gender = {0: "男", 1: "女"}.get(self.integer(officer + 0x4C), "—")
                topics, gifts = self.officer_preferences(officer)
                rows.append(LiveOfficer(identifier, name, self.read_fields(fields), location,
                                        status, factions.get(faction_id, faction_id), gender, topics, gifts))
        if not rows:
            raise ValueError("没有找到可编辑的武将记录。")
        return rows

    def officer_preferences(self, officer):
        records = self.list(self.pointer(officer + OFFICER_TRAITS))
        traits = {self.integer(record + 0x10) for record in records if record}
        topics = "、".join(name for key, name in TOPIC_PREFERENCES.items()
                          if key in traits and (key != 3 or HATES_WINE not in traits))
        gifts = "、".join(name for key, name in GIFT_PREFERENCES.items() if key in traits)
        return topics, gifts

    def officer_location(self, officer, profile, cities, is_player, companion, captive):
        if self.integer(profile + 0x30) in (0, 3):
            return ""
        if companion:
            return "同行"
        task = self.pointer(officer + 0x290)
        task_type = self.integer(task + 0x10) if task else 0
        if captive:
            city_id = self.string(self.pointer(task + 0x20)) if task else ""
            return f"{cities[city_id]} · 关押" if city_id in cities else "关押中"
        if task_type == 105:
            return "大地图 · 出征"
        if task_type == 115:
            return "大地图 · 跑商"
        if task_type in WORLD_TRAVEL_TASKS:
            return "大地图 · 移动"
        if is_player:
            position = self.pointer(officer + 0x200)
            if position and self.integer(position + 0x10) <= 1:
                city_id = self.string(self.pointer(position + 0x18))
                if city_id in cities:
                    return cities[city_id]
            elif position:
                return "大地图"
        city_offset = task + 0x20 if task_type in (101, 108, 111) else profile + 0x40
        city_id = self.string(self.pointer(city_offset))
        return cities.get(city_id, city_id)

    def locate(self, identifier):
        root = self.static(OFFICER_MANAGER)
        active = self.dictionary(self.pointer(root + ACTIVE_ROSTER))
        if identifier not in active:
            raise ValueError("武将已离开当前剧本，请刷新列表。")
        _, officer = active[identifier]
        profile = self.pointer(officer + PROFILE)
        if (self.pointer(officer) != self.officer_class
                or self.string(self.pointer(officer + 0x30)) != identifier
                or not profile or self.pointer(profile + 0x10) != officer):
            raise ValueError("当前武将记录已经变化，请刷新列表。")
        return root, officer, profile

    def conversation_officer(self):
        klass = self.pointer(self.base + INTERACTION_UI)
        # IL2CPP leaves an encoded metadata reference here until the UI is initialized.
        ui = self.pointer(klass + STATIC_FIELDS) if klass and not (klass & 1) else 0
        if not ui or self.read(ui + 0x2B, 1) != b"\x01":
            return None
        identifier = self.string(self.pointer(ui + 0x08))
        root = self.static(OFFICER_MANAGER)
        if not identifier or identifier not in self.dictionary(self.pointer(root + ACTIVE_ROSTER)):
            return None
        return identifier

    def refill_social_actions(self, identifier, topics, gifts, *, social_interest=False):
        location = self.locate(identifier)
        _, officer, _ = location
        changes = []
        if topics or social_interest:
            minimum = 3 if social_interest else 2
            address = officer + SOCIAL_INTEREST
            interest = self.integer(address)
            if 0 <= interest < minimum:
                changes.append((address, struct.pack("<i", interest), struct.pack("<i", minimum)))
        if gifts:
            address = officer + GIFTS_THIS_QUARTER
            sent = self.integer(address)
            if sent > 0:
                changes.append((address, struct.pack("<i", sent), struct.pack("<i", 0)))
        if changes and self.conversation_officer() == identifier:
            return self.commit(self.identity(identifier, location), changes)

    def _player_city_owner(self):
        player = self.string(self.pointer(self.static(PLAYER_STATE) + 0x28))
        if player:
            _, _, profile = self.locate(player)
            if self.string(self.pointer(profile + 0x18)) == player:
                return player
        return ""

    def _city_directory(self):
        return self.dictionary(self.pointer(self.static(CITY_MANAGER) + 0x50))

    def owned_cities(self):
        player = self._player_city_owner()
        if not player:
            return ()
        result = []
        for identifier, (_, address) in self._city_directory().items():
            profile = self.pointer(address + CITY_PROFILE)
            if not profile or self.string(self.pointer(profile + 0x10)) != player:
                continue
            label = self.pointer(address + 0x10)
            name = self.string(self.pointer(label + 0x10)) if label else identifier
            values = {
                field: struct.unpack(fmt, self.read(profile + offset, 4))[0]
                for field, (offset, fmt, _) in CITY_FIELDS.items()
            }
            result.append(LiveCity(identifier, name, player, address, profile, values))
        return sorted(result, key=lambda city: (city.name, city.identifier))

    def owns_city(self, city):
        player = self._player_city_owner()
        if not player or player != city.owner:
            return False
        _, address = self._city_directory().get(city.identifier, (0, 0))
        return (address == city.address
                and self.pointer(address + CITY_PROFILE) == city.profile
                and self.string(self.pointer(city.profile + 0x10)) == player)

    def set_city_values(self, city, values):
        changes = []
        for name, value in values.items():
            offset, fmt, maximum = CITY_FIELDS[name]
            if not 0 <= value <= maximum:
                raise ValueError(f"{name}请输入 0 到 {maximum} 之间的数值。")
            before = struct.pack(fmt, city.values[name])
            after = struct.pack(fmt, value)
            if before != after:
                changes.append((city.profile + offset, before, after))
        if not self.owns_city(city):
            raise ValueError("该城池已不在主角名下，或剧本已重新载入。请刷新城市列表。")
        self._commit_bytes(changes, lambda: self.owns_city(city))
        return len(changes)

    def _troop_limits(self):
        settings = self.static(ARMY_SETTINGS)
        capacity = self.integer(settings + 0x2C)
        experience_limit, morale_limit = struct.unpack("<ii", self.read(settings + 0x18, 8))
        if min(capacity, experience_limit, morale_limit) <= 0:
            raise ValueError("当前剧本没有可用的部队编制或训练上限。")
        return capacity, experience_limit, morale_limit

    def _read_troop(self, city_id, city_name, address, officers, limits):
        capacity, experience_limit, morale_limit = limits
        kind = self.pointer(address + 0x38)
        officer_id = self.string(self.pointer(address + 0x40))
        officer = officers.get(officer_id, (0, 0))[1]
        strength, experience, morale = struct.unpack("<i4xif", self.read(address + TROOP_STRENGTH, 16))
        recruiting, training = self.read(address + TROOP_RECRUIT, 2)
        return LiveTroop(
            city_id, self.integer(address + 0x28), address, city_name,
            self.string(self.pointer(kind + 0x28)) if kind else "未知兵种",
            self.string(self.pointer(officer + 0x38)) if officer else "",
            strength, capacity, experience, experience_limit, morale, morale_limit,
            recruiting == 1, training == 1, officer_id,
        )

    def private_troops(self):
        limits = self._troop_limits()
        army_class = self.pointer(self.base + ARMY_CLASS)
        officers = self.dictionary(self.pointer(self.static(OFFICER_MANAGER) + ACTIVE_ROSTER))
        rows = []
        for city_id, (_, city) in self._city_directory().items():
            for address in self.list(self.pointer(city + GARRISONED_PRIVATE_TROOPS)):
                if not address or self.pointer(address) != army_class:
                    raise ValueError("私军部队的数据布局已变化。")
                if self.read(address + 0x10, 1) != b"\x01":
                    continue
                if self.string(self.pointer(address + 0x20)) != city_id:
                    continue
                city_label = self.pointer(city + 0x10)
                city_name = self.string(self.pointer(city_label + 0x10)) if city_label else city_id
                rows.append(self._read_troop(city_id, city_name, address, officers, limits))
        return rows

    def _city_troop_addresses(self, city):
        if not self.owns_city(city):
            raise ValueError("该城池已不在主角名下。请刷新城市列表。")
        army_class = self.pointer(self.base + ARMY_CLASS)
        addresses = []
        for address in self.list(self.pointer(city.profile + CITY_TROOPS)):
            if not address or self.pointer(address) != army_class:
                raise ValueError("正式部队的数据布局已变化。")
            if (self.read(address + 0x10, 1) == b"\x00"
                    and self.string(self.pointer(address + 0x18)) == city.owner
                    and self.string(self.pointer(address + 0x20)) == city.identifier):
                addresses.append(address)
        return tuple(addresses)

    def city_troops(self, city):
        addresses = self._city_troop_addresses(city)
        limits = self._troop_limits()
        officers = self.dictionary(self.pointer(self.static(OFFICER_MANAGER) + ACTIVE_ROSTER))
        return [self._read_troop(city.identifier, city.name, address, officers, limits)
                for address in addresses]

    def _commit_city_troops(self, city, troops, changes):
        expected = {troop.address: troop.identifier for troop in troops}

        def still_owned():
            if not self.owns_city(city):
                return False
            addresses = set(self._city_troop_addresses(city))
            return expected.keys() <= addresses and all(
                self.integer(address + 0x28) == identifier for address, identifier in expected.items()
            )

        if not still_owned():
            raise ValueError("正式部队或城市归属已变化。请刷新后再试。")
        self._commit_bytes(changes, still_owned)

    def fill_city_troops(self, city):
        troops = self.city_troops(city)
        changes = [change for troop in troops for change in self._troop_fill_changes(troop)]
        self._commit_city_troops(city, troops, changes)
        return self.city_troops(city)

    def enable_city_training(self, city, release_manual_units=False):
        troops = self.city_troops(city)
        changes = []
        for troop in troops:
            address = troop.address + TROOP_RECRUIT
            before = self.read(address, TROOP_TRAIN - TROOP_RECRUIT + 1)
            if before != b"\x01\x01":
                changes.append((address, before, b"\x01\x01"))
            if release_manual_units and troop.needs_training and troop.officer_id == city.owner:
                assignment = troop.address + 0x40
                before = self.read(assignment, 8)
                if self.string(struct.unpack("<Q", before)[0]) == city.owner:
                    empty = self.pointer(self.base + EMPTY_GAME_STRING)
                    if not empty or self.string(empty):
                        raise ValueError("游戏的部队负责人字段尚未初始化。")
                    changes.append((assignment, before, struct.pack("<Q", empty)))
        self._commit_city_troops(city, troops, changes)

    def fill_private_troop(self, selected):
        def find_selected():
            return next((t for t in self.private_troops() if (t.city_id, t.identifier, t.address) == (
                selected.city_id, selected.identifier, selected.address,
            )), None)

        troop = find_selected()
        if troop is None:
            raise ValueError("这支私军已离开驻地或剧本已重新载入，请刷新列表。")
        self._commit_bytes(self._troop_fill_changes(troop), lambda: find_selected() is not None)
        return troop

    @staticmethod
    def _troop_fill_changes(troop):
        if not 0 <= troop.strength <= troop.capacity:
            raise ValueError("部队兵力超出当前编制范围，请先核对游戏中的数据。")
        if troop.experience < 0 or not isfinite(troop.morale) or troop.morale < 0:
            raise ValueError("部队训练数值异常，请先核对游戏中的数据。")
        return [
            (troop.address + offset, struct.pack(fmt, value), struct.pack(fmt, limit))
            for offset, fmt, value, limit in (
                (TROOP_STRENGTH, "<i", troop.strength, troop.capacity),
                (TROOP_EXPERIENCE, "<i", troop.experience, troop.experience_limit),
                (TROOP_MORALE, "<f", troop.morale, troop.morale_limit),
            ) if value < limit
        ]

    def fields(self, officer, profile):
        fields = {"金钱": officer + 0x308}
        service = self.pointer(officer + 0x290)
        if service:
            fields["忠诚"] = service + 0x10
        for address, labels in (
            (profile + 0x48, ATTRIBUTES),
            (officer + 0x50, tuple(f"{label}资质" for label in ATTRIBUTES)),
            (profile + 0x50, tuple(f"{soul}点" for soul in SOULS)),
            (profile + 0x58, tuple(f"{soul}重数" for soul in SOULS)),
        ):
            array = self.pointer(address)
            if not array or self.pointer(array + 0x18) != len(labels):
                raise ValueError("武将能力表不符合当前版本的布局。")
            fields.update({label: array + 0x20 + index * 4 for index, label in enumerate(labels)})
        return fields

    def read_fields(self, fields):
        return {name: self.integer(address) for name, address in fields.items()}

    def snapshot(self, identifier):
        _, officer, profile = self.locate(identifier)
        return self.read_fields(self.fields(officer, profile))

    def _installed_rows(self, filename):
        source = self.path.parent / "ThreeKingdom_Data/StreamingAssets/Json" / f"{filename}.json"
        with source.open(encoding="utf-8-sig") as stream:
            return json.load(stream, strict=False)

    def relationship_chance_changes(self, enabled):
        """Prepare the confession, proposal and shared-wine formula updates."""
        identifiers = (*RELATIONSHIP_CHANCE_FORMULAS, WINE_RELATION_FORMULA)
        originals = {row["id"]: row["formula"] for row in self._installed_rows("Formula")
                     if row.get("id") in identifiers}
        slot = self.static(FORMULA_MANAGER) + FORMULA_TABLE
        table = self.pointer(slot)
        formulas = self.dictionary(table)
        changes = []
        for identifier in identifiers:
            if identifier not in formulas or identifier not in originals:
                raise ValueError("游戏中尚未加载表白和求婚判定公式。")
            formula = formulas[identifier][1]
            original = originals[identifier]
            # Keep the managed string's length and use a value above the roll's range.
            replacement = "101"
            current = self.string(formula)
            if identifier == WINE_RELATION_FORMULA:
                # ItemValue is nonnegative. Truncation preserves the original floor.
                if original != "var4/10.0*Math.floor(ItemValue/60)":
                    raise ValueError("游戏中的饮酒关系公式与当前版本不符。")
                replacement = f"var4*.1*~~(ItemValue/60)+{WINE_RELATION_BONUS}"
            replacement = replacement.ljust(len(original))
            if len(replacement) != len(original) or current not in (original, replacement):
                raise ValueError("游戏中的社交判定公式与当前版本不符。")
            desired = replacement if enabled else original
            if current != desired:
                changes.append((formula + 0x14, current.encode("utf-16-le"), desired.encode("utf-16-le")))
        return slot, table, changes

    def catalog(self, kind):
        _, catalog_offset, filename = LOADOUTS[kind]
        root = self.static(OFFICER_MANAGER)
        catalog = self.dictionary(self.pointer(root + catalog_offset))
        rows = self._installed_rows(filename)

        def weapon_requirements(row):
            for requirement in (row.get("aryWeapon") or "").split(";"):
                weapon, _, minimum = requirement.strip().partition("/")
                if weapon:
                    yield BATTLE_WEAPONS.get(weapon, f"类型 {weapon}"), int(minimum or 0)

        result = [
            Ability(
                row["id"], row["name"], int(row.get("level") or 0),
                int(row.get("soulPoint") or 0), int(row.get("element") or 0),
                row.get("description") or row.get("description2") or "",
                tuple(weapon_requirements(row)) if kind == "武斗技" else (),
                kind == "武斗技" and row.get("noShield") == "1",
            )
            for row in rows
            if row.get("id") in catalog and row.get("name")
            and row.get("isLine") != "1" and not row["name"].startswith(("*", "///"))
        ]
        return sorted(result, key=lambda item: (-item.rank, -item.cost, item.name))

    def equipped(self, identifier, kind):
        _, _, profile = self.locate(identifier)
        array = self.pointer(profile + LOADOUTS[kind][0])
        return tuple(self.string(ptr) for ptr in self.array(array, "Q", limit=16))

    def identity(self, identifier, location=None):
        root, officer, profile = location or self.locate(identifier)
        pointers = (
            self.pointer(officer + 0x50), self.pointer(officer + 0x290),
            *(self.pointer(profile + offset) for offset in (0x48, 0x50, 0x58, PROFESSION_LEVELS, 0x108)),
            *(self.pointer(profile + offset) for offset, _, _ in LOADOUTS.values()),
        )
        return identifier, root, officer, profile, pointers

    def commit(self, identity, changes):
        """Compare live bytes and verify each write. Roll back completed changes on error."""
        def still_same_officer():
            return self.identity(identity[0]) == identity

        if not still_same_officer():
            raise ValueError("游戏重新载入了武将，请刷新列表。")
        self._commit_bytes(changes, still_same_officer)
        return identity, [(address, after, before) for address, before, after in changes]

    def _commit_bytes(self, changes, still_same_record):
        for address, before, _ in changes:
            if self.read(address, len(before)) != before:
                raise ValueError("游戏中的数据已变化，请刷新后重试。")
        applied = []
        try:
            for address, before, after in changes:
                applied.append((address, before, after))
                self.write(address, after)
        except (OSError, ValueError) as error:
            if not still_same_record():
                raise ValueError("修改中断，游戏已换档。请核对当前数值。") from error
            for address, before, after in reversed(applied):
                current = self.read(address, len(before))
                if current == after:
                    self.write(address, before)
                elif current != before:
                    raise ValueError("游戏同时更新了数值，请核对当前状态。") from error
            raise

    def set_values(self, identifier, expected, values):
        location = self.locate(identifier)
        identity = self.identity(identifier, location)
        _, officer, profile = location
        fields = self.fields(officer, profile)
        changes = []
        for name, value in values.items():
            if value == expected[name]:
                continue
            low, high = officer_field_bounds(name)
            if not low <= value <= high:
                raise ValueError(f"{name}请输入 {low} 到 {high} 之间的整数。")
            changes.append((fields[name], struct.pack("<i", expected[name]), struct.pack("<i", value)))
        return self.commit(identity, changes)

    def equip(self, identifier, kind, slot, ability, expected):
        location = self.locate(identifier)
        identity = self.identity(identifier, location)
        root, _, profile = location
        offset, catalog_offset, _ = LOADOUTS[kind]
        array = self.pointer(profile + offset)
        slots = self.array(array, "Q", limit=16)
        if not 0 <= slot < len(slots) or self.string(slots[slot]) != expected:
            raise ValueError("装备栏已变化，请刷新后再选。")
        if 0 <= ability.element < 5 and slot != ability.element:
            raise ValueError(f"「{ability.name}」需要装备到{ELEMENTS[ability.element]}槽。")
        catalog = self.dictionary(self.pointer(root + catalog_offset))
        if ability.identifier not in catalog:
            raise ValueError("该魂技没有载入当前游戏。")
        if any(self.string(ptr) == ability.identifier for ptr in slots):
            raise ValueError("该魂技已在这个武将的装备栏里。")
        # Use the existing managed string rooted by the game's ability dictionary.
        replacement, _ = catalog[ability.identifier]
        return self.commit(
            identity,
            [(array + 0x20 + slot * 8, struct.pack("<Q", slots[slot]), struct.pack("<Q", replacement))],
        )
