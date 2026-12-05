from __future__ import annotations

import argparse
import ctypes
import struct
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


def read_exact(handle: int, address: int, length: int) -> bytes:
    buffer = ctypes.create_string_buffer(length)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, length, ctypes.byref(got)
    ) or got.value != length:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument("function_rva", type=lambda value: int(value, 0))
    parser.add_argument("rcx", type=lambda value: int(value, 0))
    parser.add_argument("rdx", type=lambda value: int(value, 0))
    parser.add_argument("r8", nargs="?", type=lambda value: int(value, 0), default=0)
    parser.add_argument("r9", nargs="?", type=lambda value: int(value, 0), default=0)
    parser.add_argument(
        "--stack",
        nargs="*",
        type=lambda value: int(value, 0),
        default=[],
        help="up to four additional Win64 arguments (arguments 5 through 8)",
    )
    args = parser.parse_args()
    if len(args.stack) > 4:
        parser.error("--stack accepts at most four values")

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
    remote = kernel32.VirtualAllocEx(
        handle,
        None,
        0x1000,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_EXECUTE_READWRITE,
    )
    if not remote:
        kernel32.CloseHandle(handle)
        raise ctypes.WinError(ctypes.get_last_error())
    remote_address = ctypes.cast(remote, ctypes.c_void_p).value
    assert remote_address is not None
    result_address = remote_address + 0x200
    function_address = args.module_base + args.function_rva
    code = bytearray()
    code += b"\x48\x83\xEC\x48"  # shadow space, four stack args, alignment
    for index, value in enumerate(args.stack):
        code += b"\x48\xB8" + struct.pack("<Q", value)
        code += b"\x48\x89\x44\x24" + bytes((0x20 + index * 8,))
    code += b"\x48\xB9" + struct.pack("<Q", args.rcx)
    code += b"\x48\xBA" + struct.pack("<Q", args.rdx)
    code += b"\x49\xB8" + struct.pack("<Q", args.r8)
    code += b"\x49\xB9" + struct.pack("<Q", args.r9)
    code += b"\x48\xB8" + struct.pack("<Q", function_address)
    code += b"\xFF\xD0"  # call rax
    code += b"\x48\xA3" + struct.pack("<Q", result_address)
    code += b"\x48\x83\xC4\x48"  # add rsp,48
    code += b"\x31\xC0\xC3"  # thread return 0

    thread = None
    try:
        write_exact(handle, remote_address, bytes(code))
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
        result = struct.unpack("<Q", read_exact(handle, result_address, 8))[0]
        print(
            f"CALL_RESULT RVA=0x{args.function_rva:X} "
            f"RCX=0x{args.rcx:X} RDX=0x{args.rdx:X} "
            f"RAX=0x{result:X} AL={result & 0xFF}"
        )
    finally:
        if thread:
            kernel32.CloseHandle(thread)
        kernel32.VirtualFreeEx(handle, remote, 0, MEM_RELEASE)
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
