"""只读定位《三国志8 REMAKE PK》武将隐藏“相性”字段。

这个脚本不会写游戏内存。它先按中文姓名找到正在运行的武将对象，再比较
若干已知武将的传统相性值。既检查 0x3D0 字节运行时对象，也检查运行时对象
中每个看起来像指针的成员所指向的前 0x500 字节。

用多个分属不同相性圈的样本共同定位，是为了排除“某个普通字节刚好等于
75”一类巧合。正式修改器只会采用经过多样本和全表范围复核的唯一结果。
"""

from __future__ import annotations

import argparse
import ctypes
import struct
from ctypes import wintypes


PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MANAGER_GLOBAL_RVA = 0x2E65AF8
OFFICER_TABLE_OFFSET = 0x21BDD8
OFFICER_CAPACITY = 0x1450
OFFICER_SIZE = 0x3D0
NAME_OFFSET = 0x398
POINTEE_SIZE = 0x500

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


def read_exact(handle: int, address: int, size: int) -> bytes:
    buffer = ctypes.create_string_buffer(size)
    transferred = ctypes.c_size_t()
    if not kernel32.ReadProcessMemory(
        handle,
        ctypes.c_void_p(address),
        buffer,
        size,
        ctypes.byref(transferred),
    ) or transferred.value != size:
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer.raw


def decode_name(runtime: bytes) -> str:
    raw = (
        runtime[NAME_OFFSET:OFFICER_SIZE]
        .decode("utf-16le", errors="ignore")
        .split("\0", 1)[0]
    )
    # 运行时名称同时夹有检索用拼音，例如“liu1刘bei备”。正式修改器也采用
    # 同样的 CJK 过滤规则，所以研究脚本必须先还原界面实际显示的中文名。
    filtered = "".join(
        character
        for character in raw
        if "\u3400" <= character <= "\u9fff"
        or "\uf900" <= character <= "\ufaff"
    )
    return filtered or raw


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("module_base", type=lambda value: int(value, 0))
    parser.add_argument(
        "samples",
        nargs="+",
        help="中文姓名:传统相性值，例如 刘备:75 曹操:25 孙权:125",
    )
    args = parser.parse_args()
    expected = {
        item.rsplit(":", 1)[0]: int(item.rsplit(":", 1)[1])
        for item in args.samples
    }

    handle = kernel32.OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid
    )
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        manager = struct.unpack(
            "<Q", read_exact(handle, args.module_base + MANAGER_GLOBAL_RVA, 8)
        )[0]
        table = read_exact(
            handle, manager + OFFICER_TABLE_OFFSET, OFFICER_CAPACITY * 8
        )
        rows: dict[str, tuple[int, int, bytes]] = {}
        discovered: list[tuple[int, str, bytes]] = []
        for officer_id in range(OFFICER_CAPACITY):
            address = struct.unpack_from("<Q", table, officer_id * 8)[0]
            if not address:
                continue
            try:
                runtime = read_exact(handle, address, OFFICER_SIZE)
            except OSError:
                continue
            name = decode_name(runtime)
            if name:
                discovered.append((officer_id, name, runtime))
            if name in expected:
                rows[name] = (officer_id, address, runtime)
        missing = sorted(set(expected) - set(rows))
        if missing:
            print(
                f"decoded {len(discovered)} names; first 20: "
                f"{[(officer_id, name) for officer_id, name, _ in discovered[:20]]}"
            )
            raise RuntimeError(f"当前武将表找不到样本：{', '.join(missing)}")
        for name, (officer_id, address, _) in rows.items():
            print(
                f"sample {name}: id={officer_id} address=0x{address:X} "
                f"expected={expected[name]}"
            )

        runtime_hits = [
            offset
            for offset in range(OFFICER_SIZE)
            if all(runtime[offset] == expected[name] for name, (_, _, runtime) in rows.items())
        ]
        print(
            "runtime u8 hits:",
            " ".join(f"+0x{offset:X}" for offset in runtime_hits) or "-",
        )
        for offset in runtime_hits:
            values = [runtime[offset] for _, _, runtime in discovered]
            invalid = sum(value > 149 for value in values)
            print(
                f"  +0x{offset:X} full table: min={min(values)} max={max(values)} "
                f"values-over-149={invalid}/{len(values)}"
            )

        pointer_hits: list[str] = []
        for outer in range(0, OFFICER_SIZE - 7, 8):
            pointed: dict[str, bytes] = {}
            try:
                for name, (_, _, runtime) in rows.items():
                    address = struct.unpack_from("<Q", runtime, outer)[0]
                    if not 0x10000 <= address <= 0x00007FFFFFFFFFFF:
                        raise ValueError
                    pointed[name] = read_exact(handle, address, POINTEE_SIZE)
            except (OSError, ValueError):
                continue
            for inner in range(POINTEE_SIZE):
                if all(data[inner] == expected[name] for name, data in pointed.items()):
                    pointer_hits.append(f"[+0x{outer:X}]+0x{inner:X}:u8")
        print("pointer hits:", " ".join(pointer_hits) or "-")
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    main()
