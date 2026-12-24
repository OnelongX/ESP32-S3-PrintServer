# Writes inflate_comp.bin / inflate_raw.bin for host/pdf_inflate_host.c:
# inputs that between them exercise stored, fixed and dynamic Huffman blocks,
# long matches and distances near the 32 KiB window limit.
import random
import struct
import zlib

random.seed(20261223)
records = []


def add(data, level):
    records.append((data, zlib.compress(data, level)))


# incompressible: stored blocks at level 0, dynamic blocks at level 9
for n in (0, 1, 7, 4096, 70000):
    blob = bytes(random.getrandbits(8) for _ in range(n))
    add(blob, 0)
    add(blob, 9)

# highly repetitive: long matches and far back-references
for n in (10, 1000, 40000, 200000):
    add(b"A" * n, 6)
    add((b"the quick brown fox jumps over the lazy dog " * (n // 44 + 1))[:n], 9)

# mixed content with a large window
blob = bytearray()
for i in range(60000):
    blob += bytes([i & 0xFF, (i >> 8) & 0xFF, random.getrandbits(8)])
add(bytes(blob), 6)

# text-like data
words = [b"alpha", b"beta", b"gamma", b"delta", b"epsilon", b"zeta"]
text = b" ".join(random.choice(words) for _ in range(20000))
add(text, 6)
add(text, 1)

comp = bytearray()
raw = bytearray()
for data, c in records:
    comp += struct.pack("<II", len(data), len(c)) + c
    raw += data

open("inflate_comp.bin", "wb").write(comp)
open("inflate_raw.bin", "wb").write(raw)
print("records:", len(records), "compressed:", len(comp), "raw:", len(raw))
