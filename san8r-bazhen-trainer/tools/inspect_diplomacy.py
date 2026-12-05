"""Read-only SAN8RPK v1.1.0 diplomacy inspection; never requests write access."""
import argparse
import struct
from dump_officers import kernel32, read_exact, extract_name


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('pid', type=int)
    parser.add_argument('base', type=lambda s: int(s, 0))
    parser.add_argument('--address', type=lambda s: int(s, 0))
    parser.add_argument('--size', type=lambda s: int(s, 0), default=0x998)
    parser.add_argument('--code-rva', type=lambda s: int(s, 0))
    parser.add_argument('--find-displacement', type=lambda s: int(s, 0))
    parser.add_argument('--cities', action='store_true', help='Read-only border check (safe alliance >3 months)')
    args = parser.parse_args()
    handle = kernel32.OpenProcess(0x410, False, args.pid)
    if not handle:
        raise RuntimeError('Cannot open game for read-only inspection')
    try:
        read = lambda address, size: read_exact(handle, address, size)
        u64 = lambda address: struct.unpack('<Q', read(address, 8))[0]
        if args.code_rva is not None:
            import capstone
            from capstone.x86 import X86_OP_MEM
            decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
            decoder.detail = True
            decoder.skipdata = True
            code = read(args.base + args.code_rva, args.size)
            instructions = list(decoder.disasm(code, args.base + args.code_rva))
            shown = set()
            for index, instruction in enumerate(instructions):
                if args.find_displacement is not None and not (
                    instruction.id and any(op.type == X86_OP_MEM and
                    op.mem.disp == args.find_displacement for op in instruction.operands)
                ):
                    continue
                for context in range(max(0, index-7), min(len(instructions), index+8)):
                    if context not in shown:
                        shown.add(context)
                        ins = instructions[context]
                        print(f'{ins.address-args.base:#x} {ins.mnemonic} {ins.op_str}')
                if args.find_displacement is not None:
                    print()
            return
        manager = u64(args.base + 0x2E65AF8)
        player = u64(manager + 0xD0)
        force = u64(player + 0x18)
        print(f'MANAGER={manager:#x} PLAYER={player:#x} FORCE={force:#x}')
        table = read(manager + 0x21BDD8, 0x1450 * 8)
        forces = {}
        for ptr, in struct.iter_unpack('<Q', table):
            if not ptr:
                continue
            data = read(ptr, 0x3D0)
            fp = struct.unpack_from('<Q', data, 0x18)[0]
            if fp and fp not in forces:
                ruler = u64(fp + 0xC0)
                fd = read(fp, 0x20)
                name = extract_name(read(ruler, 0x3D0)) if ruler else '-'
                forces[fp] = name
                print(f'FORCE {fp:#x} ID={fd[8]} '
                      f'RULER={name} VT_RVA={u64(fp)-args.base:#x}')
        player_id = read(force + 8, 1)[0]
        own = read(force, 0x1C2)
        for fp, name in forces.items():
            other = read(fp, 0x1C2)
            fid = other[8]
            print(f'DIPLOMACY {fid} {name}: friendship={own[0xD0+fid]} '
                  f'months={own[0x149+fid]} reverse={other[0x149+player_id]}')
        if args.cities:
            cities = {}
            pointers = list(struct.iter_unpack('<Q', read(manager + 0x5467F0, 52 * 8)))
            for cid, (pointer,) in enumerate(pointers):
                raw = read(pointer, 0x2A0)
                administration = struct.unpack_from('<Q', raw, 0x90)[0]
                owner = u64(administration + 0x10) if administration else 0
                neighbors = [p for p, in struct.iter_unpack('<Q', raw[0x20:0x50]) if p]
                cities[pointer] = (cid, owner, neighbors)
            for cid, owner, neighbors in cities.values():
                if not cid or owner != force:
                    continue
                friendly = enemy = foreign = 0
                descriptions = []
                for pointer in neighbors:
                    nid, nforce, _ = cities[pointer]
                    if not nforce:
                        continue
                    months = own[0x149 + read(nforce + 8, 1)[0]] if nforce != force else None
                    safe = nforce == force or months > 3
                    friendly += safe
                    enemy += not safe
                    foreign += nforce != force
                    descriptions.append(f'{nid}:{forces.get(nforce, "?")}({months if months is not None else "own"})')
                print(f'CITY id={cid} friendly={friendly} enemy={enemy} old_enemy={foreign} '
                      f'neighbors={",".join(descriptions)}')
        address = args.address or force
        data = read(address, args.size)
        for offset in range(0, len(data), 16):
            chunk = data[offset:offset+16]
            if not any(chunk):
                continue
            pointers = [forces.get(v, '') for v, in struct.iter_unpack('<Q', chunk)] if len(chunk) == 16 else []
            print(f'+{offset:04x} {chunk.hex(" ")} {" ".join(pointers)}')
    finally:
        kernel32.CloseHandle(handle)


if __name__ == '__main__':
    main()
