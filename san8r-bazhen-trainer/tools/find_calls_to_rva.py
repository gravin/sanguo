from __future__ import annotations

import argparse
import ctypes
import struct
from ctypes import wintypes

import pefile


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400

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


def read_process(pid: int, address: int, size: int) -> bytes:
    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        buffer = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t()
        if not kernel32.ReadProcessMemory(
            handle,
            ctypes.c_void_p(address),
            buffer,
            size,
            ctypes.byref(got),
        ) or got.value != size:
            raise ctypes.WinError(ctypes.get_last_error())
        return buffer.raw
    finally:
        kernel32.CloseHandle(handle)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe")
    parser.add_argument("target_rva", type=lambda value: int(value, 0))
    parser.add_argument("--pid", type=int)
    parser.add_argument("--module-base", type=lambda value: int(value, 0))
    args = parser.parse_args()

    pe = pefile.PE(args.exe, fast_load=True)
    text = next(section for section in pe.sections if section.Name.rstrip(b"\0") == b".text")
    if args.pid is not None:
        if args.module_base is None:
            parser.error("--module-base is required with --pid")
        code = read_process(
            args.pid,
            args.module_base + text.VirtualAddress,
            text.Misc_VirtualSize,
        )
    else:
        code = text.get_data()
    text_rva = text.VirtualAddress
    hits = []
    for offset in range(len(code) - 5):
        if code[offset] != 0xE8:
            continue
        relative = struct.unpack_from("<i", code, offset + 1)[0]
        call_rva = text_rva + offset
        if call_rva + 5 + relative == args.target_rva:
            hits.append(call_rva)
    for hit in hits:
        print(f"RVA=0x{hit:X}")
    print(f"COUNT={len(hits)}")


if __name__ == "__main__":
    main()
