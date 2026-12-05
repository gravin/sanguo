from __future__ import annotations

import argparse
import ctypes
import struct
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.ReadProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    wintypes.LPVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.ReadProcessMemory.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("module_size", type=lambda value: int(value, 0))
    parser.add_argument("targets", nargs="+", type=lambda value: int(value, 0))
    args = parser.parse_args()

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        buffer = ctypes.create_string_buffer(args.module_size)
        got = ctypes.c_size_t()
        if not kernel32.ReadProcessMemory(
            handle,
            ctypes.c_void_p(args.module_base),
            buffer,
            args.module_size,
            ctypes.byref(got),
        ):
            raise ctypes.WinError(ctypes.get_last_error())
        data = buffer.raw[: got.value]
    finally:
        kernel32.CloseHandle(handle)

    wanted = set(args.targets)
    hits = {target: [] for target in args.targets}
    cursor = 0
    while True:
        site = data.find(b"\xE8", cursor)
        if site < 0 or site + 5 > len(data):
            break
        displacement = struct.unpack_from("<i", data, site + 1)[0]
        target = site + 5 + displacement
        if target in wanted:
            hits[target].append(site)
        cursor = site + 1
    for target in args.targets:
        sites = ",".join(f"0x{site:X}" for site in hits[target])
        print(f"TARGET_RVA=0x{target:X} COUNT={len(hits[target])} SITES={sites}")


if __name__ == "__main__":
    main()
