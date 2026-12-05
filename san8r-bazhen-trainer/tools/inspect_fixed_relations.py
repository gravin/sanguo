from __future__ import annotations

import argparse
import ctypes
import struct
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
RECORD_SIZE = 0x20
RELATION_VTABLE_RVA = 0x265F220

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
    data = read(handle, pointer + 8, 2) if pointer else None
    return struct.unpack("<H", data)[0] if data else 0


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("known_record", type=lambda value: int(value, 0))
    parser.add_argument("--id", type=int, default=147)
    args = parser.parse_args()
    expected_vtable = args.module_base + RELATION_VTABLE_RVA

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        def valid(address: int) -> bool:
            data = read(handle, address, RECORD_SIZE)
            return bool(data and struct.unpack_from("<Q", data, 0)[0] == expected_vtable)

        start = args.known_record
        while valid(start - RECORD_SIZE):
            start -= RECORD_SIZE
        end = args.known_record + RECORD_SIZE
        while valid(end):
            end += RECORD_SIZE

        print(
            f"FIXED_RELATIONS start=0x{start:X} end=0x{end:X} "
            f"count={(end - start) // RECORD_SIZE} vtable=0x{expected_vtable:X}"
        )
        counts: dict[int, int] = {}
        selected = []
        for index, address in enumerate(range(start, end, RECORD_SIZE)):
            data = read(handle, address, RECORD_SIZE)
            assert data is not None
            left = struct.unpack_from("<Q", data, 8)[0]
            right = struct.unpack_from("<Q", data, 0x10)[0]
            kind = struct.unpack_from("<Q", data, 0x18)[0]
            counts[kind] = counts.get(kind, 0) + 1
            left_id = officer_id(handle, left)
            right_id = officer_id(handle, right)
            if args.id in (left_id, right_id) or kind not in (0, 1, 2):
                selected.append((index, address, kind, left_id, right_id, left, right))
        print(f"COUNTS={counts}")
        for row in selected:
            index, address, kind, left_id, right_id, left, right = row
            print(
                f"index={index} address=0x{address:X} type={kind} "
                f"left_id={left_id} right_id={right_id} "
                f"left=0x{left:X} right=0x{right:X}"
            )
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
