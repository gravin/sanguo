from __future__ import annotations

import hashlib
import pathlib
import zlib


SOURCE = pathlib.Path(r"D:\game\XD9034\v1.1.0\SAN8R\0010_PK\fixdata.bin")
OUTPUT = pathlib.Path(
    r"C:\Users\gravi\Documents\KoeiTecmo\SAN8R\Codex_Backup_20260829_remove_hatred"
    r"\fixdata.guan_lu_friendly.valid_same_size.bin"
)
EXPECTED_SHA256 = "67B9BE331458A106048BEE8B99B18AA3210927D2D51B75CD12CC66AC12D3ED5B"
HEADER_SIZE = 20
RELATION_OFFSET = 0x24256

LENGTH_EXTRA = [
    0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4,
    5, 5, 5, 5, 0,
]
DIST_EXTRA = [
    0, 0, 0, 0, 1, 1, 2, 2,
    3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13, 0, 0,
]


class BitReader:
    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0

    def bit(self) -> int:
        result = (self.data[self.pos >> 3] >> (self.pos & 7)) & 1
        self.pos += 1
        return result

    def bits(self, count: int) -> int:
        result = 0
        for shift in range(count):
            result |= self.bit() << shift
        return result

    def align(self) -> None:
        self.pos = (self.pos + 7) & ~7


def canonical_decoder(lengths: list[int]):
    max_bits = max(lengths, default=0)
    counts = [0] * (max_bits + 1)
    for length in lengths:
        if length:
            counts[length] += 1
    next_code = [0] * (max_bits + 1)
    code = 0
    for bits in range(1, max_bits + 1):
        code = (code + counts[bits - 1]) << 1
        next_code[bits] = code
    table: dict[tuple[int, int], int] = {}
    for symbol, length in enumerate(lengths):
        if length:
            table[(next_code[length], length)] = symbol
            next_code[length] += 1

    def decode(reader: BitReader) -> int:
        value = 0
        for length in range(1, max_bits + 1):
            # DEFLATE packs ordinary fields least-significant-bit first, but emits
            # Huffman codes most-significant-bit first.
            value = (value << 1) | reader.bit()
            symbol = table.get((value, length))
            if symbol is not None:
                return symbol
        raise ValueError("Invalid Huffman code")

    return decode


def fixed_decoders():
    lit_lengths = [8] * 144 + [9] * 112 + [7] * 24 + [8] * 8
    dist_lengths = [5] * 32
    return canonical_decoder(lit_lengths), canonical_decoder(dist_lengths)


def dynamic_decoders(reader: BitReader):
    hlit = reader.bits(5) + 257
    hdist = reader.bits(5) + 1
    hclen = reader.bits(4) + 4
    order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
    code_lengths = [0] * 19
    for i in range(hclen):
        code_lengths[order[i]] = reader.bits(3)
    decode_length = canonical_decoder(code_lengths)
    lengths: list[int] = []
    total = hlit + hdist
    while len(lengths) < total:
        symbol = decode_length(reader)
        if symbol <= 15:
            lengths.append(symbol)
        elif symbol == 16:
            if not lengths:
                raise ValueError("Repeat code without previous length")
            lengths.extend([lengths[-1]] * (reader.bits(2) + 3))
        elif symbol == 17:
            lengths.extend([0] * (reader.bits(3) + 3))
        elif symbol == 18:
            lengths.extend([0] * (reader.bits(7) + 11))
        else:
            raise ValueError("Invalid code-length symbol")
    if len(lengths) != total:
        raise ValueError("Code-length repeat overflow")
    return canonical_decoder(lengths[:hlit]), canonical_decoder(lengths[hlit:])


def find_final_block(raw: bytes) -> tuple[int, int]:
    reader = BitReader(raw)
    final_header = -1
    while True:
        header = reader.pos
        final = reader.bits(1)
        block_type = reader.bits(2)
        if block_type == 0:
            reader.align()
            length = reader.bits(16)
            inverse = reader.bits(16)
            if (length ^ inverse) != 0xFFFF:
                raise ValueError("Stored-block length check failed")
            reader.pos += length * 8
        elif block_type in (1, 2):
            decode_lit, decode_dist = fixed_decoders() if block_type == 1 else dynamic_decoders(reader)
            while True:
                symbol = decode_lit(reader)
                if symbol < 256:
                    continue
                if symbol == 256:
                    break
                if not 257 <= symbol <= 285:
                    raise ValueError(f"Invalid length symbol {symbol}")
                reader.bits(LENGTH_EXTRA[symbol - 257])
                distance = decode_dist(reader)
                if distance >= len(DIST_EXTRA):
                    raise ValueError(f"Invalid distance symbol {distance}")
                reader.bits(DIST_EXTRA[distance])
        else:
            raise ValueError("Reserved DEFLATE block type")
        if final:
            final_header = header
            break
    return final_header, reader.pos


def get_bits(data: bytes, count: int) -> list[int]:
    return [(data[i >> 3] >> (i & 7)) & 1 for i in range(count)]


def pack_bits(bits: list[int]) -> bytes:
    output = bytearray((len(bits) + 7) // 8)
    for i, bit in enumerate(bits):
        output[i >> 3] |= bit << (i & 7)
    return bytes(output)


source = SOURCE.read_bytes()
source_hash = hashlib.sha256(source).hexdigest().upper()
if source_hash != EXPECTED_SHA256:
    raise SystemExit(f"Unexpected source SHA-256: {source_hash}")

decoded = bytearray(zlib.decompress(source[HEADER_SIZE:]))
if decoded[RELATION_OFFSET : RELATION_OFFSET + 5] != bytes.fromhex("01 93 00 DB 03"):
    raise SystemExit("Expected fixed-hatred record was not found")
decoded[RELATION_OFFSET] = 2

base_payload = zlib.compress(bytes(decoded), level=6)
zlib_header, raw, adler = base_payload[:2], base_payload[2:-4], base_payload[-4:]
final_header, end_bit = find_final_block(raw)
original_raw_size = len(raw)

# Turn the compressor's final block into a non-final block, then add one or more
# empty fixed-Huffman blocks. Each empty block is 10 bits: header 1/01 plus EOB 256.
prefix = get_bits(raw, end_bit)
prefix[final_header] = 0
chosen_raw = None
chosen_count = 0
for count in range(1, 9):
    bits = list(prefix)
    for index in range(count):
        is_final = index == count - 1
        bits.extend([1 if is_final else 0, 1, 0])
        bits.extend([0] * 7)
    candidate_raw = pack_bits(bits)
    if len(zlib_header) + len(candidate_raw) + len(adler) == len(source) - HEADER_SIZE:
        chosen_raw = candidate_raw
        chosen_count = count
        break
if chosen_raw is None:
    raise SystemExit(
        f"Could not reach target payload length; raw={original_raw_size}, end_bit_mod8={end_bit % 8}"
    )

payload = zlib_header + chosen_raw + adler
candidate = source[:HEADER_SIZE] + payload
if len(candidate) != len(source):
    raise SystemExit("Candidate size mismatch")
if zlib.decompress(payload) != bytes(decoded):
    raise SystemExit("Candidate zlib stream did not decode correctly")
obj = zlib.decompressobj()
verified = obj.decompress(payload) + obj.flush()
if obj.unused_data or obj.unconsumed_tail or not obj.eof:
    raise SystemExit("The generated zlib stream is not fully consumed")
if verified != bytes(decoded):
    raise SystemExit("Full-consumption verification failed")

original_decoded = zlib.decompress(source[HEADER_SIZE:])
diffs = [i for i, pair in enumerate(zip(original_decoded, verified)) if pair[0] != pair[1]]
if diffs != [RELATION_OFFSET]:
    raise SystemExit(f"Unexpected decoded differences: {diffs[:20]}")

OUTPUT.parent.mkdir(parents=True, exist_ok=True)
OUTPUT.write_bytes(candidate)
print(f"output={OUTPUT}")
print(f"output_sha256={hashlib.sha256(candidate).hexdigest().upper()}")
print(f"size={len(candidate)} payload={len(payload)} raw={len(chosen_raw)}")
print(f"deflate_end_bit_mod8={end_bit % 8} added_empty_blocks={chosen_count}")
print(f"decoded_diff=0x{RELATION_OFFSET:X}:01->02")
