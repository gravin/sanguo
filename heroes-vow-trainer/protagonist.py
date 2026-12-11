"""Load, validate and apply the protagonist's starting loadout."""

import json
from itertools import chain
from pathlib import Path
import struct
from tempfile import NamedTemporaryFile

from inventory import ITEM_LIMIT, Inventory
from live import ACTIVE_ROSTER, LOADOUTS, PROFILE, PROFESSION_LEVELS, SOULS, field_bounds


PRESET_PATH = Path(__file__).resolve().parent / ".local" / "protagonist.json"
DEFAULT_PRESET_PATH = Path(__file__).with_name("default_protagonist.json")
PRESET_VERSION = 2
EQUIPMENT = 0x108
EQUIPMENT_SLOTS = {
    "主手": {"0"}, "护甲": {"1"}, "头盔": {"4"}, "宝物": {"2"}, "坐骑": {"3"}, "副手": {"0", "7"},
}
SOUL_FIELDS = tuple(f"{soul}{field}" for soul in SOULS for field in ("点", "重数"))
CRAFTING_FIELDS = {
    "锻造力（建造特性）": ("construction", 9),
    "纺织力（农业特性）": ("agriculture", 8),
}
CRAFTING_MAX_LEVEL = 6
# The game's soul screen reads these unequipped lists alongside the equipped slots.
ABILITY_BAGS = {"军团技": 0x88, "武斗技": 0x90, "舌战技": 0x98, "军魂": 0xA0, "武魂": 0xA8, "智魂": 0xB0}


def read_preset(path=PRESET_PATH):
    source = path if path.is_file() else DEFAULT_PRESET_PATH
    data = json.loads(source.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("version") not in (1, PRESET_VERSION):
        raise ValueError("开局套装的配置格式不受支持。")
    if data["version"] == 1:
        default = read_preset(DEFAULT_PRESET_PATH)
        data = {**data, "version": PRESET_VERSION, "items": default["items"]}
    return data


def save_preset(data, path=PRESET_PATH):
    path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
    try:
        temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


class Protagonist:
    def __init__(self, game):
        self.game = game
        self.inventory = Inventory(game)
        self.abilities = {kind: {a.identifier: a for a in game.catalog(kind)} for kind in LOADOUTS}
        self.gear = {row["id"]: row["equipType"] for row in game._installed_rows("Equipment")
                     if row.get("id") in self.inventory.items}

    def validate(self, data):
        try:
            for item, count in data["items"].items():
                if item not in self.inventory.items or type(count) is not int or not 1 <= count <= ITEM_LIMIT:
                    raise ValueError(f"物品 {item} 不在当前目录，或数量无效。")
            if len(data["equipment"]) != len(EQUIPMENT_SLOTS):
                raise ValueError("装备栏数量无效。")
            for item, (slot, types) in zip(data["equipment"], EQUIPMENT_SLOTS.items()):
                if item not in (None, "") and self.gear.get(item) not in types:
                    raise ValueError(f"装备 {item} 无法放入{slot}。")
            for field in SOUL_FIELDS:
                low, high = field_bounds(field)
                value = data["souls"][field]
                if field == "武魂点" and value is None:
                    continue
                if type(value) is not int or not low <= value <= high:
                    raise ValueError(f"{field}请输入 {low} 到 {high} 之间的整数。")
            crafting = data.get("crafting", {})
            for label, (key, _) in CRAFTING_FIELDS.items():
                level = crafting.get(key)
                if level is not None and (type(level) is not int or not 0 <= level <= CRAFTING_MAX_LEVEL):
                    raise ValueError(f"{label}请输入 0 到 {CRAFTING_MAX_LEVEL} 之间的特性等级，或留空。")
            for kind, catalog in self.abilities.items():
                slots = data["loadouts"][kind]
                selected = [key for key in slots if key]
                if len(slots) != 5 or len(selected) != len(set(selected)):
                    raise ValueError(f"{kind}槽数量无效或有重复选项。")
                for slot, key in enumerate(slots):
                    if key and (key not in catalog or 0 <= catalog[key].element < 5 and catalog[key].element != slot):
                        raise ValueError(f"{kind}第 {slot + 1} 槽的选项 {key} 无效。")
        except (TypeError, AttributeError, KeyError):
            raise ValueError("主角配置格式有误。") from None

    def apply(self, data):
        self.validate(data)
        self.inventory.finish_pending()
        game = self.game
        owner = self.inventory.player()
        identifier, officer = owner
        location = game.locate(identifier)
        root, _, profile = location
        identity = game.identity(identifier, location)
        sections = [(EQUIPMENT, 0x40, data["equipment"])]
        sections.extend((offset, catalog, data["loadouts"][kind]) for kind, (offset, catalog, _) in LOADOUTS.items())
        changes = []
        empty = None
        for offset, catalog, desired in sections:
            address = game.pointer(profile + offset)
            slots = game.array(address, "Q", limit=16)
            if len(slots) != len(desired):
                raise ValueError("当前主角的装备槽结构不符。")
            keys = game.dictionary(game.pointer(root + catalog), keys={key for key in desired if key}) if any(desired) else {}
            replacement = []
            for before, key in zip(slots, desired):
                if key is None or game.string(before) == key:
                    replacement.append(before)
                    continue
                if key:
                    if key not in keys:
                        raise ValueError(f"当前剧本未载入 {key}。")
                    after = keys[key][0]
                else:
                    if empty is None:
                        empty = self._empty_string(root, profile, sections)
                    after = empty
                replacement.append(after)
            if None in desired:
                changes.extend(
                    (address + 0x20 + index * 8, struct.pack("<Q", before), struct.pack("<Q", after))
                    for index, (before, after) in enumerate(zip(slots, replacement)) if before != after
                )
            elif tuple(replacement) != slots:
                layout = f"<{len(slots)}Q"
                changes.append((address + 0x20, struct.pack(layout, *slots), struct.pack(layout, *replacement)))

        fields = game.fields(officer, profile)
        for field in SOUL_FIELDS:
            value = data["souls"][field]
            if value is None:
                continue
            address = fields[field]
            before = game.read(address, 4)
            after = struct.pack("<i", value)
            if before != after:
                changes.append((address, before, after))
        changes.extend(self._crafting_changes(profile, data.get("crafting", {})))

        current = self.inventory.quantities()
        added = 0
        for key, target in data["items"].items():
            count = current.get(key, 0)
            if count < target:
                amount = target - count
                self.inventory.add(key, amount, owner=owner)
                added += amount
        if self.inventory.player() != owner:
            raise ValueError("套用时主角发生变化，请重新连接。")
        bags = {kind: game.pointer(profile + offset) for kind, offset in ABILITY_BAGS.items()}
        for kind, bag in bags.items():
            changes.extend(self._ability_bag_changes(bag, data["loadouts"][kind]))
        game.commit(identity, changes)
        for kind in LOADOUTS:
            equipped = tuple(data["loadouts"][kind])
            if (game.equipped(identifier, kind) != equipped
                    or self._ability_bag_changes(game.pointer(profile + ABILITY_BAGS[kind]), equipped)):
                raise ValueError(f"游戏重新调整了{kind}槽，请关闭游戏的装备界面后重试。")
        return added

    def _crafting_changes(self, profile, crafting):
        selected = [(index, crafting[key]) for key, index in CRAFTING_FIELDS.values()
                    if crafting.get(key) is not None]
        if not selected:
            return []
        game = self.game
        array = game.pointer(profile + PROFESSION_LEVELS)
        if not array or game.pointer(array + 0x18) != 24:
            raise ValueError("当前主角的特性列表结构不符。")
        changes = []
        for index, level in selected:
            address = array + 0x20 + index * 4
            before = game.read(address, 4)
            after = struct.pack("<i", level)
            if before != after:
                changes.append((address, before, after))
        return changes

    def _ability_bag_changes(self, bag, equipped):
        if not bag:
            return []
        game = self.game
        array, size, version = struct.unpack("<QiI", game.read(bag + 0x10, 16))
        entries = game.array(array, "Q", size)
        seen = set(equipped) - {""}
        kept = []
        for entry in entries:
            key = game.string(entry)
            if key not in seen:
                kept.append(entry)
                seen.add(key)
        if len(kept) == size:
            return []
        layout = f"<{size}Q"
        return [
            (array + 0x20, struct.pack(layout, *entries), struct.pack(layout, *kept, *([0] * (size - len(kept))))),
            (bag + 0x18, struct.pack("<iI", size, version), struct.pack("<iI", len(kept), (version + 1) & 0xFFFFFFFF)),
        ]

    def _empty_string(self, root, profile, sections):
        game = self.game
        active = game.dictionary(game.pointer(root + ACTIVE_ROSTER))
        profiles = (game.pointer(officer + PROFILE) for _, officer in active.values()
                    if game.pointer(officer) == game.officer_class)
        for record in chain((profile,), profiles):
            if not record:
                continue
            for offset, _, _ in sections:
                for key in game.array(game.pointer(record + offset), "Q", limit=16):
                    if key and not game.string(key):
                        return key
        raise ValueError("未找到游戏使用的空装备槽占位符。")
