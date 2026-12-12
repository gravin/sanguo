"""Reversible changes to the running game's confession, proposal, oath and wine rules."""

import ctypes as C
from ctypes import wintypes as W
import struct

from live import OFFICER_MANAGER, WINE_RELATION_BONUS
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine, protect


CONVERSATIONS = 0x128
CONVERSATION_LINES = 0x48
LINE_CONDITIONS = 0x58
LINE_EVENTS = 0x68
GAME_EVENTS = 0x140
INTERACTION_OPTIONS = 0x130
OPTION_CONDITIONS = 0x68
OPTION_REQUIREMENTS = 0x70
OPTION_INTEREST = 0xB8
OPTION_EVENTS = 0xC0
OATH_OPTIONS = {"1013605": "1915905", "1000919": "1866319"}
# RelationUp option 59 is unused and points to the dispatcher's default case.
# Redirect it to the ordinary oath code after the prisoner and relation-level checks.
# The native check for an existing oath and the reciprocal writes still run.
OATH_DISPATCH = 0x33C5B60 + 59 * 4
OATH_DEFAULT = struct.pack("<I", 0x33B26F4)
OATH_COMPLETE = struct.pack("<I", 0x33B2235)
OATH_PROPOSAL_EVENT = struct.pack("<ii", 4, 0)
OATH_COMPLETE_EVENT = struct.pack("<ii", 200, 59)
LIST_ITEMS = 0x10
LIST_SIZE = 0x18
ARRAY_START = 0x20
STRING_LIST_ADD = 0x37ECB0
STRING_LIST_ADD_METADATA = 0x5FEE938
WINE_DETECTION = (
    "15/50/1/1001408", "2/NPC关系等级/</5/0//0/0/0/", "4/恋人/0/0/0//1", "4/情人/0/0/0//1",
)
SLEEPING_WINE_ONLY = "5/选择消耗品的名称/=/蒙汗酒"
WINE_EVENTS = (
    ("10000405", 0, ("1133008",), 0),               # Let existing incident records pass the invitation stage
    ("10062505", 0, ("1208908",), 0),               # Immediate relationship penalty
    ("10062505", 1, ("1132108", "1132508"), 0),   # Incident records that affect future invitations
    ("10013608", 0, ("1210808",), 0),               # Relationship penalty in the follow-up
    ("10013708", 0, ("1215608", "1215708", "1215808"), 2),  # Keep mood and replace the energy cost
    ("10062805", 8, ("1224908", "1225008"), 2),     # Keep mood and replace the energy cost
)
WINE_ENERGY_EVENTS = {"1215708", "1225008"}
# Event type, effect, value type, value. The current dialogue partner is implicit.
WINE_ENERGY_COST = struct.pack("<4i", 0, 0, 0, -100)
WINE_RELATION_REWARD = struct.pack("<4i", 1, 21, 0, WINE_RELATION_BONUS)

# Attach to IL2CPP and grow the condition list with List<string>.Add. Restore its
# original count before detaching so the reserved condition remains inactive.
APPEND_CONDITION = bytes.fromhex(
    "53 56 48 83 EC 28 48 89 CB FF 13 48 89 C1 48 85 C0 74 34 "
    "FF 53 08 48 85 C0 74 2C 48 89 C6 48 8B 4B 20 48 8B 53 28 4C 8B 43 30 FF 53 18 "
    "48 8B 4B 20 C7 41 18 04 00 00 00 "
    "48 89 F1 FF 53 10 31 C0 48 83 C4 28 5E 5B C3 "
    "B8 01 00 00 00 48 83 C4 28 5E 5B C3"
)


class SocialRules:
    def __init__(self, game):
        self.game = game
        self.remote = RemoteRoutine(game)

    def set_enabled(self, enabled):
        self.remote.finish_pending()
        game = self.game
        formula_slot, formulas, changes = game.relationship_chance_changes(enabled)
        manager = game.static(OFFICER_MANAGER)
        option_slot = manager + INTERACTION_OPTIONS
        option_table = game.pointer(option_slot)
        conversation_slot = manager + CONVERSATIONS
        conversation_table = game.pointer(conversation_slot)
        conversations = game.dictionary(conversation_table)
        event_slot = manager + GAME_EVENTS
        event_table = game.pointer(event_slot)
        rewards = game.dictionary(event_table, keys=WINE_ENERGY_EVENTS, limit=200000)
        if rewards.keys() != WINE_ENERGY_EVENTS:
            raise ValueError("当前版本的饮酒关系奖励结构不符。")
        for _, reward in rewards.values():
            address = reward + 0x30
            current = game.read(address, len(WINE_ENERGY_COST))
            if current not in (WINE_ENERGY_COST, WINE_RELATION_REWARD):
                raise ValueError("当前版本的饮酒关系奖励结构不符。")
            desired = WINE_RELATION_REWARD if enabled else WINE_ENERGY_COST
            if current != desired:
                changes.append((address, current, desired))

        def line(group, index):
            if group not in conversations:
                raise ValueError("当前游戏尚未加载迷情酒对话。")
            group_lines = game.list(game.pointer(conversations[group][1] + CONVERSATION_LINES))
            if index >= len(group_lines):
                raise ValueError("当前版本的迷情酒对话结构不符。")
            return group_lines[index]

        def same_tables():
            return (game.pointer(formula_slot) == formulas and game.pointer(conversation_slot) == conversation_table
                    and game.pointer(event_slot) == event_table and game.pointer(option_slot) == option_table)

        for group, index, expected, enabled_count in WINE_EVENTS:
            events = game.pointer(line(group, index) + LINE_EVENTS)
            array = game.pointer(events + LIST_ITEMS)
            current = game.integer(events + LIST_SIZE)
            stored = tuple(map(game.string, game.array(array, "Q", len(expected))))
            valid_counts = {len(expected), enabled_count}
            if WINE_ENERGY_EVENTS.intersection(expected):
                valid_counts.add(1)  # The previous trainer skipped the energy-cost event.
            if stored != expected or current not in valid_counts:
                raise ValueError("当前版本的迷情酒事件结构不符。")
            desired = enabled_count if enabled else len(expected)
            if current != desired:
                changes.append((events + LIST_SIZE, struct.pack("<i", current), struct.pack("<i", desired)))

        detection = game.pointer(line("10014008", 81) + LINE_CONDITIONS)
        sleeping_wine = game.list(game.pointer(line("10002205", 1) + LINE_CONDITIONS))
        if len(sleeping_wine) != 1 or game.string(sleeping_wine[0]) != SLEEPING_WINE_ONLY:
            raise ValueError("当前版本的酒类识破条件不符。")
        original_count = len(WINE_DETECTION)
        restricted_count = original_count + 1
        current_conditions = tuple(map(game.string, game.list(detection)))
        if current_conditions not in (WINE_DETECTION, (*WINE_DETECTION, SLEEPING_WINE_ONLY)):
            raise ValueError("当前版本的酒类识破条件不符。")

        if enabled and len(current_conditions) == original_count:
            array = game.pointer(detection + LIST_ITEMS)
            if game.pointer(array + 0x18) < restricted_count:
                self._add_condition(detection, sleeping_wine[0])
                array = game.pointer(detection + LIST_ITEMS)
            if (game.pointer(array + 0x18) < restricted_count
                    or game.pointer(array + ARRAY_START + original_count * 8) != sleeping_wine[0]):
                raise ValueError("未能确认迷情酒识破条件已写入。")
            changes.append((detection + LIST_SIZE, struct.pack("<i", original_count),
                            struct.pack("<i", restricted_count)))
        elif not enabled and len(current_conditions) == restricted_count:
            changes.append((detection + LIST_SIZE, struct.pack("<i", restricted_count),
                            struct.pack("<i", original_count)))

        oath_changes, dispatch = self._oath_changes(option_table, event_table, enabled)
        changes.extend(oath_changes)
        if dispatch:
            changes.insert(0 if enabled else len(changes), dispatch)
        if not same_tables():
            raise ValueError("游戏重新载入了对话，请重新连接。")
        if dispatch:
            previous = W.DWORD()
            address = dispatch[0]
            if not protect(game.handle, address, 4, 0x40, C.byref(previous)):
                raise C.WinError(C.get_last_error())
            try:
                game._commit_bytes(changes, same_tables)
            finally:
                if not protect(game.handle, address, 4, previous.value, C.byref(W.DWORD())):
                    raise C.WinError(C.get_last_error())
        else:
            game._commit_bytes(changes, same_tables)

    def _oath_changes(self, option_table, event_table, enabled):
        game = self.game
        options = game.dictionary(option_table, keys=OATH_OPTIONS.keys())
        events = game.dictionary(event_table, keys=set(OATH_OPTIONS.values()), limit=200000)
        defaults = {row["optionID"]: row for row in game._installed_rows("InteractOption")
                    if row.get("optionID") in OATH_OPTIONS}
        changes = []

        def replace(address, original, modified):
            current = game.read(address, len(original))
            if current not in (original, modified):
                raise ValueError("当前版本的结义规则结构不符。")
            desired = modified if enabled else original
            if current != desired:
                changes.append((address, current, desired))

        if options.keys() != OATH_OPTIONS.keys() or events.keys() != set(OATH_OPTIONS.values()):
            raise ValueError("游戏尚未载入结义选项。")
        for option_id, event_id in OATH_OPTIONS.items():
            option = options[option_id][1]
            if tuple(map(game.string, game.list(game.pointer(option + OPTION_EVENTS)))) != (event_id,):
                raise ValueError("当前版本的结义选项事件不符。")
            event = events[event_id][1]
            replace(event + 0x30, OATH_PROPOSAL_EVENT, OATH_COMPLETE_EVENT)
            replace(option + OPTION_INTEREST, struct.pack("<i", 3), bytes(4))

            conditions = game.pointer(option + OPTION_CONDITIONS)
            array = game.pointer(conditions + LIST_ITEMS)
            original = defaults[option_id]["condition"].split(";")
            # Keep the officer, not-already-sworn and first/renewed-oath tests.
            if (len(original) != 12 or not original[0].startswith("3/NPC类型/=/文武官/")
                    or original[5] != "4/义兄弟/0/0/0//1" or "NPC被主角断义次数" not in original[10]):
                raise ValueError("当前版本的结义前置条件不符。")
            modified = original.copy()
            modified[1], modified[5] = modified[5], modified[1]
            modified[2], modified[10] = modified[10], modified[2]
            pointers = game.array(array, "Q", len(original))
            stored = list(map(game.string, pointers))
            if stored not in (original, modified):
                raise ValueError("当前版本的结义前置条件不符。")
            addresses = dict(zip(stored, pointers))
            for index in (1, 2, 5, 10):
                replace(array + ARRAY_START + index * 8, struct.pack("<Q", addresses[original[index]]),
                        struct.pack("<Q", addresses[modified[index]]))
            replace(conditions + LIST_SIZE, struct.pack("<i", len(original)), struct.pack("<i", 3))

            requirements = game.pointer(option + OPTION_REQUIREMENTS)
            requirement_array = game.pointer(requirements + LIST_ITEMS)
            expected = defaults[option_id]["condition2"].split(";")
            if list(map(game.string, game.array(requirement_array, "Q", len(expected)))) != expected:
                raise ValueError("当前版本的结义可用条件不符。")
            replace(requirements + LIST_SIZE, struct.pack("<i", len(expected)), bytes(4))

        replace(game.base + OATH_DISPATCH, OATH_DEFAULT, OATH_COMPLETE)
        dispatch = changes.pop() if changes and changes[-1][0] == game.base + OATH_DISPATCH else None
        return changes, dispatch

    def _add_condition(self, conditions, value):
        game = self.game
        metadata = game.pointer(game.base + STRING_LIST_ADD_METADATA)
        if not metadata:
            raise ValueError("游戏还未初始化对话条件。")
        context = struct.pack("<7Q", *(game.base + address for address in (
            DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, STRING_LIST_ADD,
        )), conditions, value, metadata)
        if self.remote.execute(APPEND_CONDITION, context):
            raise ValueError("游戏没有接受新的酒类识破条件。")
