from __future__ import annotations

import argparse

import capstone
import pefile
from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe")
    parser.add_argument("target_rva", type=lambda value: int(value, 0))
    args = parser.parse_args()

    pe = pefile.PE(args.exe, fast_load=True)
    target = pe.OPTIONAL_HEADER.ImageBase + args.target_rva
    text = next(section for section in pe.sections if section.Name.rstrip(b"\0") == b".text")
    data = text.get_data()
    base = pe.OPTIONAL_HEADER.ImageBase + text.VirtualAddress
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    decoder.detail = True
    hits = []
    for instruction in decoder.disasm(data, base):
        for operand in instruction.operands:
            found = None
            if operand.type == X86_OP_MEM and operand.mem.base == X86_REG_RIP:
                found = instruction.address + instruction.size + operand.mem.disp
            elif operand.type == X86_OP_IMM:
                found = operand.imm
            if found == target:
                hits.append(instruction)
                break
    for instruction in hits:
        print(
            f"RVA=0x{instruction.address - pe.OPTIONAL_HEADER.ImageBase:X} "
            f"{instruction.mnemonic} {instruction.op_str}"
        )
    print(f"COUNT={len(hits)}")


if __name__ == "__main__":
    main()
