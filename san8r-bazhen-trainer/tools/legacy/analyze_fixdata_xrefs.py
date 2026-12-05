from __future__ import annotations

from pathlib import Path

import capstone
import pefile
from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP


EXE = Path(r"D:\game\XD9034\v1.1.0\SAN8R\SAN8RPK.exe")
NEEDLES = (b"0010_PK/fixdata.bin", b"SN8RSVD_VER0000")


def main() -> None:
    pe = pefile.PE(str(EXE), fast_load=True)
    image_base = pe.OPTIONAL_HEADER.ImageBase
    data = EXE.read_bytes()
    targets: dict[int, bytes] = {}
    for needle in NEEDLES:
        start = 0
        while True:
            offset = data.find(needle, start)
            if offset < 0:
                break
            rva = pe.get_rva_from_offset(offset)
            targets[image_base + rva] = needle
            print(f"needle={needle!r} file=0x{offset:X} rva=0x{rva:X} va=0x{image_base + rva:X}")
            start = offset + 1

    text = next(section for section in pe.sections if section.Name.rstrip(b"\0") == b".text")
    text_bytes = text.get_data()
    text_va = image_base + text.VirtualAddress
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    refs: list[tuple[int, int]] = []
    for insn in md.disasm(text_bytes, text_va):
        for operand in insn.operands:
            target = None
            if operand.type == X86_OP_MEM and operand.mem.base == X86_REG_RIP:
                target = insn.address + insn.size + operand.mem.disp
            elif operand.type == X86_OP_IMM:
                target = operand.imm
            if target in targets:
                refs.append((insn.address, target))
                print(
                    f"xref=0x{insn.address:X} -> 0x{target:X} {targets[target]!r}: "
                    f"{insn.mnemonic} {insn.op_str}"
                )

    for ref, target in refs:
        print(f"\n--- around xref 0x{ref:X} to {targets[target]!r} ---")
        start_va = ref - 0x80
        start_off = start_va - text_va
        code = text_bytes[start_off : start_off + 0x180]
        for insn in md.disasm(code, start_va):
            marker = ">>" if insn.address == ref else "  "
            print(f"{marker} 0x{insn.address:X}: {insn.mnemonic:<8} {insn.op_str}")


if __name__ == "__main__":
    main()
