"""Restore the current protagonist's energy, mood and combat vitals."""

import struct

from live import PLAYER_STATE, PROFILE, STATIC_FIELDS
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine


PLAYER_POINTER = 0x30
CURRENT_ENERGY = 0x1A0
MAX_ENERGY = 0x3272210
CURRENT_MOOD = 0x19C
MAX_MOOD = 1000
DRUNK = 0x194
POISON = 0x198
ILLNESSES = 0x100  # Headache, fever, depression and wounds in the officer profile

DUEL_CONTROLLER = 0x5FD92D0
NPC_CONTROLLER = 0x602CB60
DUEL_UNITS = 0x48
DUEL_ACTIVE = 0x150
UNIT_OFFICER = 0x110
UNIT_COMBAT = 0x128
CURRENT_HP = 0x50
MAX_HP = 0x1DCFD90
DUEL_EFFECT_LISTS = (0xF8, 0x100, 0x108)
EFFECT_DEFINITION = 0x20
EFFECT_POSITIVE = 0x40

# Attach to IL2CPP, call the selected getter (this, false, null), and detach.
# Both getters return their integer result in eax. Zero indicates failure.
READ_LIMIT = bytes.fromhex(
    "53 56 57 48 83 EC 20 48 89 CB FF 13 48 85 C0 74 26 48 89 C1 "
    "FF 53 08 48 85 C0 74 1B 48 89 C6 48 8B 4B 20 31 D2 45 31 C0 FF 53 18 "
    "89 C7 48 89 F1 FF 53 10 89 F8 EB 02 31 C0 48 83 C4 20 5F 5E 5B C3"
)


class PlayerVitals:
    def __init__(self, game):
        self.game = game
        self.remote = RemoteRoutine(game)

    def _limit(self, method, target):
        game = self.game
        result = self.remote.execute(READ_LIMIT, struct.pack("<5Q", *(game.base + address for address in (
            DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, method,
        )), target))
        if not 0 < result <= 1_000_000:
            raise ValueError("未能读取主角的当前上限。")
        return result

    def _list_changes(self, changes, address, retain):
        game = self.game
        entries = game.list(address)
        kept = tuple(entry for entry in entries if retain(entry))
        if kept == entries:
            return
        array = game.pointer(address + 0x10)
        counts = game.read(address + 0x18, 8)
        size, version = struct.unpack("<iI", counts)
        if size != len(entries):
            raise ValueError("游戏中的状态列表正在变化。")
        if kept:
            changes.append((array + 0x20, struct.pack(f"<{len(kept)}Q", *entries[:len(kept)]),
                            struct.pack(f"<{len(kept)}Q", *kept)))
        changes.append((address + 0x18, counts, struct.pack("<iI", len(kept), (version + 1) & 0xFFFFFFFF)))
        removed = entries[len(kept):]
        changes.append((array + 0x20 + 8 * len(kept), struct.pack(f"<{len(removed)}Q", *removed),
                        bytes(8 * len(removed))))

    def _number_change(self, changes, address, value):
        before = self.game.read(address, 4)
        after = struct.pack("<i", value)
        if before != after:
            changes.append((address, before, after))

    def maintain(self, *, social=True, forge=False):
        game = self.game
        player_slot = game.static(PLAYER_STATE) + PLAYER_POINTER
        officer = game.pointer(player_slot)
        if not officer or game.pointer(officer) != game.officer_class:
            return
        profile = game.pointer(officer + PROFILE)
        if not profile or game.pointer(profile + 0x10) != officer or game.integer(profile + 0x30) != 2:
            return
        changes = []

        if social:
            self._list_changes(changes, game.pointer(profile + ILLNESSES),
                               lambda entry: game.integer(entry + 0x10) not in range(4))
            self._number_change(changes, officer + DRUNK, 0)
            self._number_change(changes, officer + POISON, 0)

        def same_player():
            return game.pointer(player_slot) == officer and game.pointer(officer + PROFILE) == profile

        if changes:
            if not same_player():
                return
            game._commit_bytes(changes, same_player)
        changes.clear()
        self._number_change(changes, officer + CURRENT_ENERGY, self._limit(MAX_ENERGY, officer))
        if forge:
            self._number_change(changes, officer + CURRENT_MOOD, MAX_MOOD)
        if changes and same_player():
            game._commit_bytes(changes, same_player)
        if social:
            self._maintain_combat(officer, same_player)

    def _maintain_combat(self, officer, same_player):
        game = self.game
        controller = game.pointer(game.base + DUEL_CONTROLLER)
        if controller < 0x10000:
            return
        state = game.pointer(controller + STATIC_FIELDS)
        if not state or game.read(state + DUEL_ACTIVE, 1) != b"\x01":
            return
        npc_class = game.pointer(game.base + NPC_CONTROLLER)
        roster = game.pointer(state + DUEL_UNITS)
        for unit in game.list(roster):
            if game.pointer(unit) == npc_class and game.pointer(unit + UNIT_OFFICER) == officer:
                break
        else:
            return
        combat = game.pointer(unit + UNIT_COMBAT)
        if not combat or game.integer(combat + CURRENT_HP) <= 0:
            return

        def same_combat():
            return (same_player() and game.read(state + DUEL_ACTIVE, 1) == b"\x01"
                    and game.pointer(state + DUEL_UNITS) == roster and unit in game.list(roster)
                    and game.pointer(unit + UNIT_COMBAT) == combat)

        def keep_effect(entry):
            definition = game.pointer(entry + EFFECT_DEFINITION)
            return not definition or game.read(definition + EFFECT_POSITIVE, 1) != b"\x00"

        changes = []
        for effects in DUEL_EFFECT_LISTS:
            self._list_changes(changes, game.pointer(combat + effects), keep_effect)
        if changes and same_combat():
            game._commit_bytes(changes, same_combat)
        changes.clear()
        if same_combat():
            self._number_change(changes, combat + CURRENT_HP, self._limit(MAX_HP, combat))
            if changes and same_combat():
                game._commit_bytes(changes, same_combat)
