from __future__ import annotations

import argparse
import pathlib

import capstone
import pefile


parser = argparse.ArgumentParser()
parser.add_argument("rva", type=lambda value: int(value, 0))
parser.add_argument("--before", type=lambda value: int(value, 0), default=0x100)
parser.add_argument("--after", type=lambda value: int(value, 0), default=0x300)
args = parser.parse_args()

path = pathlib.Path(r"D:\game\XD9034\v1.1.0\SAN8R\SAN8RPK.exe")
pe = pefile.PE(str(path), fast_load=True)
image_base = pe.OPTIONAL_HEADER.ImageBase
start_rva = max(0, args.rva - args.before)
size = args.before + args.after
offset = pe.get_offset_from_rva(start_rva)
data = path.read_bytes()[offset : offset + size]

decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
decoder.detail = True
for instruction in decoder.disasm(data, image_base + start_rva):
    rva = instruction.address - image_base
    marker = "=>" if rva <= args.rva < rva + instruction.size else "  "
    raw = instruction.bytes.hex(" ").upper()
    print(f"{marker} RVA+0x{rva:08X}  {raw:<36} {instruction.mnemonic:<9} {instruction.op_str}")
