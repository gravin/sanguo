"""Reversible changes to the running game's confession, proposal and wine rules."""

import struct

from live import OFFICER_MANAGER, WINE_RELATION_BONUS
from remote import DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, RemoteRoutine


CONVERSATIONS = 0x128
CONVERSATION_LINES = 0x48
LINE_CONDITIONS = 0x58
LINE_EVENTS = 0x68
GAME_EVENTS = 0x140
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
                    and game.pointer(event_slot) == event_table)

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

        if not same_tables():
            raise ValueError("游戏重新载入了对话，请重新连接。")
        game._commit_bytes(changes, same_tables)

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
