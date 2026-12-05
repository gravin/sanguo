from __future__ import annotations

import argparse
import ctypes
import time
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008
PROCESS_QUERY_INFORMATION = 0x0400
ACTION_POINT_OFFSET = 0xEE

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
kernel32.WriteProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPVOID,
    wintypes.LPCVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.WriteProcessMemory.restype = wintypes.BOOL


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


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("pointer", type=lambda value: int(value, 0))
    parser.add_argument("--officer-id", type=int, default=952)
    parser.add_argument("--value", type=int, default=200)
    parser.add_argument("--interval", type=float, default=0.05)
    args = parser.parse_args()
    if not 0 <= args.value <= 255:
        raise ValueError("action-point value must fit in one byte")

    access = (
        PROCESS_QUERY_INFORMATION
        | PROCESS_VM_OPERATION
        | PROCESS_VM_READ
        | PROCESS_VM_WRITE
    )
    handle = kernel32.OpenProcess(access, False, args.pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    action_address = args.pointer + ACTION_POINT_OFFSET
    try:
        officer_id = int.from_bytes(read_exact(handle, args.pointer + 8, 2), "little")
        if officer_id != args.officer_id:
            raise RuntimeError(
                f"pointer ID was {officer_id}, expected {args.officer_id}"
            )
        old_value = read_exact(handle, action_address, 1)[0]
        write_exact(handle, action_address, bytes((args.value,)))
        verified = read_exact(handle, action_address, 1)[0]
        if verified != args.value:
            raise RuntimeError(
                f"initial verification failed: {verified} != {args.value}"
            )
        print(
            f"ACTION_LOCK_READY PID={args.pid} PTR=0x{args.pointer:X} "
            f"ID={officer_id} OLD={old_value} VALUE={args.value}",
            flush=True,
        )
        rewrites = 0
        while True:
            current_id = int.from_bytes(
                read_exact(handle, args.pointer + 8, 2), "little"
            )
            if current_id != args.officer_id:
                raise RuntimeError(
                    f"officer pointer changed to ID {current_id}; lock stopped"
                )
            current = read_exact(handle, action_address, 1)[0]
            if current != args.value:
                write_exact(handle, action_address, bytes((args.value,)))
                rewrites += 1
                if rewrites <= 10 or rewrites % 50 == 0:
                    print(
                        f"ACTION_RESTORED FROM={current} TO={args.value} "
                        f"COUNT={rewrites}",
                        flush=True,
                    )
            time.sleep(args.interval)
    except OSError as exc:
        print(f"ACTION_LOCK_STOPPED PROCESS_UNAVAILABLE {exc}", flush=True)
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
