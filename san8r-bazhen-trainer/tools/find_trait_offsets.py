"""Find runtime officer offsets matching known primary trait IDs.

The base-game primary trait order is known from the in-game localized name
table (Great Virtue=1, Righteous Heart=2, ...).  Comparing several famous
officers at once eliminates coincidental matches before an offset is used by
the trainer.  This helper never writes the game process.
"""

from __future__ import annotations

import argparse
import ctypes
import struct
from ctypes import wintypes


PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MANAGER_GLOBAL_RVA = 0x2E65AF8
OFFICER_TABLE_OFFSET = 0x21BDD8
OFFICER_SIZE = 0x3D0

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


def read_exact(handle: int, address: int, size: int) -> bytes:
    buffer = ctypes.create_string_buffer(size)
    transferred = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle,
        ctypes.c_void_p(address),
        buffer,
        size,
        ctypes.byref(transferred),
    ) or transferred.value != size:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument(
        "known",
        nargs="+",
        help="officer_id:expected_primary_trait_id, for example 952:1",
    )
    args = parser.parse_args()
    expected = {
        int(item.split(":", 1)[0]): int(item.split(":", 1)[1])
        for item in args.known
    }

    handle = kernel32.OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        manager = struct.unpack(
            "<Q", read_exact(handle, args.module_base + MANAGER_GLOBAL_RVA, 8)
        )[0]
        table = read_exact(handle, manager + OFFICER_TABLE_OFFSET, 0x1450 * 8)
        rows: dict[int, bytes] = {}
        for officer_id in expected:
            pointer = struct.unpack_from("<Q", table, officer_id * 8)[0]
            rows[officer_id] = read_exact(handle, pointer, OFFICER_SIZE)

        byte_hits = [
            offset
            for offset in range(OFFICER_SIZE)
            if all(rows[officer_id][offset] == value for officer_id, value in expected.items())
        ]
        u16_hits = [
            offset
            for offset in range(OFFICER_SIZE - 1)
            if all(
                struct.unpack_from("<H", rows[officer_id], offset)[0] == value
                for officer_id, value in expected.items()
            )
        ]
        u32_hits = [
            offset
            for offset in range(OFFICER_SIZE - 3)
            if all(
                struct.unpack_from("<I", rows[officer_id], offset)[0] == value
                for officer_id, value in expected.items()
            )
        ]
        bit32_hits = [
            offset
            for offset in range(OFFICER_SIZE - 3)
            if all(
                struct.unpack_from("<I", rows[officer_id], offset)[0]
                == 1 << (value - 1)
                for officer_id, value in expected.items()
            )
        ]
        bit64_hits = [
            offset
            for offset in range(OFFICER_SIZE - 7)
            if all(
                struct.unpack_from("<Q", rows[officer_id], offset)[0]
                == 1 << (value - 1)
                for officer_id, value in expected.items()
            )
        ]
        pointer_hits: list[str] = []
        for outer in range(0, OFFICER_SIZE - 7, 8):
            pointed: dict[int, bytes] = {}
            try:
                for officer_id in expected:
                    address = struct.unpack_from("<Q", rows[officer_id], outer)[0]
                    if address < 0x10000 or address > 0x00007FFFFFFFFFFF:
                        raise ValueError
                    pointed[officer_id] = read_exact(handle, address, 0x400)
            except (OSError, ValueError):
                continue
            for inner in range(0x400):
                if all(
                    pointed[officer_id][inner] == value
                    for officer_id, value in expected.items()
                ):
                    pointer_hits.append(f"[+0x{outer:X}]+0x{inner:X}:u8")
            for inner in range(0x3FF):
                if all(
                    struct.unpack_from("<H", pointed[officer_id], inner)[0] == value
                    for officer_id, value in expected.items()
                ):
                    pointer_hits.append(f"[+0x{outer:X}]+0x{inner:X}:u16")
        print("u8 :", " ".join(f"0x{offset:X}" for offset in byte_hits) or "-")
        print("u16:", " ".join(f"0x{offset:X}" for offset in u16_hits) or "-")
        print("u32:", " ".join(f"0x{offset:X}" for offset in u32_hits) or "-")
        print("bit32:", " ".join(f"0x{offset:X}" for offset in bit32_hits) or "-")
        print("bit64:", " ".join(f"0x{offset:X}" for offset in bit64_hits) or "-")
        print("pointer paths:", " ".join(pointer_hits) or "-")
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
