"""Read a city's domestic work and run the game's v1.1.1 automatic staffing."""

import ctypes as C
from collections import Counter
from ctypes import wintypes as W
import struct

from inventory import (
    DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, allocate, exit_code, flush,
    protect, release, start, wait,
)
from live import CITY_PROFILE, PLAYER_STATE, PROFILE, close_handle, open_process


AUTO_STAFF_CITY = 0x1C952D0
MATCH_CITY_TROOPS = 0x1CA9870
SET_OFFICER_JOB = 0x323B610
CITY_OFFICERS = 0x110
OFFICER_WORK = 0x288
OFFICER_TASK = 0x290
DOMESTIC_JOBS = {
    1: "街区管理",
    2: "军政",
    3: "治安",
    4: "巡访",
    5: "探索",
    6: "城防（东）",
    7: "城防（南）",
    8: "城防（西）",
    9: "城防（北）",
}


def staffing_routine():
    """Attach, verify the selected city and lord, and call the game's staffing routine."""
    blocks = (
        ("enter", "53 56 48 83 EC 28 48 89 CB FF 13 48 85 C0", "84", "failed"),
        ("attach", "48 89 C1 FF 53 08 48 89 C6 48 85 C0", "84", "failed"),
        # Check the main character and faction again inside the game process.
        ("player", "48 8B 43 30 48 8B 53 38 48 39 50 28", "85", "changed"),
        ("active_officer", "48 8B 50 30 48 3B 53 48", "85", "changed"),
        ("player_profile", "48 8B 82 20 01 00 00 48 3B 43 50", "85", "changed"),
        ("player_faction", "48 8B 53 58 48 39 50 18", "85", "changed"),
        ("city", "48 8B 4B 20 48 8B 43 28 48 39 81 D8 00 00 00", "85", "changed"),
        ("owner", "48 8B 53 40 48 39 50 10", "85", "changed"),
        # City actions take a bool; the officer batch instead sets the military job.
        ("mode", "83 7B 60 02", "84", "batch"),
        ("apply", "8B 53 60 45 31 C0 FF 53 18", "", ""),
        ("done", "48 89 F1 FF 53 10 31 C0 48 83 C4 28 5E 5B C3", "", ""),
        ("batch", "C7 44 24 20 00 00 00 00", "", ""),
        ("next_officer", "8B 44 24 20 3B 43 64", "83", "done"),
        ("assign", "48 8B 4C C3 68 BA 02 00 00 00 45 31 C0 45 31 C9 FF 53 18 "
                   "FF 44 24 20 31 C0 85 C0", "84", "next_officer"),
        ("changed", "48 89 F1 FF 53 10 B8 02 00 00 00 48 83 C4 28 5E 5B C3", "", ""),
        ("failed", "B8 01 00 00 00 48 83 C4 28 5E 5B C3", "", ""),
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


class Domestic:
    def __init__(self, game):
        self.game = game
        self.pending = None

    def _owned_city(self, city):
        if not self.game.owns_city(city):
            raise ValueError("该城池已不在主角名下，或剧本已重新载入。请刷新内政。")
        return city.owner

    def assignments(self, city):
        owner = self._owned_city(city)
        game = self.game
        officers = []
        for officer in game.list(game.pointer(city.address + CITY_OFFICERS)):
            if not officer or game.pointer(officer) != game.officer_class:
                continue
            profile = game.pointer(officer + PROFILE)
            if (not profile or game.string(game.pointer(profile + 0x18)) != owner
                    or game.string(game.pointer(profile + 0x40)) != city.identifier):
                continue
            task = game.pointer(officer + OFFICER_TASK)
            work = game.pointer(officer + OFFICER_WORK)
            if not work:
                continue
            job = game.integer(work + 0x10)
            active = game.integer(work + 0x14) == 1
            away = task and game.integer(task + 0x10) != 100
            name = game.string(game.pointer(officer + 0x38))
            officers.append((name, job, "另有任务" if away else "执行中" if active and job
                             else "已安排" if job else "待分配"))
        return sorted(officers, key=lambda officer: (officer[1] == 0, officer[1], officer[0]))

    def auto_staff(self, city):
        self._run_city_action(city, AUTO_STAFF_CITY, 1)

    def _military_candidates(self, city):
        self._owned_city(city)
        game = self.game
        candidates = []
        for officer in game.list(game.pointer(city.address + CITY_OFFICERS)):
            if not officer or game.pointer(officer) != game.officer_class:
                continue
            profile = game.pointer(officer + PROFILE)
            task = game.pointer(officer + OFFICER_TASK)
            work = game.pointer(officer + OFFICER_WORK)
            if (not profile or not work or not task or game.integer(task + 0x10) != 100
                    or game.string(game.pointer(officer + 0x30)) == city.owner
                    or game.string(game.pointer(profile + 0x18)) != city.owner
                    or game.string(game.pointer(profile + 0x40)) != city.identifier
                    or game.read(officer + 0x1F8, 1) != b"\x00"):
                continue
            job = game.integer(work + 0x10)
            active = game.integer(work + 0x14) == 1
            attributes = game.array(game.pointer(profile + 0x48), "i", limit=6)
            skills = game.array(game.pointer(profile + 0x70), "i", limit=64)
            score = attributes[0] + attributes[4] + 12 * skills[10] + 10 * skills[11]
            candidates.append((officer, job, active, score))
        return candidates

    def _supplement_military(self, city):
        troops = self.game.city_troops(city)
        needed = sum(troop.needs_training for troop in troops)
        candidates = self._military_candidates(city)
        assigned = sum(job == 2 and active for _, job, active, _ in candidates)
        available = [candidate for candidate in candidates if candidate[1:3] != (2, True)]
        counts = Counter(job for _, job, active, _ in available if active and job)
        chosen = []
        for _ in range(min(max(0, needed - assigned), len(available))):
            candidate = min(available, key=lambda item: (
                item[1] not in (0, 2) and item[2],
                counts[item[1]] <= 1 if item[1] and item[2] else False,
                -item[3],
            ))
            available.remove(candidate)
            officer, job, active, _ = candidate
            if active and job:
                counts[job] -= 1
            chosen.append(officer)
        if chosen:
            self._run_city_action(city, SET_OFFICER_JOB, 2, chosen)
        else:
            self._match_military(city)

    def _match_military(self, city):
        troops = self.game.city_troops(city)
        needed = sum(troop.needs_training for troop in troops)
        assigned = sum(job == 2 and active for _, job, active, _ in self._military_candidates(city))
        self.game.enable_city_training(city, release_manual_units=assigned >= needed)
        self._run_city_action(city, MATCH_CITY_TROOPS, 0)

    def _run_city_action(self, city, action, mode, officers=()):
        if self.pending:
            raise ValueError("游戏还在分配内政，请等操作结束。")
        player = self._owned_city(city)
        game = self.game
        state = game.static(PLAYER_STATE)
        _, officer, profile = game.locate(player)
        player_key = game.pointer(state + 0x28)
        faction_key = game.pointer(profile + 0x18)
        owner_key = game.pointer(city.profile + 0x10)
        if any(game.string(key) != player for key in (player_key, faction_key, owner_key)):
            raise ValueError("主角或城市归属已变化，请刷新内政。")
        context = struct.pack(
            f"<12QII{len(officers)}Q",
            *(game.base + rva for rva in (DOMAIN_GET, THREAD_ATTACH, THREAD_DETACH, action)),
            city.address, city.profile, state, player_key, owner_key, officer, profile, faction_key,
            mode, len(officers), *officers,
        )
        handle = open_process(0x043A, False, game.pid)
        if not handle:
            raise C.WinError(C.get_last_error())
        code_page = data_page = thread = None
        try:
            routine = staffing_routine()
            code_page = allocate(handle, None, len(routine), 0x3000, 0x04)
            data_page = allocate(handle, None, len(context), 0x3000, 0x04)
            if not code_page or not data_page:
                raise C.WinError(C.get_last_error())
            game.write(code_page, routine)
            game.write(data_page, context)
            previous = W.DWORD()
            if not protect(handle, code_page, len(routine), 0x20, C.byref(previous)):
                raise C.WinError(C.get_last_error())
            if not flush(handle, code_page, len(routine)):
                raise C.WinError(C.get_last_error())
            self._owned_city(city)
            thread = start(handle, None, 0, code_page, data_page, 0, None)
            if not thread:
                raise C.WinError(C.get_last_error())
            self.pending = (handle, thread, code_page, data_page, city, mode)
        finally:
            if self.pending is None:
                self._release(handle, thread, code_page, data_page)

    @staticmethod
    def _release(handle, thread, code_page, data_page):
        if thread:
            close_handle(thread)
        if code_page:
            release(handle, code_page, 0, 0x8000)
        if data_page:
            release(handle, data_page, 0, 0x8000)
        close_handle(handle)

    def finish_pending(self):
        if self.pending is None:
            return False
        handle, thread, code_page, data_page, city, mode = self.pending
        state = wait(thread, 0)
        if state == 0x102:
            return False
        if state != 0:
            raise C.WinError(C.get_last_error())
        try:
            result = W.DWORD()
            if not exit_code(thread, C.byref(result)):
                raise C.WinError(C.get_last_error())
            if result.value == 2:
                raise ValueError("主角或城池归属已变化，游戏没有执行自动分配。")
            if result.value:
                raise ValueError(f"游戏未完成自动分配（{result.value}），请刷新并核对当前分工。")
        finally:
            self.pending = None
            self._release(handle, thread, code_page, data_page)
        if mode == 1:
            self._supplement_military(city)
        elif mode == 2:
            self._match_military(city)
        return mode == 0
