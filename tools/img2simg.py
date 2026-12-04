#!/usr/bin/env python3
"""Minimal img2simg: raw image -> Android sparse image (v1.0), 4 KiB blocks.
All-zero blocks become DONT_CARE chunks; everything else RAW chunks."""
import struct, sys

BS = 4096
RAW, DONT_CARE = 0xCAC1, 0xCAC3

def main(src, dst):
    with open(src, 'rb') as f:
        f.seek(0, 2); size = f.tell(); f.seek(0)
        assert size % BS == 0, 'size must be a multiple of 4096'
        total = size // BS
        zero = bytes(BS)
        chunks = []  # (type, nblocks, offset_in_src)
        cur_t, cur_n, cur_off = None, 0, 0
        for i in range(total):
            b = f.read(BS)
            t = DONT_CARE if b == zero else RAW
            if t == cur_t and cur_n < 0x10000:  # cap raw chunk at 256 MiB
                cur_n += 1
            else:
                if cur_t is not None: chunks.append((cur_t, cur_n, cur_off))
                cur_t, cur_n, cur_off = t, 1, i * BS
        chunks.append((cur_t, cur_n, cur_off))
        with open(dst, 'wb') as o:
            o.write(struct.pack('<IHHHHIIII', 0xED26FF3A, 1, 0, 28, 12, BS, total, len(chunks), 0))
            for t, n, off in chunks:
                data_sz = n * BS if t == RAW else 0
                o.write(struct.pack('<HHII', t, 0, n, 12 + data_sz))
                if t == RAW:
                    f.seek(off)
                    left = data_sz
                    while left:
                        buf = f.read(min(left, 1 << 24)); o.write(buf); left -= len(buf)
    raw = sum(n for t, n, _ in chunks if t == RAW)
    print(f'{total} blocks, {len(chunks)} chunks, {raw * BS / 2**30:.2f} GiB data')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
