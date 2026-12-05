from __future__ import annotations

import argparse
import ctypes
import struct
import time
from ctypes import wintypes


PROCESS_CREATE_THREAD = 0x0002
PROCESS_VM_OPERATION = 0x0008
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_QUERY_INFORMATION = 0x0400
SYNCHRONIZE = 0x00100000
MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
MEM_RELEASE = 0x8000
PAGE_EXECUTE_READWRITE = 0x40
WAIT_OBJECT_0 = 0

TALK_RVA = 0x1839D9F
TALK_ORIGINAL = bytes.fromhex("83 8F 20 03 00 00 04")
TALK_REPEATABLE = bytes.fromhex("83 A7 20 03 00 00 FB")
TALK_FLAGS_OFFSET = 0x320
TALKED_MASK = 0x04
ADD_RELATION_RVA = 0x16AA6A0
GET_RELATION_TYPE_RVA = 0x1794830
MANAGER_GLOBAL_RVA = 0x2E65AF8

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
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
kernel32.CreateRemoteThread.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    ctypes.c_size_t,
    wintypes.LPVOID,
    wintypes.LPVOID,
    wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD),
)
kernel32.CreateRemoteThread.restype = wintypes.HANDLE
kernel32.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
kernel32.WaitForSingleObject.restype = wintypes.DWORD


def read_exact(handle: int, address: int, length: int) -> bytes:
    buffer = ctypes.create_string_buffer(length)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, length, ctypes.byref(got)
    ) or got.value != length:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def write_exact(handle: int, address: int, data: bytes) -> None:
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


def read_u16(handle: int, address: int) -> int:
    return struct.unpack("<H", read_exact(handle, address, 2))[0]


def read_u32(handle: int, address: int) -> int:
    return struct.unpack("<I", read_exact(handle, address, 4))[0]


def read_u64(handle: int, address: int) -> int:
    return struct.unpack("<Q", read_exact(handle, address, 8))[0]


def remote_call(
    handle: int,
    function: int,
    rcx: int,
    rdx: int,
    r8: int = 0,
    r9: int = 0,
    stack: tuple[int, ...] = (),
) -> int:
    if len(stack) > 4:
        raise ValueError("at most four stack arguments are supported")
    remote = kernel32.VirtualAllocEx(
        handle, None, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE
    )
    if not remote:
        raise ctypes.WinError(ctypes.get_last_error())
    remote_address = ctypes.cast(remote, ctypes.c_void_p).value
    assert remote_address is not None
    result_address = remote_address + 0x300
    code = bytearray(b"\x48\x83\xEC\x48")
    for index, value in enumerate(stack):
        code += b"\x48\xB8" + struct.pack("<Q", value)
        code += b"\x48\x89\x44\x24" + bytes((0x20 + index * 8,))
    code += b"\x48\xB9" + struct.pack("<Q", rcx)
    code += b"\x48\xBA" + struct.pack("<Q", rdx)
    code += b"\x49\xB8" + struct.pack("<Q", r8)
    code += b"\x49\xB9" + struct.pack("<Q", r9)
    code += b"\x48\xB8" + struct.pack("<Q", function)
    code += b"\xFF\xD0"
    code += b"\x48\xA3" + struct.pack("<Q", result_address)
    code += b"\x48\x83\xC4\x48\x31\xC0\xC3"
    thread = None
    try:
        write_exact(handle, remote_address, code)
        write_exact(handle, result_address, b"\xCC" * 8)
        thread_id = wintypes.DWORD()
        thread = kernel32.CreateRemoteThread(
            handle,
            None,
            0,
            ctypes.c_void_p(remote_address),
            None,
            0,
            ctypes.byref(thread_id),
        )
        if not thread:
            raise ctypes.WinError(ctypes.get_last_error())
        wait = kernel32.WaitForSingleObject(thread, 10000)
        if wait != WAIT_OBJECT_0:
            raise RuntimeError(f"remote call wait failed: 0x{wait:08X}")
        return read_u64(handle, result_address)
    finally:
        if thread:
            kernel32.CloseHandle(thread)
        kernel32.VirtualFreeEx(handle, remote, 0, MEM_RELEASE)


def validate_officer(handle: int, pointer: int, expected_id: int, name: str) -> None:
    actual_id = read_u16(handle, pointer + 8)
    if actual_id != expected_id:
        raise RuntimeError(
            f"{name} pointer mismatch: expected {expected_id}, got {actual_id}"
        )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("liu", type=lambda value: int(value, 0))
    parser.add_argument("guan", type=lambda value: int(value, 0))
    parser.add_argument("zhang", type=lambda value: int(value, 0))
    parser.add_argument("lu", type=lambda value: int(value, 0))
    parser.add_argument("--timeout", type=float, default=600.0)
    args = parser.parse_args()

    access = (
        PROCESS_CREATE_THREAD
        | PROCESS_QUERY_INFORMATION
        | PROCESS_VM_OPERATION
        | PROCESS_VM_READ
        | PROCESS_VM_WRITE
        | SYNCHRONIZE
    )
    handle = kernel32.OpenProcess(access, False, args.pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    talk_address = args.module_base + TALK_RVA
    armed = False
    try:
        validate_officer(handle, args.liu, 952, "Liu Bei")
        validate_officer(handle, args.guan, 147, "Guan Yu")
        validate_officer(handle, args.zhang, 656, "Zhang Fei")
        validate_officer(handle, args.lu, 987, "Lu Bu")
        manager = read_u64(handle, args.module_base + MANAGER_GLOBAL_RVA)
        if not manager:
            raise RuntimeError("relation manager is not available")

        current_patch = read_exact(handle, talk_address, len(TALK_ORIGINAL))
        if current_patch not in (TALK_ORIGINAL, TALK_REPEATABLE):
            raise RuntimeError(f"unexpected talk code: {current_patch.hex(' ')}")
        write_exact(handle, talk_address, TALK_ORIGINAL)
        flags_address = args.liu + TALK_FLAGS_OFFSET
        flags = read_u32(handle, flags_address) & ~TALKED_MASK
        write_exact(handle, flags_address, struct.pack("<I", flags))
        armed = True
        print(
            "FORCED_OATH_READY Talk to Lu Bu once as Liu Bei now; "
            "waiting for the completed-talk flag...",
            flush=True,
        )

        deadline = time.monotonic() + args.timeout
        while time.monotonic() < deadline:
            if read_u32(handle, flags_address) & TALKED_MASK:
                break
            time.sleep(0.01)
        else:
            raise TimeoutError("timed out waiting for Liu Bei to finish a talk")

        add_function = args.module_base + ADD_RELATION_RVA
        pairs = (
            ("Liu-Lu", args.liu, args.lu),
            ("Guan-Lu", args.guan, args.lu),
            ("Zhang-Lu", args.zhang, args.lu),
        )
        for label, left, right in pairs:
            result = remote_call(
                handle,
                add_function,
                manager,
                left,
                right,
                1,
                (1, 0, args.liu, 0),
            )
            print(f"ADD_{label.upper()} RESULT={result & 0xFF}", flush=True)
            if not (result & 0xFF):
                raise RuntimeError(f"game rejected relation creation for {label}")

        get_type_function = args.module_base + GET_RELATION_TYPE_RVA
        verified = []
        for label, left, right in pairs:
            relation_type = remote_call(
                handle, get_type_function, left, right, 0, 0
            ) & 0xFF
            verified.append((label, relation_type))
        if any(kind != 1 for _, kind in verified):
            raise RuntimeError(f"relation verification failed: {verified}")

        flags = read_u32(handle, flags_address) & ~TALKED_MASK
        write_exact(handle, flags_address, struct.pack("<I", flags))
        write_exact(handle, talk_address, TALK_REPEATABLE)
        armed = False
        print(f"FORCED_OATH_DONE VERIFIED={verified}", flush=True)
    finally:
        if armed:
            try:
                write_exact(handle, talk_address, TALK_REPEATABLE)
            except OSError:
                pass
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
