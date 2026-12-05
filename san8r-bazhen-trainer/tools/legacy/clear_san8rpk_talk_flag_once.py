from __future__ import annotations

import argparse
import ctypes
import struct
import time
from ctypes import wintypes


PROCESS_VM_OPERATION = 0x0008
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_SUSPEND_RESUME = 0x0800
MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
MEM_RELEASE = 0x8000
PAGE_EXECUTE_READWRITE = 0x40

PATTERN = bytes.fromhex("0F B6 8C 18 A9 00 00 00")
TARGET_FLAG_OFFSET = 0x320
TALKED_MASK = 0x04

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
kernel32.VirtualAllocEx.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    ctypes.c_size_t,
    wintypes.DWORD,
    wintypes.DWORD,
)
kernel32.VirtualAllocEx.restype = wintypes.LPVOID
kernel32.VirtualFreeEx.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    ctypes.c_size_t,
    wintypes.DWORD,
)
kernel32.VirtualFreeEx.restype = wintypes.BOOL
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


def fail(message: str) -> None:
    raise RuntimeError(message)


def read_exact(handle: int, address: int, length: int) -> bytes:
    buffer = ctypes.create_string_buffer(length)
    read = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, length, ctypes.byref(read)
    ) or read.value != length:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def write_exact(handle: int, address: int, data: bytes) -> None:
    written = ctypes.c_size_t()
    buffer = ctypes.create_string_buffer(data)
    if not kernel32.WriteProcessMemory(
        handle,
        ctypes.c_void_p(address),
        buffer,
        len(data),
        ctypes.byref(written),
    ) or written.value != len(data):
        raise ctypes.WinError(ctypes.get_last_error())


def rel32(source_after_instruction: int, destination: int) -> bytes:
    delta = destination - source_after_instruction
    if not -(1 << 31) <= delta < (1 << 31):
        fail("relative jump is out of range")
    return struct.pack("<i", delta)


def allocate_near(handle: int, injection: int, size: int = 0x1000) -> int:
    granularity = 0x10000
    center = injection & ~(granularity - 1)
    max_steps = 0x7FFF
    for step in range(1, max_steps + 1):
        for candidate in (center + step * granularity, center - step * granularity):
            if candidate <= 0x10000:
                continue
            result = kernel32.VirtualAllocEx(
                handle,
                ctypes.c_void_p(candidate),
                size,
                MEM_COMMIT | MEM_RESERVE,
                PAGE_EXECUTE_READWRITE,
            )
            if result:
                address = ctypes.cast(result, ctypes.c_void_p).value
                if address is not None and abs(address - injection) < (1 << 31):
                    return address
                kernel32.VirtualFreeEx(handle, result, 0, MEM_RELEASE)
    fail("could not allocate executable memory near the hook")


def protected_write(handle: int, address: int, data: bytes) -> None:
    old = wintypes.DWORD()
    status = ntdll.NtSuspendProcess(handle)
    if status < 0:
        fail(f"NtSuspendProcess failed: 0x{status & 0xFFFFFFFF:08X}")
    try:
        if not kernel32.VirtualProtectEx(
            handle,
            ctypes.c_void_p(address),
            len(data),
            PAGE_EXECUTE_READWRITE,
            ctypes.byref(old),
        ):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            write_exact(handle, address, data)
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
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("module_size", type=lambda value: int(value, 0))
    parser.add_argument("--target-id", type=int, default=987)
    parser.add_argument("--timeout", type=float, default=180.0)
    parser.add_argument("--pointer", type=lambda value: int(value, 0))
    args = parser.parse_args()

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

    remote = 0
    injection = 0
    installed = False
    original = b""
    try:
        if args.pointer:
            officer_id = struct.unpack(
                "<H", read_exact(handle, args.pointer + 8, 2)
            )[0]
            if officer_id != args.target_id:
                fail(
                    f"pointer ID was {officer_id}, expected {args.target_id}"
                )
            flag_address = args.pointer + TARGET_FLAG_OFFSET
            old_value = struct.unpack("<I", read_exact(handle, flag_address, 4))[0]
            new_value = old_value & ~TALKED_MASK
            write_exact(handle, flag_address, struct.pack("<I", new_value))
            verify = struct.unpack("<I", read_exact(handle, flag_address, 4))[0]
            if verify != new_value:
                fail(
                    f"flag verification failed: wrote 0x{new_value:08X}, "
                    f"read 0x{verify:08X}"
                )
            print(
                f"TALK_FLAG_CLEARED PTR=0x{args.pointer:X} ID={officer_id} "
                f"OLD=0x{old_value:08X} NEW=0x{new_value:08X}",
                flush=True,
            )
            return

        module = read_exact(handle, args.module_base, args.module_size)
        offsets = []
        cursor = 0
        while True:
            found = module.find(PATTERN, cursor)
            if found < 0:
                break
            offsets.append(found)
            cursor = found + 1
        if len(offsets) != 1:
            fail(f"selected-character signature count was {len(offsets)}, expected 1")

        injection = args.module_base + offsets[0]
        original = read_exact(handle, injection, len(PATTERN))
        if original != PATTERN:
            fail("hook location changed before installation")

        remote = allocate_near(handle, injection)
        slot = remote + 0x40
        code = bytearray()
        # mov [rip+disp32], rbx
        code += b"\x48\x89\x1D" + rel32(remote + 7, slot)
        code += PATTERN
        code += b"\xE9" + rel32(remote + len(code) + 5, injection + len(PATTERN))
        code += b"\x90" * (0x40 - len(code))
        code += b"\x00" * 8
        write_exact(handle, remote, bytes(code))
        kernel32.FlushInstructionCache(handle, ctypes.c_void_p(remote), len(code))

        hook = b"\xE9" + rel32(injection + 5, remote) + b"\x90\x90\x90"
        protected_write(handle, injection, hook)
        installed = True
        print(
            f"HOOK_READY PID={args.pid} INJECTION=0x{injection:X} "
            f"TARGET_ID={args.target_id}",
            flush=True,
        )

        deadline = time.monotonic() + args.timeout
        seen: set[int] = set()
        while time.monotonic() < deadline:
            pointer = struct.unpack("<Q", read_exact(handle, slot, 8))[0]
            if pointer and pointer not in seen:
                seen.add(pointer)
                try:
                    officer_id = struct.unpack("<H", read_exact(handle, pointer + 8, 2))[0]
                    print(
                        f"CAPTURED PTR=0x{pointer:X} ID={officer_id}",
                        flush=True,
                    )
                except OSError:
                    officer_id = -1
                if officer_id == args.target_id:
                    flag_address = pointer + TARGET_FLAG_OFFSET
                    old_value = struct.unpack("<I", read_exact(handle, flag_address, 4))[0]
                    new_value = old_value & ~TALKED_MASK
                    write_exact(handle, flag_address, struct.pack("<I", new_value))
                    verify = struct.unpack("<I", read_exact(handle, flag_address, 4))[0]
                    if verify != new_value:
                        fail(
                            f"flag verification failed: wrote 0x{new_value:08X}, "
                            f"read 0x{verify:08X}"
                        )
                    print(
                        f"TALK_FLAG_CLEARED PTR=0x{pointer:X} "
                        f"OLD=0x{old_value:08X} NEW=0x{new_value:08X}",
                        flush=True,
                    )
                    return
            time.sleep(0.05)
        fail("timed out waiting for Lu Bu to be opened")
    finally:
        if installed and injection and original:
            try:
                protected_write(handle, injection, original)
                print("HOOK_RESTORED", flush=True)
            except Exception as exc:
                print(f"HOOK_RESTORE_FAILED {exc}", flush=True)
        if remote:
            kernel32.VirtualFreeEx(handle, ctypes.c_void_p(remote), 0, MEM_RELEASE)
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
