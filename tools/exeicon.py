"""Write the game's icon (race.bin's icon resource, 32x32) as a PNG scaled up to 256x256: exeicon.py race.bin out.png"""
import sys, struct, zlib, pefile

pe = pefile.PE(sys.argv[1])
icons = {}
for t in pe.DIRECTORY_ENTRY_RESOURCE.entries:
    if t.id == 3:                                           # RT_ICON
        for e in t.directory.entries:
            d = e.directory.entries[0].data.struct
            icons[e.id] = pe.get_data(d.OffsetToData, d.Size)
dib = icons[min(icons)]
hs, w, h2, _, bpp = struct.unpack_from('<IiiHH', dib)
h = h2 // 2
ncol = struct.unpack_from('<I', dib, 32)[0] or (1 << bpp if bpp <= 8 else 0)
pal = [dib[hs + 4*i: hs + 4*i + 3] for i in range(ncol)]          # BGR
xor = hs + 4 * ncol
xstride = ((w * bpp + 31) // 32) * 4
andoff = xor + xstride * h
astride = ((w + 31) // 32) * 4

def px(x, y):                                               # rows are bottom-up
    r = h - 1 - y
    if dib[andoff + r * astride + x // 8] & (0x80 >> (x % 8)): return (0, 0, 0, 0)
    o = xor + r * xstride
    if bpp == 32: b, g, rr, a = dib[o + 4*x: o + 4*x + 4]; return (rr, g, b, a)
    if bpp == 24: b, g, rr = dib[o + 3*x: o + 3*x + 3]; return (rr, g, b, 255)
    v = dib[o + x * bpp // 8]
    i = (v >> (8 - bpp - (x * bpp) % 8)) & ((1 << bpp) - 1)
    b, g, rr = pal[i]; return (rr, g, b, 255)

S = 256 // w
raw = b''.join(b'\0' + b''.join(bytes(px(x // S, y // S)) for x in range(w * S)) for y in range(h * S))
def chunk(k, d): return struct.pack('>I', len(d)) + k + d + struct.pack('>I', zlib.crc32(k + d))
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w*S, h*S, 8, 6, 0, 0, 0))
                              + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))
