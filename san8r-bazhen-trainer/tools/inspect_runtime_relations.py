from __future__ import annotations

import argparse
import ctypes
import hashlib
import struct
from collections import Counter
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
RUNTIME_RELATION_ARRAY_OFFSET = 0x547A88
RUNTIME_RELATION_CAPACITY = 0x1964
SOURCE_RELATION_ARRAY_OFFSET = 0x5545A8
SOURCE_RELATION_CAPACITY = 0xC4
DYNAMIC_RELATION_ARRAY_OFFSET = 0x57AE20
DYNAMIC_RELATION_CAPACITY = 0xBB8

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


def read(handle: int, address: int, size: int) -> bytes | None:
    buffer = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, size, ctypes.byref(got)
    ) or got.value != size:
        return None
    return buffer.raw


def officer_id(handle: int, pointer: int) -> int:
    raw = read(handle, pointer + 8, 2) if pointer else None
    return struct.unpack("<H", raw)[0] if raw else 0


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("manager", type=lambda value: int(value, 0))
    parser.add_argument("--id", type=int, action="append", default=[])
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--dynamic", action="store_true")
    parser.add_argument("--source", action="store_true")
    parser.add_argument("--packed", type=lambda value: int(value, 0))
    parser.add_argument("--compare-packed", type=lambda value: int(value, 0))
    args = parser.parse_args()

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if args.packed:
            packed = read(handle, args.packed, RUNTIME_RELATION_CAPACITY * 7)
            if packed is None:
                raise RuntimeError("failed to read packed relation table")
            for index in range(RUNTIME_RELATION_CAPACITY):
                record = packed[index * 7 : index * 7 + 7]
                kind = record[0]
                if kind == 0:
                    break
                left_id, right_id = struct.unpack_from("<HH", record, 1)
                if any(value in (left_id, right_id) for value in args.id):
                    print(
                        f"packed_index={index} type={kind} left_id={left_id} "
                        f"right_id={right_id} raw={record.hex(' ')}"
                    )
            if args.compare_packed:
                other = read(
                    handle,
                    args.compare_packed,
                    RUNTIME_RELATION_CAPACITY * 7,
                )
                if other is None:
                    raise RuntimeError("failed to read second packed relation table")
                differences = []
                for index in range(RUNTIME_RELATION_CAPACITY):
                    left = packed[index * 7 : index * 7 + 7]
                    right = other[index * 7 : index * 7 + 7]
                    if left != right:
                        differences.append((index, left, right))
                print(
                    f"PACKED_SHA256={hashlib.sha256(packed).hexdigest()} "
                    f"OTHER_SHA256={hashlib.sha256(other).hexdigest()} "
                    f"DIFFERENCE_COUNT={len(differences)}"
                )
                for index, left, right in differences[:40]:
                    print(
                        f"diff_index={index} primary={left.hex(' ')} "
                        f"secondary={right.hex(' ')}"
                    )
            return
        if args.dynamic:
            array_offset = DYNAMIC_RELATION_ARRAY_OFFSET
            capacity = DYNAMIC_RELATION_CAPACITY
        elif args.source:
            array_offset = SOURCE_RELATION_ARRAY_OFFSET
            capacity = SOURCE_RELATION_CAPACITY
        else:
            array_offset = RUNTIME_RELATION_ARRAY_OFFSET
            capacity = RUNTIME_RELATION_CAPACITY
        pointer_bytes = read(handle, args.manager + array_offset, capacity * 8)
        if pointer_bytes is None:
            raise RuntimeError("failed to read runtime relation pointer array")
        pointers = struct.unpack(f"<{capacity}Q", pointer_bytes)
        counts: Counter[int] = Counter()
        selected = []
        vtables: Counter[int] = Counter()
        for index, pointer in enumerate(pointers):
            raw = read(handle, pointer, 0x40 if args.dynamic else 0x20) if pointer else None
            if raw is None:
                counts[-1] += 1
                continue
            vtable = struct.unpack_from("<Q", raw)[0]
            if args.dynamic:
                kind = raw[0x08]
                left, right = struct.unpack_from("<QQ", raw, 0x10)
                flags = raw[0x38]
            else:
                left, right = struct.unpack_from("<QQ", raw, 0x08)
                kind = raw[0x18]
                flags = raw[0x19]
            vtables[vtable] += 1
            counts[kind] += 1
            left_id = officer_id(handle, left)
            right_id = officer_id(handle, right)
            if args.all or any(value in (left_id, right_id) for value in args.id):
                selected.append(
                    (index, pointer, kind, flags, left_id, right_id, left, right, vtable)
                )
        print(f"COUNTS={dict(counts)}")
        print(
            "VTABLES="
            + ",".join(
                f"0x{address:X}:{count}" for address, count in vtables.most_common(8)
            )
        )
        for row in selected:
            index, pointer, kind, flags, left_id, right_id, left, right, vtable = row
            print(
                f"index={index} object=0x{pointer:X} type={kind} flags=0x{flags:02X} "
                f"left_id={left_id} right_id={right_id} left=0x{left:X} "
                f"right=0x{right:X} vtable=0x{vtable:X}"
            )
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
