from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes


PROCESS_VM_OPERATION = 0x0008
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_SUSPEND_RESUME = 0x0800
PAGE_EXECUTE_READWRITE = 0x40

HATE_GATE_RVA = 0x17946A0
ORIGINAL = bytes.fromhex("4C 8B DC 49 89 5B 18 57")
PATCHED = bytes.fromhex("31 C0 C3 90 90 90 90 90")
TALK_FLAG_RVA = 0x1839D9F
TALK_ORIGINAL = bytes.fromhex("83 8F 20 03 00 00 04")
TALK_PATCHED = bytes.fromhex("83 A7 20 03 00 00 FB")

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll", use_last_error=True)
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
kernel32.WriteProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    wintypes.LPCVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.WriteProcessMemory.restype = wintypes.BOOL
kernel32.VirtualProtectEx.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    ctypes.c_size_t,
    wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD),
)
kernel32.VirtualProtectEx.restype = wintypes.BOOL
kernel32.FlushInstructionCache.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    ctypes.c_size_t,
)
kernel32.FlushInstructionCache.restype = wintypes.BOOL
ntdll.NtSuspendProcess.argtypes = (wintypes.HANDLE,)
ntdll.NtSuspendProcess.restype = wintypes.LONG
ntdll.NtResumeProcess.argtypes = (wintypes.HANDLE,)
ntdll.NtResumeProcess.restype = wintypes.LONG


def read_exact(handle: int, address: int, length: int) -> bytes:
    buffer = ctypes.create_string_buffer(length)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, length, ctypes.byref(got)
    ) or got.value != length:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def write_protected(handle: int, address: int, data: bytes) -> None:
    suspend = ntdll.NtSuspendProcess(handle)
    if suspend < 0:
        raise RuntimeError(f"NtSuspendProcess failed: 0x{suspend & 0xFFFFFFFF:08X}")
    try:
        old = wintypes.DWORD()
        if not kernel32.VirtualProtectEx(
            handle,
            ctypes.c_void_p(address),
            len(data),
            PAGE_EXECUTE_READWRITE,
            ctypes.byref(old),
        ):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            buffer = ctypes.create_string_buffer(data)
            written = ctypes.c_size_t()
            if not kernel32.WriteProcessMemory(
                handle,
                ctypes.c_void_p(address),
                buffer,
                len(data),
                ctypes.byref(written),
            ) or written.value != len(data):
                raise ctypes.WinError(ctypes.get_last_error())
            if not kernel32.FlushInstructionCache(
                handle, ctypes.c_void_p(address), len(data)
            ):
                raise ctypes.WinError(ctypes.get_last_error())
        finally:
            ignored = wintypes.DWORD()
            kernel32.VirtualProtectEx(
                handle,
                ctypes.c_void_p(address),
                len(data),
                old.value,
                ctypes.byref(ignored),
            )
    finally:
        ntdll.NtResumeProcess(handle)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("enable", "disable", "status"))
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("--target", choices=("hate", "talk"), default="hate")
    args = parser.parse_args()

    if args.target == "talk":
        target_name = "INFINITE_TALK"
        target_rva = TALK_FLAG_RVA
        original = TALK_ORIGINAL
        patched = TALK_PATCHED
    else:
        target_name = "HATE_GATE"
        target_rva = HATE_GATE_RVA
        original = ORIGINAL
        patched = PATCHED

    access = (
        PROCESS_QUERY_INFORMATION
        | PROCESS_SUSPEND_RESUME
        | PROCESS_VM_OPERATION
        | PROCESS_VM_READ
        | PROCESS_VM_WRITE
    )
    handle = kernel32.OpenProcess(access, False, args.pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    address = args.module_base + target_rva
    try:
        current = read_exact(handle, address, len(original))
        if args.mode == "status":
            state = "ENABLED" if current == patched else "DISABLED" if current == original else "UNKNOWN"
            print(f"{target_name}_STATE={state} ADDRESS=0x{address:X} BYTES={current.hex().upper()}")
            return
        desired = patched if args.mode == "enable" else original
        allowed = (original, patched)
        if current not in allowed:
            raise RuntimeError(
                f"unexpected bytes at 0x{address:X}: {current.hex().upper()}"
            )
        if current != desired:
            write_protected(handle, address, desired)
        verified = read_exact(handle, address, len(desired))
        if verified != desired:
            raise RuntimeError(
                f"verification failed: {verified.hex().upper()} != {desired.hex().upper()}"
            )
        state = "ENABLED" if args.mode == "enable" else "DISABLED"
        print(f"{target_name}_STATE={state} ADDRESS=0x{address:X} BYTES={verified.hex().upper()}")
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
