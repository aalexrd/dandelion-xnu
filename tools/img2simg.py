#!/usr/bin/env python3
"""Minimal img2simg: raw image -> Android sparse image (v1.0), 4 KiB blocks.

fastboot does not write DONT_CARE chunks: the partition keeps its old contents
(read back as 0xFF on dandelion). So an all-zero block is DONT_CARE only when
the image's HFS+ allocation bitmap says it is free; an allocated one (file
data, the bitmap itself, journal) is a zero FILL chunk. For anything that is
not HFS+ with 4 KiB blocks, every zero block is FILL."""
import struct, sys

BS = 4096
RAW, FILL, DONT_CARE = 0xCAC1, 0xCAC2, 0xCAC3


def hfs_bitmap(f):
    """The allocation bitmap (MSB first, 1 = in use), or None if not usable."""
    f.seek(1024)
    h = f.read(512)
    be = lambda o: struct.unpack('>I', h[o:o + 4])[0]
    if h[:2] not in (b'H+', b'HX') or be(40) != BS:
        return None
    # allocation file fork at 112: size u64, clump u32, blocks u32, 8 extents
    extents = [(be(128 + i * 8), be(132 + i * 8)) for i in range(8)]
    if sum(n for _, n in extents) != be(124):
        return None  # extents overflow: not handled, so treat every block as used
    m = bytearray()
    for start, n in extents:
        f.seek(start * BS)
        m += f.read(n * BS)
    return m, be(44)

def main(src, dst):
    with open(src, 'rb') as f:
        f.seek(0, 2); size = f.tell(); f.seek(0)
        assert size % BS == 0, 'size must be a multiple of 4096'
        bitmap = hfs_bitmap(f)
        f.seek(0)
        total = size // BS
        zero = bytes(BS)
        chunks = []  # (type, nblocks, offset_in_src)
        cur_t, cur_n, cur_off = None, 0, 0
        for i in range(total):
            b = f.read(BS)
            if b != zero:
                t = RAW
            elif bitmap and i < bitmap[1] and not bitmap[0][i >> 3] & 0x80 >> (i & 7):
                t = DONT_CARE
            else:
                t = FILL
            if t == cur_t and cur_n < 0x10000:  # cap raw chunk at 256 MiB
                cur_n += 1
            else:
                if cur_t is not None: chunks.append((cur_t, cur_n, cur_off))
                cur_t, cur_n, cur_off = t, 1, i * BS
        chunks.append((cur_t, cur_n, cur_off))
        with open(dst, 'wb') as o:
            o.write(struct.pack('<IHHHHIIII', 0xED26FF3A, 1, 0, 28, 12, BS, total, len(chunks), 0))
            for t, n, off in chunks:
                data_sz = {RAW: n * BS, FILL: 4, DONT_CARE: 0}[t]
                o.write(struct.pack('<HHII', t, 0, n, 12 + data_sz))
                if t == FILL:
                    o.write(bytes(4))
                elif t == RAW:
                    f.seek(off)
                    left = data_sz
                    while left:
                        buf = f.read(min(left, 1 << 24)); o.write(buf); left -= len(buf)
    raw = sum(n for t, n, _ in chunks if t == RAW)
    fill = sum(n for t, n, _ in chunks if t == FILL)
    print(f'{total} blocks, {len(chunks)} chunks, {raw * BS / 2**30:.2f} GiB data, '
          f'{fill * BS / 2**30:.2f} GiB zero fill')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
