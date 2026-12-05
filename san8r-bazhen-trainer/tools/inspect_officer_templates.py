"""Read the static template referenced by selected live officer objects.

This is a read-only reverse-engineering helper for SAN8RPK v1.1.0.  It exists
because an officer's two PK trait slots may live in the referenced template
rather than in the frequently changing runtime part of the officer object.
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


def extract_name(data: bytes) -> str:
    return (
        data[0x398:0x3D0]
        .decode("utf-16le", errors="ignore")
        .split("\0", 1)[0]
    )


def dump(data: bytes) -> None:
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        print(f"  +0x{offset:03X}  {chunk.hex(' ').upper()}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("--ids", nargs="+", type=int, required=True)
    parser.add_argument(
        "--addresses", nargs="*", type=lambda value: int(value, 0), default=[]
    )
    parser.add_argument("--template-offset", type=lambda value: int(value, 0), default=0x330)
    parser.add_argument("--size", type=lambda value: int(value, 0), default=0x200)
    parser.add_argument("--utf16", action="store_true")
    args = parser.parse_args()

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
        for officer_id in args.ids:
            officer = struct.unpack_from("<Q", table, officer_id * 8)[0]
            runtime = read_exact(handle, officer, 0x3D0)
            target = struct.unpack_from("<Q", runtime, args.template_offset)[0]
            print(
                f"ID={officer_id} NAME={extract_name(runtime)} "
                f"OFFICER=0x{officer:X} TARGET=0x{target:X}"
            )
            if target:
                dump(read_exact(handle, target, args.size))
        for target in args.addresses:
            print(f"ADDRESS=0x{target:X}")
            data = read_exact(handle, target, args.size)
            if args.utf16:
                for index, text in enumerate(
                    part for part in data.decode("utf-16le", errors="ignore").split("\0")
                    if part
                ):
                    print(f"  [{index:03d}] {text}")
            else:
                dump(data)
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
