from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes


PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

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


def read(handle: int, address: int, size: int) -> bytes:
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
    parser.add_argument("start", type=lambda value: int(value, 0))
    parser.add_argument("end", type=lambda value: int(value, 0))
    parser.add_argument("hex_pattern")
    parser.add_argument("--max-hits", type=int, default=100)
    parser.add_argument(
        "--summarize-runs",
        type=lambda value: int(value, 0),
        metavar="STEP",
        help="summarize consecutive hits separated by STEP bytes",
    )
    args = parser.parse_args()
    pattern = bytes.fromhex(args.hex_pattern)

    handle = kernel32.OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        chunk_size = 16 * 1024 * 1024
        overlap = b""
        address = args.start
        hits: list[int] = []
        while address < args.end and len(hits) < args.max_hits:
            size = min(chunk_size, args.end - address)
            data = read(handle, address, size)
            if data:
                scan = overlap + data
                scan_base = address - len(overlap)
                cursor = 0
                while len(hits) < args.max_hits:
                    found = scan.find(pattern, cursor)
                    if found < 0:
                        break
                    hits.append(scan_base + found)
                    cursor = found + 1
                overlap = scan[-max(0, len(pattern) - 1) :]
            else:
                overlap = b""
            address += size
    finally:
        kernel32.CloseHandle(handle)
    if args.summarize_runs:
        runs: list[tuple[int, int]] = []
        for hit in hits:
            if runs and hit == runs[-1][1] + args.summarize_runs:
                runs[-1] = (runs[-1][0], hit)
            else:
                runs.append((hit, hit))
        print(f"HITS={len(hits)} RUNS={len(runs)}")
        for start, end in runs:
            count = (end - start) // args.summarize_runs + 1
            print(f"0x{start:X}-0x{end:X} count={count}")
    else:
        print(f"HITS={len(hits)} " + ",".join(f"0x{hit:X}" for hit in hits))


if __name__ == "__main__":
    main()
