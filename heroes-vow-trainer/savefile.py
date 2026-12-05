"""Read and edit v1.1.1 character records in a local save."""

from dataclasses import dataclass
import os
from pathlib import Path
import struct
import tempfile


SAVE_DIR = Path.home() / "AppData/LocalLow/FreeWing/ThreeKingdom/SaveData"
VERSION = 202612040
I32 = struct.Struct("<i")

ATTRIBUTES = ("统率", "武力", "智略", "政略", "魅力", "意志")
SOULS = ("军魂", "武魂", "智魂")


class Cursor:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def skip(self, size):
        if self.pos + size > len(self.data):
            raise ValueError("存档不完整")
        self.pos += size

    def byte(self):
        self.skip(1)
        return self.data[self.pos - 1]

    def integer(self):
        self.skip(4)
        return I32.unpack_from(self.data, self.pos - 4)[0]

    def count(self, limit=100_000):
        count = self.integer()
        if not 0 <= count <= limit:
            raise ValueError(f"存档记录数异常（位置 {self.pos - 4}）")
        return count

    def string(self, read=False):
        size = 0
        for shift in range(0, 35, 7):
            byte = self.byte()
            size |= (byte & 127) << shift
            if byte < 128:
                start = self.pos
                self.skip(size)
                return self.data[start:self.pos].decode("utf-8") if read else None
        raise ValueError("存档字符串长度无效")

    def strings(self, count):
        for _ in range(count):
            self.string()

    def fixed_array(self, width):
        self.skip(self.count() * width)

    def tagged_array(self, width=0):
        for _ in range(self.count()):
            self.string()
            self.skip(width)

    def labeled_groups(self, width):
        for _ in range(self.count()):
            self.string()
            self.tagged_array(width)


@dataclass
class Officer:
    name: str
    identifier: str
    title: str
    fields: dict[str, int]


def officer_record(c, depth=0):
    """Walk the record to keep character offsets aligned across variable lists."""
    if depth > 8:
        raise ValueError("存档武将记录嵌套过深")
    surname, given, title, _, identifier, _, _ = [c.string(True) for _ in range(7)]
    fields = {}

    def group(names):
        for name in names:
            fields[name] = c.pos
            c.skip(4)

    c.skip(2 + 4)
    group(f"{stat}资质" for stat in ATTRIBUTES)
    c.skip(44 + 12)
    c.string()
    c.skip(28 + 1 + 8 + 6 + 4)
    c.fixed_array(8)
    for _ in range(2):
        c.string()
        c.skip(4)
    for _ in range(3):
        c.tagged_array(4)
    c.strings(2)
    c.skip(4 + 1 + 12)
    c.string()
    group(ATTRIBUTES)
    group(f"{soul}点" for soul in SOULS)
    group(f"{soul}重数" for soul in SOULS)
    c.skip((7 + 1 + 24) * 4)
    for _ in range(8):
        c.tagged_array()
    c.strings(30)
    c.skip(24)
    c.fixed_array(36)
    c.strings(6)
    for width in (4, 4, 0, 4):
        c.tagged_array(width)

    # Equipped cards and their optional second loadout.
    def loadout():
        c.tagged_array(54)
        c.tagged_array(54)
        c.skip(4 + 1 + 44)
        c.tagged_array()
        c.labeled_groups(54)
        c.tagged_array(4)
        c.skip(4)

    loadout()
    if c.byte():
        loadout()
    c.skip((11 + 3) * 4)
    group(f"{stat}经验" for stat in ATTRIBUTES)
    c.skip((24 + 7 + 1) * 4)
    c.fixed_array(4)
    c.skip((2 + 1 + 5) * 4)
    c.string()
    c.skip(8 + 4 + 7 + 1 + 44 + 1 + 8)
    c.string()
    c.skip(1 + 20 + 1 + 8 + 2 + 2 + 4)
    c.string()
    for _ in range(c.count()):
        officer_record(c, depth + 1)
    c.skip(8)
    c.fixed_array(20)
    c.skip(20)
    group(("忠诚",))
    c.skip(4)
    c.strings(3)
    c.skip(2 + 16)
    for _ in range(c.count()):
        c.skip(4)
        c.string()
        c.skip(5)
    c.skip(1)
    c.string()
    c.skip(4 + 1 + 28)
    c.fixed_array(12)
    c.skip(4 + 1 + 4 + 2)
    c.string()
    c.skip(9)
    group(("金钱",))
    for _ in range(13):
        c.tagged_array(10)
    c.skip(5)
    for _ in range(3):
        c.skip(1)
        c.string()
    c.skip(1)
    c.string()
    c.skip(1 + 1 + 4 + 8)
    c.strings(16)
    c.skip(12)
    c.strings(5)
    c.skip(14)
    return Officer(surname + given or identifier, identifier, title, fields)


def field_bounds(field):
    if field in ATTRIBUTES:
        return 0, 200
    if field.endswith("资质"):
        return 0, 255
    if field.endswith("重数"):
        return 0, 10
    if field == "忠诚":
        return 0, 100
    if field.endswith(("经验", "魂点")):
        return 0, 999_999
    return 0, 2_000_000_000


class SaveFile:
    def __init__(self, path):
        self.path = Path(path)
        with self.path.open("rb") as stream:
            self.data = bytearray(stream.read(96 * 1024 * 1024 + 1))
        if len(self.data) > 96 * 1024 * 1024:
            raise ValueError("存档超过 96 MiB")
        c = Cursor(self.data)
        version = c.integer()
        if version != VERSION:
            raise ValueError(f"当前支持 v1.1.1（存档格式 {VERSION}），所选格式为 {version}")
        self.slot = c.integer()
        c.string()
        c.skip(4)
        self.player_name = c.string(True)
        c.skip(4)
        self.preview_gold = c.pos
        c.skip(8)
        c.strings(5)
        c.skip(4)
        c.string()
        self.date = c.string(True)
        c.string()
        c.skip(4)
        for _ in range(c.count(1000)):
            c.strings(2)
            c.skip(12)
        c.skip(28)
        self.label_start = c.pos
        c.string()
        self.label_end = c.pos
        total = c.count(20_000)
        first = c.count(total)
        if not first:
            raise ValueError("没有找到武将记录")
        self.officers = [officer_record(c) for _ in range(total)]
        self.records_end = c.pos
        self.player = next((h for h in self.officers[:first] if h.identifier == "NWJ1"), None)
        if self.player is None:
            matches = [h for h in self.officers[:first] if h.name == self.player_name]
            if len(matches) == 1:
                self.player = matches[0]
        if self.player is None or not all(h.identifier for h in self.officers) or c.pos >= len(self.data):
            raise ValueError("存档的武将表未通过校验")
        self.changed = False

    def values(self, officer):
        return {field: I32.unpack_from(self.data, offset)[0] for field, offset in officer.fields.items()}

    def update(self, officer, values):
        original = self.values(officer)
        edits = {}
        for field, value in values.items():
            if value == original[field]:
                continue
            low, high = field_bounds(field)
            if not low <= value <= high:
                raise ValueError(f"{field}请输入 {low} 到 {high} 之间的整数")
            edits[field] = value
        for field, value in edits.items():
            I32.pack_into(self.data, officer.fields[field], value)
        if officer is self.player and "金钱" in edits:
            I32.pack_into(self.data, self.preview_gold, edits["金钱"])
        self.changed |= bool(edits)

    def export(self, folder=SAVE_DIR):
        """Publish a complete file into a free manual slot without replacing a save."""
        folder = Path(folder)
        output = bytearray(self.data)
        label = "修改器副本".encode("utf-8")
        output[self.label_start:self.label_end] = bytes([len(label)]) + label
        for slot in range(1, 51):
            target = folder / f"Save{slot}.dat"
            if target.exists():
                continue
            I32.pack_into(output, 4, slot)
            fd, temporary = tempfile.mkstemp(dir=folder, prefix=".heroes-vow-", suffix=".tmp")
            try:
                with os.fdopen(fd, "wb") as stream:
                    stream.write(output)
                    stream.flush()
                    os.fsync(stream.fileno())
                # A hard link publishes atomically and fails if the slot was taken.
                os.link(temporary, target)
                return target
            except FileExistsError:
                continue
            finally:
                Path(temporary).unlink(missing_ok=True)
        raise ValueError("前 50 个手动存档槽已满")
