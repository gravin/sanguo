from __future__ import annotations

import hashlib
import pathlib
import zlib


SOURCE = pathlib.Path(r"D:\game\XD9034\v1.1.0\SAN8R\0010_PK\fixdata.bin")
OUTPUT = pathlib.Path(
    r"C:\Users\gravi\Documents\KoeiTecmo\SAN8R\Codex_Backup_20260829_remove_hatred"
    r"\fixdata.guan_lu_friendly.same_size.bin"
)
EXPECTED_SHA256 = "67B9BE331458A106048BEE8B99B18AA3210927D2D51B75CD12CC66AC12D3ED5B"
HEADER_SIZE = 20
RELATION_OFFSET = 0x24256
OLD_RECORD = bytes.fromhex("01 93 00 DB 03")
NEW_RECORD = bytes.fromhex("02 93 00 DB 03")


source = SOURCE.read_bytes()
source_hash = hashlib.sha256(source).hexdigest().upper()
if source_hash != EXPECTED_SHA256:
    raise SystemExit(f"Unexpected source SHA-256: {source_hash}")

decoded = bytearray(zlib.decompress(source[HEADER_SIZE:]))
if decoded[RELATION_OFFSET : RELATION_OFFSET + 5] != OLD_RECORD:
    raise SystemExit("The expected Guan Yu -> Lu Bu fixed-hatred record was not found")

decoded[RELATION_OFFSET : RELATION_OFFSET + 5] = NEW_RECORD
payload = zlib.compress(bytes(decoded), level=6)
padding_size = len(source) - HEADER_SIZE - len(payload)
if padding_size < 0:
    raise SystemExit(f"Patched payload grew by {-padding_size} bytes")

# The original loader is given the file as a bounded buffer. Standard zlib streams
# permit bytes after the end marker; retain the exact container length so the game
# archive's size table remains valid.
candidate = source[:HEADER_SIZE] + payload + (b"\x00" * padding_size)
if len(candidate) != len(source):
    raise SystemExit("Candidate size mismatch")

obj = zlib.decompressobj()
verified = obj.decompress(candidate[HEADER_SIZE:]) + obj.flush()
if verified != bytes(decoded):
    raise SystemExit("Candidate decompression verification failed")
if len(obj.unused_data) != padding_size:
    raise SystemExit("Trailing-padding verification failed")

original_decoded = zlib.decompress(source[HEADER_SIZE:])
diffs = [i for i, (a, b) in enumerate(zip(original_decoded, verified)) if a != b]
if diffs != [RELATION_OFFSET]:
    raise SystemExit(f"Unexpected decoded differences: {diffs[:20]}")

OUTPUT.parent.mkdir(parents=True, exist_ok=True)
OUTPUT.write_bytes(candidate)
print(f"source_sha256={source_hash}")
print(f"output={OUTPUT}")
print(f"output_sha256={hashlib.sha256(candidate).hexdigest().upper()}")
print(f"source_size={len(source)} candidate_size={len(candidate)}")
print(f"payload_size={len(payload)} trailing_padding={padding_size}")
print(f"decoded_diff=0x{RELATION_OFFSET:X}:01->02")
