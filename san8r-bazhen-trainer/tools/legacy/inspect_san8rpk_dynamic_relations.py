from __future__ import annotations

import argparse
import ctypes
import struct
from collections import Counter
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
RELATION_ARRAY_OFFSET = 0x57AE20
RELATION_CAPACITY = 0xBB8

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


def officer_id(handle: int, pointer: int) -> int:
    if not pointer:
        return 0
    try:
        return struct.unpack("<H", read_exact(handle, pointer + 8, 2))[0]
    except OSError:
        return -1


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("manager", type=lambda value: int(value, 0))
    parser.add_argument("--ids", nargs="*", type=int, default=[147, 656, 952, 987])
    parser.add_argument("--all", action="store_true")
    args = parser.parse_args()
    wanted = set(args.ids)

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        array_address = args.manager + RELATION_ARRAY_OFFSET
        raw = read_exact(handle, array_address, RELATION_CAPACITY * 8)
        counts: Counter[int] = Counter()
        selected = []
        nonzero = 0
        for index in range(RELATION_CAPACITY):
            pointer = struct.unpack_from("<Q", raw, index * 8)[0]
            if not pointer:
                continue
            nonzero += 1
            try:
                record = read_exact(handle, pointer, 0x40)
            except OSError:
                continue
            relation_type = record[8]
            left = struct.unpack_from("<Q", record, 0x10)[0]
            right = struct.unpack_from("<Q", record, 0x18)[0]
            extra = struct.unpack_from("<Q", record, 0x20)[0]
            extra_type1 = struct.unpack_from("<Q", record, 0x28)[0]
            leader = struct.unpack_from("<Q", record, 0x30)[0]
            tail = record[0x38:0x3C].hex(" ").upper()
            left_id = officer_id(handle, left)
            right_id = officer_id(handle, right)
            counts[relation_type] += 1
            if args.all or left_id in wanted or right_id in wanted:
                selected.append(
                    (
                        index,
                        pointer,
                        relation_type,
                        left_id,
                        right_id,
                        left,
                        right,
                        extra,
                        extra_type1,
                        leader,
                        tail,
                    )
                )
        print(
            f"RELATION_SCAN_DONE ARRAY=0x{array_address:X} NONZERO={nonzero} "
            f"TYPE_COUNTS={dict(sorted(counts.items()))}"
        )
        for row in selected:
            (
                index,
                pointer,
                kind,
                left_id,
                right_id,
                left,
                right,
                extra,
                extra_type1,
                leader,
                tail,
            ) = row
            print(
                f"INDEX={index} RECORD=0x{pointer:X} TYPE={kind} "
                f"LEFT_ID={left_id} RIGHT_ID={right_id} "
                f"LEFT=0x{left:X} RIGHT=0x{right:X} EXTRA=0x{extra:X} "
                f"EXTRA1=0x{extra_type1:X} LEADER=0x{leader:X} TAIL={tail}"
            )
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
