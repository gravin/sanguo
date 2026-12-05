from __future__ import annotations

import argparse
import ctypes
import io
import struct
from collections import defaultdict
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
MANAGER_GLOBAL_RVA = 0x2E65AF8
OFFICER_TABLE_OFFSET = 0x21BDD8
OFFICER_CAPACITY = 0x1450

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
kernel32.ReadProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    wintypes.LPVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.ReadProcessMemory.restype = wintypes.BOOL


def read_exact(handle: int, address: int, length: int) -> bytes:
    buffer = ctypes.create_string_buffer(length)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, length, ctypes.byref(got)
    ) or got.value != length:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def extract_name(data: bytes) -> str:
    encoded = data[0x398:0x3D0]
    text = encoded.decode("utf-16le", errors="ignore").split("\0", 1)[0]
    return "".join(character for character in text if "\u3400" <= character <= "\u9fff")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("--ids", nargs="*", type=int, default=[147, 656, 952, 987])
    parser.add_argument("--size", type=lambda value: int(value, 0), default=0x3D0)
    parser.add_argument("--all-csv", action="store_true")
    parser.add_argument("--match-wiki", action="store_true")
    args = parser.parse_args()

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        manager = struct.unpack(
            "<Q", read_exact(handle, args.module_base + MANAGER_GLOBAL_RVA, 8)
        )[0]
        table = read_exact(handle, manager + OFFICER_TABLE_OFFSET, OFFICER_CAPACITY * 8)
        if args.match_wiki:
            import pandas as pd
            import requests

            url = (
                "https://wikiwiki.jp/sangokushi8r/"
                "%E3%82%BD%E3%83%BC%E3%83%88%E5%AF%BE%E5%BF%9C%E7%89%88"
            )
            html = requests.get(
                url, headers={"User-Agent": "Mozilla/5.0"}, timeout=30
            ).text
            frame = pd.read_html(io.StringIO(html))[0]
            by_stats: dict[tuple[int, ...], list[str]] = defaultdict(list)
            for _, row in frame.iterrows():
                key = tuple(int(row[column]) for column in ("統率", "武力", "知力", "政治", "魅力"))
                by_stats[key].append(str(row["名前"]))

            total = unique = ambiguous = missing = 0
            samples = []
            for officer_id in range(1, OFFICER_CAPACITY):
                pointer = struct.unpack_from("<Q", table, officer_id * 8)[0]
                if not pointer:
                    continue
                data = read_exact(handle, pointer, 0xF0)
                if struct.unpack_from("<H", data, 8)[0] != officer_id:
                    continue
                total += 1
                key = tuple(data[0x39:0x3E])
                names = by_stats.get(key, [])
                if len(names) == 1:
                    unique += 1
                    if officer_id in args.ids:
                        samples.append((officer_id, key, names))
                elif names:
                    ambiguous += 1
                    if officer_id in args.ids:
                        samples.append((officer_id, key, names))
                else:
                    missing += 1
            print(
                f"MATCH total={total} unique={unique} ambiguous={ambiguous} "
                f"missing={missing} wiki={len(frame)}"
            )
            for sample in samples:
                print(sample)
            return
        if args.all_csv:
            print("id,name,pointer,status,leadership,martial,intelligence,politics,charisma,loyalty,force,force_ruler")
            for officer_id in range(1, OFFICER_CAPACITY):
                pointer = struct.unpack_from("<Q", table, officer_id * 8)[0]
                if not pointer:
                    continue
                data = read_exact(handle, pointer, 0x3D0)
                if struct.unpack_from("<H", data, 8)[0] != officer_id:
                    continue
                force = struct.unpack_from("<Q", data, 0x18)[0]
                status_pointer = struct.unpack_from("<Q", data, 0x10)[0]
                status = (
                    struct.unpack("<H", read_exact(handle, status_pointer + 8, 2))[0]
                    if status_pointer
                    else 0
                )
                leader = 0
                if force:
                    leader_ptr = struct.unpack("<Q", read_exact(handle, force + 0xC0, 8))[0]
                    if leader_ptr:
                        leader = struct.unpack("<H", read_exact(handle, leader_ptr + 8, 2))[0]
                stats = ",".join(str(value) for value in data[0x39:0x3E])
                print(
                    f"{officer_id},{extract_name(data)},0x{pointer:X},{status},{stats},"
                    f"{data[0xEC]},0x{force:X},{leader}"
                )
            return

        for officer_id in args.ids:
            pointer = struct.unpack_from("<Q", table, officer_id * 8)[0]
            if not pointer:
                print(f"ID={officer_id} NULL")
                continue
            data = read_exact(handle, pointer, args.size)
            print(f"ID={officer_id} PTR=0x{pointer:X} SIZE=0x{len(data):X}")
            for offset in range(0, len(data), 16):
                chunk = data[offset : offset + 16]
                hex_part = chunk.hex(" ").upper()
                ascii_part = "".join(chr(value) if 32 <= value < 127 else "." for value in chunk)
                print(f"  +0x{offset:03X}  {hex_part:<47}  {ascii_part}")
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
