from __future__ import annotations

import argparse
import ctypes
import time
from ctypes import wintypes


PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MEM_COMMIT = 0x1000
PAGE_GUARD = 0x100
PAGE_NOACCESS = 0x01


class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BaseAddress", ctypes.c_void_p),
        ("AllocationBase", ctypes.c_void_p),
        ("AllocationProtect", wintypes.DWORD),
        ("PartitionId", wintypes.WORD),
        ("RegionSize", ctypes.c_size_t),
        ("State", wintypes.DWORD),
        ("Protect", wintypes.DWORD),
        ("Type", wintypes.DWORD),
    ]


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
kernel32.VirtualQueryEx.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    ctypes.POINTER(MEMORY_BASIC_INFORMATION),
    ctypes.c_size_t,
)
kernel32.VirtualQueryEx.restype = ctypes.c_size_t
kernel32.ReadProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    wintypes.LPVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.ReadProcessMemory.restype = wintypes.BOOL


def readable(info: MEMORY_BASIC_INFORMATION) -> bool:
    return (
        info.State == MEM_COMMIT
        and info.Protect != 0
        and not (info.Protect & PAGE_GUARD)
        and (info.Protect & 0xFF) != PAGE_NOACCESS
    )


def read_chunk(handle: int, address: int, size: int) -> bytes:
    buffer = ctypes.create_string_buffer(size)
    count = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, size, ctypes.byref(count)
    ):
        return b""
    return buffer.raw[: count.value]


def encoded_patterns(texts: list[str]) -> dict[str, bytes]:
    result: dict[str, bytes] = {}
    for text in texts:
        for encoding in ("utf-8", "utf-16le", "gb18030", "big5"):
            try:
                value = text.encode(encoding)
            except UnicodeEncodeError:
                continue
            result[f"{text}/{encoding}"] = value
    return result


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("text", nargs="+")
    parser.add_argument("--max-hits", type=int, default=20)
    args = parser.parse_args()

    patterns = encoded_patterns(args.text)
    maximum_pattern = max(map(len, patterns.values()))
    hits: dict[str, list[int]] = {name: [] for name in patterns}
    handle = kernel32.OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())

    started = time.monotonic()
    total = 0
    regions = 0
    try:
        address = 0
        maximum = 0x00007FFFFFFFFFFF
        chunk_size = 16 * 1024 * 1024
        while address < maximum:
            info = MEMORY_BASIC_INFORMATION()
            if not kernel32.VirtualQueryEx(
                handle,
                ctypes.c_void_p(address),
                ctypes.byref(info),
                ctypes.sizeof(info),
            ):
                break
            region_base = info.BaseAddress or 0
            region_size = info.RegionSize
            if readable(info) and region_size:
                regions += 1
                overlap = b""
                offset = 0
                while offset < region_size:
                    take = min(chunk_size, region_size - offset)
                    data = read_chunk(handle, region_base + offset, take)
                    total += len(data)
                    if data:
                        scan = overlap + data
                        scan_base = region_base + offset - len(overlap)
                        for name, pattern in patterns.items():
                            if len(hits[name]) >= args.max_hits:
                                continue
                            cursor = 0
                            while len(hits[name]) < args.max_hits:
                                found = scan.find(pattern, cursor)
                                if found < 0:
                                    break
                                absolute = scan_base + found
                                if absolute not in hits[name]:
                                    hits[name].append(absolute)
                                cursor = found + 1
                        overlap = scan[-(maximum_pattern - 1) :]
                    else:
                        overlap = b""
                    offset += take
            next_address = region_base + region_size
            if next_address <= address:
                break
            address = next_address
    finally:
        kernel32.CloseHandle(handle)

    elapsed = time.monotonic() - started
    print(f"SCAN_DONE regions={regions} bytes={total} seconds={elapsed:.2f}")
    for name, addresses in hits.items():
        shown = ", ".join(f"0x{address:X}" for address in addresses)
        print(f"{name}: {shown or '-'}")


if __name__ == "__main__":
    main()
