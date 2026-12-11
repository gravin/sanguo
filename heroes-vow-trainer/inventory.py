"""Current protagonist's inventory for the verified Steam build."""

from dataclasses import dataclass
import json
import struct

from live import OFFICER_MANAGER, PLAYER_STATE
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine


ITEM_CLASS = 0x5F9C720
ITEM_LIMIT = 2_147_483_647
BAGS = range(0x310, 0x378, 8)
TABLES = {
    "装备": ("Equipment", 0x40),
    "书籍": ("Book", 0x48),
    "消耗品": ("Drug", 0x50),
    "话题": ("Topic", 0x188),
}
CRAFT_MATERIALS = {"17", "18", "19", "20", "21", "22", "23"}
TRADE_GOODS = {str(kind) for kind in range(24, 33)} - {"27"}
ANIMAL_MATERIALS = {"XHP1002305", "XHP1005805", "XHP1005905", "XHP1007805", "XHP1005605"}
ITEM_CATEGORIES = ("全部", "送礼", "装备", "书籍", "经验书", "武器谱", "能力道具", "消耗品", "话题",
                   "打造图谱", "打造材料", "药材", "兽材", "商品")
DRUG_CATALOG = TABLES["消耗品"][1]
FORGE_PLAN_PREFIX = "FORGE"
FORGE_PLAN_TYPE = 16
GIFTS = {
    "金块", "玉", "瓷器", "大金块", "璧", "花", "脂粉", "梳子", "香囊", "玉镯", "洞悉之符",
}

# On this build, the game itself uses this item factory and managed List.Insert.
GET_ITEM_BAG = 0x3284780
CREATE_ITEM = 0x182D0B0
INSERT_ITEM = 0x42BAED0
INSERT_METADATA = 0x5FBA610

@dataclass(frozen=True)
class Item:
    identifier: str
    name: str
    kind: str
    level: int
    value: int
    description: str


def item_add_routine():
    """One fixed x64 routine: attach, resolve the bag, create, insert, detach."""
    blocks = [
        ("entry", "53 56 57 48 83 EC 30 48 89 CB FF 13 48 89 C1 48 85 C0", "failed"),
        ("attach", "FF 53 08 48 89 C6 48 85 C0", "failed"),
        ("bag", "48 8B 4B 30 48 8B 53 38 45 31 C0 FF 53 18 48 89 C7 48 85 C0", "detach_failed"),
        ("item", "48 8B 4B 38 8B 53 48 45 31 C0 45 31 C9 48 C7 44 24 20 00 00 00 00 "
                 "48 C7 44 24 28 00 00 00 00 FF 53 20 48 85 C0", "detach_failed"),
        ("insert", "48 89 F9 8B 57 18 49 89 C0 4C 8B 4B 40 FF 53 28 "
                   "48 89 F1 FF 53 10 31 C0 48 83 C4 30 5F 5E 5B C3", ""),
        ("detach_failed", "48 89 F1 FF 53 10", ""),
        ("failed", "B8 01 00 00 00 48 83 C4 30 5F 5E 5B C3", ""),
    ]
    offsets = {}
    commands = []
    size = 0
    for label, encoded, branch in blocks:
        code = bytes.fromhex(encoded)
        offsets[label] = size
        commands.append((code, branch))
        size += len(code) + (6 if branch else 0)
    routine = bytearray()
    for code, branch in commands:
        routine.extend(code)
        if branch:
            routine.extend(b"\x0f\x84" + struct.pack("<i", offsets[branch] - len(routine) - 6))
    return bytes(routine)


class Inventory:
    def __init__(self, game):
        self.game = game
        self.items = {}
        self.keys = {}
        self.owner = self.player()
        self.remote = RemoteRoutine(game)
        manager = game.static(OFFICER_MANAGER)
        directory = game.path.parent / "ThreeKingdom_Data/StreamingAssets/Json"
        drug_catalog = {}
        for kind, (table, offset) in TABLES.items():
            source = directory / f"{table}.json"
            if not source.is_file():
                continue
            active = game.dictionary(game.pointer(manager + offset))
            if table == "Drug":
                drug_catalog = active
            with source.open(encoding="utf-8-sig") as stream:
                rows = json.load(stream, strict=False)
            for row in rows:
                key, name = row.get("id"), row.get("name")
                if key not in active or not name or name.startswith(("*", "///")):
                    continue
                category = self._category(kind, row)
                self.items[key] = Item(
                    key, name, category,
                    int(row.get("level") or 0), int(row.get("value") or row.get("price") or 0),
                    row.get("description") or (row.get("aryEffectStr") or "").partition("@")[0],
                )
                self.keys[key] = offset
        for key, (_, entry) in drug_catalog.items():
            if not key.startswith(FORGE_PLAN_PREFIX) or game.integer(entry + 0x40) != FORGE_PLAN_TYPE:
                continue
            equipment = self.items.get(game.string(game.pointer(entry + 0x80)))
            if equipment and equipment.kind == "装备":
                self.items[key] = Item(key, f"{equipment.name}打造图谱", "打造图谱",
                                       game.integer(entry + 0x44), game.integer(entry + 0x8C),
                                       f"使用后解锁「{equipment.name}」的打造配方。")
                self.keys[key] = DRUG_CATALOG

    @staticmethod
    def _category(kind, row):
        if row["name"] in GIFTS:
            return "送礼"
        if kind != "消耗品":
            return kind
        drug_type = row.get("type")
        if drug_type in CRAFT_MATERIALS:
            return "打造材料"
        if drug_type == "27":
            return "药材"
        if drug_type in TRADE_GOODS:
            return "商品"
        if row["id"] in ANIMAL_MATERIALS:
            return "兽材"
        if drug_type == "15" and row.get("useWhenGet") == "1":
            return "经验书"
        if drug_type == "3" and row.get("useWhenGet") == "1":
            return "武器谱" if "武器熟练度" in (row.get("aryEffectStr") or "").partition("@")[0] else "能力道具"
        return kind

    def player(self):
        m = self.game
        state = m.static(PLAYER_STATE)
        identifier = m.string(m.pointer(state + 0x28))
        address = m.pointer(state + 0x30)
        if not identifier or not address or m.locate(identifier)[1] != address:
            raise ValueError("未找到当前主角，请在剧本中重新连接。")
        return identifier, address

    def stacks(self, owner=None):
        m = self.game
        owner = owner or self.player()
        item_class = m.pointer(m.base + ITEM_CLASS)
        stacks = {}
        for offset in BAGS:
            bag = m.pointer(owner[1] + offset)
            for index, pointer in enumerate(m.list(bag)):
                if not pointer or m.pointer(pointer) != item_class:
                    raise ValueError("主角背包结构已变化，请重新连接。")
                item = m.string(m.pointer(pointer + 0x10))
                count = m.integer(pointer + 0x18)
                stacks.setdefault(item, []).append((bag, index, pointer, count))
        return stacks

    def quantities(self):
        return {key: sum(stack[3] for stack in rows) for key, rows in self.stacks().items()}

    def add(self, identifier, quantity, *, owner=None):
        limit = 999 if owner is None else ITEM_LIMIT
        if identifier not in self.items or not 1 <= quantity <= limit:
            raise ValueError(f"请选择目录内物品，数量应为 1–{limit}。")
        m = self.game
        owner = owner or self.player()
        if self.player() != owner:
            raise ValueError("当前主角已变化，请重新连接。")
        old = self.stacks(owner).get(identifier, [])
        manager = m.static(OFFICER_MANAGER)
        key, _ = m.dictionary(m.pointer(manager + self.keys[identifier]))[identifier]
        if self.player() != owner:
            raise ValueError("当前主角已变化，请刷新后重试。")
        regular = next((stack for stack in old if m.read(stack[2] + 0x1C, 8) == bytes(8)), None)
        if regular:
            bag, index, address, count = regular
            if m.list(bag)[index:index + 1] != (address,) or m.string(m.pointer(address + 0x10)) != identifier:
                raise ValueError("物品堆叠已变化，请刷新后重试。")
            if not 0 < count <= ITEM_LIMIT - quantity:
                raise ValueError("这叠物品的数量已达到当前格式的上限。")
            m.commit(m.identity(owner[0]), [
                (address + 0x18, struct.pack("<i", count), struct.pack("<i", count + quantity)),
            ])
        else:
            self.insert(owner[1], key, quantity)
        new = self.stacks(owner).get(identifier, [])
        if sum(s[3] for s in new) != sum(s[3] for s in old) + quantity:
            raise ValueError("未能确认背包变化，请先刷新并核对数量。")
        return sum(s[3] for s in new)

    def finish_pending(self):
        return self.remote.finish_pending()

    def insert(self, officer, key, quantity):
        m = self.game
        metadata = m.pointer(m.base + INSERT_METADATA)
        if not metadata:
            raise ValueError("游戏还未初始化物品系统，请打开一次背包。")
        context = struct.pack(
            "<9Qi", *(m.base + rva for rva in (
                DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, GET_ITEM_BAG, CREATE_ITEM, INSERT_ITEM,
            )), officer, key, metadata, quantity,
        )
        if self.remote.execute(item_add_routine(), context):
            raise ValueError("游戏没有接受该物品，请刷新背包。")
