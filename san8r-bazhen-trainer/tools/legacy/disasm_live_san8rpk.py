from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes

import capstone


parser = argparse.ArgumentParser()
parser.add_argument("pid", type=int)
parser.add_argument("module_base", type=lambda value: int(value, 0))
parser.add_argument("rva", type=lambda value: int(value, 0))
parser.add_argument("--before", type=lambda value: int(value, 0), default=0x100)
parser.add_argument("--after", type=lambda value: int(value, 0), default=0x300)
args = parser.parse_args()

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

handle = kernel32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid)
if not handle:
    raise ctypes.WinError(ctypes.get_last_error())
try:
    start_rva = max(0, args.rva - args.before)
    size = args.before + args.after
    buffer = ctypes.create_string_buffer(size)
    read = ctypes.c_size_t()
    address = args.module_base + start_rva
    if not kernel32.ReadProcessMemory(handle, address, buffer, size, ctypes.byref(read)):
        raise ctypes.WinError(ctypes.get_last_error())
    data = buffer.raw[: read.value]
finally:
    kernel32.CloseHandle(handle)

decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
decoder.detail = True
for instruction in decoder.disasm(data, address):
    rva = instruction.address - args.module_base
    marker = "=>" if rva <= args.rva < rva + instruction.size else "  "
    raw = instruction.bytes.hex(" ").upper()
    print(f"{marker} RVA+0x{rva:08X}  {raw:<36} {instruction.mnemonic:<9} {instruction.op_str}")
