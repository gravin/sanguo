from __future__ import annotations

import argparse
import ctypes
import struct
import time
from ctypes import wintypes


PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
MEM_COMMIT = 0x1000
MEM_PRIVATE = 0x20000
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
kernel32.ReadProcessMemory.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    wintypes.LPVOID,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
)
kernel32.ReadProcessMemory.restype = wintypes.BOOL
kernel32.VirtualQueryEx.argtypes = (
    wintypes.HANDLE,
    wintypes.LPCVOID,
    ctypes.POINTER(MEMORY_BASIC_INFORMATION),
    ctypes.c_size_t,
)
kernel32.VirtualQueryEx.restype = ctypes.c_size_t


RECORDS = [
    (2, 147, 656),
    (2, 147, 952),
    (1, 147, 987),
    (2, 147, 2016),
    (2, 147, 2071),
    (2, 147, 2072),
]


def build_patterns() -> dict[str, bytes]:
    patterns: dict[str, bytes] = {}
    patterns["packed_type8_s16_t16"] = b"".join(
        struct.pack("<BHH", kind, source, target)
        for kind, source, target in RECORDS
    )
    patterns["aos8_type32_s16_t16"] = b"".join(
        struct.pack("<IHH", kind, source, target)
        for kind, source, target in RECORDS
    )
    patterns["aos8_s16_t16_type32"] = b"".join(
        struct.pack("<HHI", source, target, kind)
        for kind, source, target in RECORDS
    )
    patterns["aos12_type32_s32_t32"] = b"".join(
        struct.pack("<III", kind, source, target)
        for kind, source, target in RECORDS
    )
    patterns["aos12_s32_t32_type32"] = b"".join(
        struct.pack("<III", source, target, kind)
        for kind, source, target in RECORDS
    )
    patterns["aos16_type32_s32_t32"] = b"".join(
        struct.pack("<IIII", kind, source, target, 0)
        for kind, source, target in RECORDS
    )
    patterns["aos16_s32_t32_type32"] = b"".join(
        struct.pack("<IIII", source, target, kind, 0)
        for kind, source, target in RECORDS
    )
    patterns["targets16"] = b"".join(
        struct.pack("<H", target) for _, _, target in RECORDS
    )
    patterns["targets32"] = b"".join(
        struct.pack("<I", target) for _, _, target in RECORDS
    )
    kind, source, target = RECORDS[2]
    patterns["guan_lu_packed_type_s_t"] = struct.pack(
        "<BHH", kind, source, target
    )
    patterns["guan_lu_packed_s_t_type"] = struct.pack(
        "<HHB", source, target, kind
    )
    patterns["guan_lu_aos8_type_s_t"] = struct.pack(
        "<IHH", kind, source, target
    )
    patterns["guan_lu_aos8_s_t_type"] = struct.pack(
        "<HHI", source, target, kind
    )
    patterns["guan_lu_aos12_type_s_t"] = struct.pack(
        "<III", kind, source, target
    )
    patterns["guan_lu_aos12_s_t_type"] = struct.pack(
        "<III", source, target, kind
    )
    patterns["guan_lu_pair16"] = struct.pack("<HH", source, target)
    patterns["guan_lu_pair32"] = struct.pack("<II", source, target)
    patterns["lu_guan_pair16"] = struct.pack("<HH", target, source)
    patterns["lu_guan_pair32"] = struct.pack("<II", target, source)
    return patterns


def readable(info: MEMORY_BASIC_INFORMATION) -> bool:
    return (
        info.State == MEM_COMMIT
        and info.Type == MEM_PRIVATE
        and not (info.Protect & PAGE_GUARD)
        and (info.Protect & 0xFF) != PAGE_NOACCESS
        and info.Protect != 0
    )


def read_chunk(handle: int, address: int, size: int) -> bytes:
    buffer = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle, ctypes.c_void_p(address), buffer, size, ctypes.byref(got)
    ):
        return b""
    return buffer.raw[: got.value]


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("--start", type=lambda value: int(value, 0), default=0)
    parser.add_argument(
        "--end", type=lambda value: int(value, 0), default=0x00007FFFFFFFFFFF
    )
    parser.add_argument("--map-only", action="store_true")
    parser.add_argument("--dump", action="append", type=lambda value: int(value, 0))
    parser.add_argument("--dump-before", type=lambda value: int(value, 0), default=0x80)
    parser.add_argument("--dump-size", type=lambda value: int(value, 0), default=0x200)
    args = parser.parse_args()
    patterns = build_patterns()
    max_pattern = max(map(len, patterns.values()))
    hits: dict[str, list[int]] = {name: [] for name in patterns}

    handle = kernel32.OpenProcess(
        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())

    if args.dump:
        try:
            for requested in args.dump:
                dump_start = requested - args.dump_before
                data = read_chunk(handle, dump_start, args.dump_size)
                print(f"DUMP REQUESTED=0x{requested:X} START=0x{dump_start:X}")
                for offset in range(0, len(data), 16):
                    raw = data[offset : offset + 16]
                    hex_text = " ".join(f"{byte:02X}" for byte in raw)
                    print(f"0x{dump_start + offset:X}: {hex_text}")
        finally:
            kernel32.CloseHandle(handle)
        return

    started = time.monotonic()
    total = 0
    regions = 0
    try:
        address = args.start
        maximum = args.end
        chunk_size = 16 * 1024 * 1024
        while address < maximum:
            info = MEMORY_BASIC_INFORMATION()
            queried = kernel32.VirtualQueryEx(
                handle,
                ctypes.c_void_p(address),
                ctypes.byref(info),
                ctypes.sizeof(info),
            )
            if not queried:
                break
            region_base = info.BaseAddress or 0
            region_size = info.RegionSize
            if readable(info) and region_size:
                regions += 1
                if args.map_only:
                    print(
                        f"REGION BASE=0x{region_base:X} SIZE=0x{region_size:X} "
                        f"PROTECT=0x{info.Protect:X} TYPE=0x{info.Type:X}"
                    )
                    next_address = region_base + region_size
                    if next_address <= address:
                        break
                    address = next_address
                    continue
                scan_region_start = max(region_base, args.start)
                scan_region_end = min(region_base + region_size, args.end)
                scan_region_size = max(0, scan_region_end - scan_region_start)
                overlap = b""
                offset = 0
                while offset < scan_region_size:
                    take = min(chunk_size, scan_region_size - offset)
                    data = read_chunk(handle, scan_region_start + offset, take)
                    if not data:
                        overlap = b""
                        offset += take
                        continue
                    total += len(data)
                    scan = overlap + data
                    scan_base = scan_region_start + offset - len(overlap)
                    for name, pattern in patterns.items():
                        cursor = 0
                        while True:
                            found = scan.find(pattern, cursor)
                            if found < 0:
                                break
                            absolute = scan_base + found
                            if absolute not in hits[name]:
                                hits[name].append(absolute)
                            cursor = found + 1
                    overlap = scan[-(max_pattern - 1) :]
                    offset += take
            next_address = region_base + region_size
            if next_address <= address:
                break
            address = next_address
    finally:
        kernel32.CloseHandle(handle)

    elapsed = time.monotonic() - started
    print(
        f"SCAN_DONE PID={args.pid} REGIONS={regions} "
        f"BYTES={total} SECONDS={elapsed:.2f}"
    )
    for name, addresses in hits.items():
        shown = ",".join(f"0x{address:X}" for address in addresses[:20])
        print(f"{name} COUNT={len(addresses)} HITS={shown}")


if __name__ == "__main__":
    main()
