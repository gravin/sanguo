"""Equipment recipes and the crafting-only power override for the verified build."""

import ctypes as C
from ctypes import wintypes as W
import struct

from inventory import ITEM_LIMIT
from live import LOADOUTS, OFFICER_MANAGER, PLAYER_STATE
from remote import allocate, flush, protect, release


MAX_CRAFT_POWER = 600  # 300 base attribute × level 6 ÷ 3
FORGE_CLASS = 0x5FE4AC0
POWER_CLAMP = 0x110BF97
ORIGINAL_CLAMP = bytes.fromhex("83 BB 10 01 00 00 0A")
SOUL_ROLL = 0x10F6A21
ORIGINAL_ROLL = bytes.fromhex("41 81 FF 96 00 00 00")
AFTER_SOUL_ROLL = 0x10F7898
WRITE_BARRIER = 0x2A2120
EQUIPMENT_SOUL_TYPES = {"0": "1", "1": "2", "4": "3"}
PAGE = 0x1000


def recipes(inventory):
    result = {}
    for row in inventory.game._installed_rows("Equipment"):
        if row.get("id") not in inventory.items or row.get("forgeUnlockType") not in {"1", "2"}:
            continue
        materials = {}
        for part in filter(None, row.get("material", "").split(";")):
            key, quantity = part.split("/")
            materials[key] = materials.get(key, 0) + int(quantity)
        if materials and materials.keys() <= inventory.items.keys():
            result[row["id"]] = materials
    return result


def add_materials(inventory, materials, copies):
    if type(copies) is not int or not 1 <= copies <= ITEM_LIMIT // max(materials.values()):
        raise ValueError("打造份数超出可添加的数量范围。")
    inventory.finish_pending()
    owner = inventory.player()
    stacks = inventory.stacks(owner)
    batch = {key: per_copy * copies for key, per_copy in materials.items()}
    for key, amount in batch.items():
        if sum(stack[3] for stack in stacks.get(key, ())) > ITEM_LIMIT - amount:
            raise ValueError(f"「{inventory.items[key].name}」的总数量将超出上限。")
    done = []
    try:
        for key, amount in batch.items():
            inventory.add(key, amount, owner=owner)
            done.append(inventory.items[key].name)
    except (OSError, ValueError) as error:
        if done:
            raise ValueError(f"本次已添加：{'、'.join(done)}。其余材料请核对背包。\n{error}") from error
        raise
    return sum(batch.values())


def _jump(address, target):
    return b"\xe9" + struct.pack("<i", target - address - 5)


def _power_routine(code_address, player_slot, forge_class, resume):
    # Record the ordinary result and substitute 600 only for the selected
    # protagonist. Preserve the registers and leave the original CMP flags.
    data = code_address + PAGE
    code = bytearray.fromhex("50 41 52 49 BA") + struct.pack("<Q", data)  # push rax; push r10; mov r10,data
    code += bytes.fromhex("41 80 3A 00")  # cmp byte ptr [r10],0
    skips = []

    def skip(opcode):
        code.append(opcode)
        skips.append(len(code))
        code.append(0)

    skip(0x74)
    code += bytes.fromhex("48 A1") + struct.pack("<Q", player_slot)  # mov rax,[player slot]
    code += bytes.fromhex("48 85 C0")
    skip(0x74)
    code += bytes.fromhex("49 BA") + struct.pack("<Q", forge_class)
    code += bytes.fromhex("4D 8B 12 4D 8B 92 B8 00 00 00 49 3B 02")  # compare selected hero
    skip(0x75)
    code += bytes.fromhex("49 BA") + struct.pack("<Q", data)
    code += bytes.fromhex("8B 83 10 01 00 00 41 89 42 10 49 89 5A 08")  # save original power and UI
    code += bytes.fromhex("C7 83 10 01 00 00") + struct.pack("<i", MAX_CRAFT_POWER)
    for offset in skips:
        code[offset] = len(code) - offset - 1
    code += bytes.fromhex("41 5A 58") + ORIGINAL_CLAMP
    code += _jump(code_address + len(code), resume)
    return bytes(code)


def _soul_routine(code_address, player_slot, forge_class, resume, skip_roll, write_barrier):
    data = code_address + PAGE
    # r14 holds the new piece of equipment. The selector holds the live
    # catalog string and the base recipe object that the player selected.
    code = bytearray.fromhex("50 41 52 41 53 49 BB") + struct.pack("<Q", data)
    code += bytes.fromhex("4D 8B 13 4D 85 D2")  # mov r10,[r11]; test r10,r10
    skips = []

    def skip(opcode):
        code.append(opcode)
        skips.append(len(code))
        code.append(0)

    skip(0x74)
    code += bytes.fromhex("48 A1") + struct.pack("<Q", player_slot)
    code += bytes.fromhex("48 85 C0")
    skip(0x74)
    code += bytes.fromhex("49 BB") + struct.pack("<Q", forge_class)
    code += bytes.fromhex("4D 8B 1B 4D 8B 9B B8 00 00 00 49 39 03")  # compare builder
    skip(0x75)
    code += bytes.fromhex("48 A1") + struct.pack("<Q", data + 8)
    code += bytes.fromhex("49 39 43 10")  # compare recipe object
    skip(0x75)
    code += bytes.fromhex("51 52 41 50 48 83 EC 20")  # preserve volatile registers used by the write barrier
    code += bytes.fromhex("4D 89 56 78 49 8D 4E 78 4C 89 D2 48 B8") + struct.pack("<Q", write_barrier)
    code += bytes.fromhex("FF D0 48 83 C4 20 41 58 5A 59 41 5B 41 5A 58")
    code += _jump(code_address + len(code), skip_roll)
    for offset in skips:
        code[offset] = len(code) - offset - 1
    code += bytes.fromhex("41 5B 41 5A 58") + ORIGINAL_ROLL
    code += _jump(code_address + len(code), resume)
    return bytes(code)


class _ForgePatch:
    def __init__(self, game):
        self.game = game
        self.page = None

    def _install(self, build_routine):
        game = self.game
        site = game.base + self.site_rva
        if game.read(site, len(self.original)) != self.original:
            raise ValueError("游戏的制造计算已被其他修改器改动。")
        player_slot = game.static(PLAYER_STATE) + 0x30
        # A relative jump needs an executable allocation within ±2 GiB.
        for step in range(1, 128):
            hint = (site & ~0xFFFF) + step * 0x1000000
            page = allocate(game.handle, hint, PAGE * 2, 0x3000, 0x04)
            if page:
                break
        else:
            raise ValueError("无法为制造选项分配游戏内存。")
        installed = False
        try:
            code = build_routine(page, player_slot, game.base + FORGE_CLASS, site + len(self.original))
            game.write(page, code)
            previous = W.DWORD()
            if not protect(game.handle, page, PAGE, 0x20, C.byref(previous)):
                raise C.WinError(C.get_last_error())
            if not flush(game.handle, page, len(code)):
                raise C.WinError(C.get_last_error())
            self.page = page
            self.patch = _jump(site, page) + b"\x90\x90"
            self._replace(self.original, self.patch)
            installed = True
        finally:
            if not installed and game.read(site, len(self.original)) == self.original:
                release(game.handle, page, 0, 0x8000)
                self.page = None

    def _replace(self, before, after):
        game = self.game
        site = game.base + self.site_rva
        if game.read(site, len(before)) != before:
            raise ValueError("游戏的制造计算已变化，请重新连接。")
        previous = W.DWORD()
        if not protect(game.handle, site, len(before), 0x40, C.byref(previous)):
            raise C.WinError(C.get_last_error())
        try:
            game.write(site, after)
            if not flush(game.handle, site, len(after)):
                raise C.WinError(C.get_last_error())
        finally:
            if not protect(game.handle, site, len(before), previous.value, C.byref(W.DWORD())):
                raise C.WinError(C.get_last_error())

    def _uninstall(self):
        self._replace(self.patch, self.original)
        # Keep the page until game exit in case a thread is returning from it.
        self.page = None


class ForgePower(_ForgePatch):
    site_rva = POWER_CLAMP
    original = ORIGINAL_CLAMP

    def __init__(self, game):
        super().__init__(game)
        self.enabled = False

    def set_enabled(self, enabled):
        if enabled == self.enabled:
            return
        game = self.game
        if enabled:
            if self.page is None:
                self._install(_power_routine)
            game.write(self.page + PAGE, b"\x01")
        else:
            game.write(self.page + PAGE, b"\x00")
            self._restore_power()
        self.enabled = enabled

    def _restore_power(self):
        game = self.game
        ui, power = struct.unpack("<Qi", game.read(self.page + PAGE + 8, 12))
        if not ui:
            return
        static = game.static(FORGE_CLASS)
        if (game.pointer(static + 0x20) == ui
                and game.pointer(static) == game.pointer(game.static(PLAYER_STATE) + 0x30)
                and game.integer(ui + 0x110) == MAX_CRAFT_POWER):
            game.write(ui + 0x110, struct.pack("<i", max(10, power)))
        game.write(self.page + PAGE + 8, bytes(12))

    def close(self):
        if self.page is not None and self.game.is_running():
            self.set_enabled(False)
            self._uninstall()


class ForgeSoul(_ForgePatch):
    site_rva = SOUL_ROLL
    original = ORIGINAL_ROLL

    def __init__(self, game):
        super().__init__(game)
        catalog = game.dictionary(game.pointer(game.static(OFFICER_MANAGER) + LOADOUTS["武魂"][1]))
        self.souls = [
            (row["name"], row["id"], row["useType"], game.integer(catalog[row["id"]][1] + 0x60))
            for row in game._installed_rows("HeroBattleSoul")
            if row.get("useType") in EQUIPMENT_SOUL_TYPES.values() and row["id"] in catalog
        ]

    def options(self, equipment):
        soul_type = EQUIPMENT_SOUL_TYPES.get(str(self.game.integer(equipment + 0x40)))
        subtype = self.game.integer(equipment + 0x58)
        return {name: identifier for name, identifier, category, required_subtype in self.souls
                if category == soul_type and required_subtype in (0, subtype)}

    def equipment(self, identifier):
        game = self.game
        catalog = game.pointer(game.static(OFFICER_MANAGER) + 0x40)
        entry = game.dictionary(catalog, keys={identifier}).get(identifier)
        if not entry:
            raise ValueError("当前剧本没有载入所选装备。")
        return entry[1]

    def _build(self, page, player_slot, forge_class, resume):
        return _soul_routine(page, player_slot, forge_class, resume,
                             self.game.base + AFTER_SOUL_ROLL, self.game.base + WRITE_BARRIER)

    def select(self, equipment, identifier):
        if identifier not in self.options(equipment).values():
            raise ValueError("所选装备无法附带这个武魂。")
        game = self.game
        catalog = game.pointer(game.static(OFFICER_MANAGER) + LOADOUTS["武魂"][1])
        entry = game.dictionary(catalog, keys={identifier}).get(identifier)
        if not entry:
            raise ValueError("当前剧本没有载入所选武魂。")
        key = game.pointer(entry[1] + 0x10)
        if game.string(key) != identifier:
            raise ValueError("所选武魂的游戏数据已变化。")
        if self.page is None:
            self._install(self._build)
        self.clear()
        game.write(self.page + PAGE + 8, struct.pack("<Q", equipment))
        game.write(self.page + PAGE, struct.pack("<Q", key))

    def clear(self):
        if self.page is not None and self.game.is_running():
            self.game.write(self.page + PAGE, bytes(8))

    def close(self):
        if self.page is not None and self.game.is_running():
            self.clear()
            self._uninstall()
