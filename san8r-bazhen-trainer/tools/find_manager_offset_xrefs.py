from __future__ import annotations

import argparse

import capstone
import pefile
from capstone.x86 import X86_OP_MEM


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe")
    parser.add_argument("offset", type=lambda value: int(value, 0))
    parser.add_argument("--window", type=lambda value: int(value, 0), default=0)
    args = parser.parse_args()

    pe = pefile.PE(args.exe, fast_load=True)
    image_base = pe.OPTIONAL_HEADER.ImageBase
    text = next(section for section in pe.sections if section.Name.rstrip(b"\0") == b".text")
    code = text.get_data()
    code_base = image_base + text.VirtualAddress
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    decoder.detail = True
    decoder.skipdata = True
    hits = []
    for instruction in decoder.disasm(code, code_base):
        if instruction.id == 0:
            continue
        for operand in instruction.operands:
            if operand.type != X86_OP_MEM:
                continue
            displacement = operand.mem.disp
            if abs(displacement - args.offset) <= args.window:
                hits.append((instruction, displacement))
                break
    for instruction, displacement in hits:
        print(
            f"RVA=0x{instruction.address - image_base:X} "
            f"DISP=0x{displacement:X} {instruction.mnemonic} {instruction.op_str}"
        )
    print(f"COUNT={len(hits)}")


if __name__ == "__main__":
    main()
