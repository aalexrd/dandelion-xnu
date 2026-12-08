# shot.c output (a job's log) to PNG: topng.py <log> <out.png>
import sys, zlib, struct
d = open(sys.argv[1], 'rb').read()
i = d.index(b'SHOT ')
j = d.index(b'\n', i)
w, h = map(int, d[i+5:j].split())
p = d[j+1:j+1+w*h*4]
assert len(p) == w*h*4, 'short picture: %d' % len(p)
raw = bytearray()
for y in range(h):
    raw.append(0)
    row = p[y*w*4:(y+1)*w*4]
    out = bytearray(w*3)
    out[0::3], out[1::3], out[2::3] = row[2::4], row[1::4], row[0::4]
    raw += out
def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b''))
