#!/usr/bin/env python3
"""Makes the Workbench icon PekkaKana2.info: a 64x64 GlowIcon (OS 3.5+)
with 32 colours (one of them transparent), plus a 4 colour planar image
for older Workbenches.

    python tools/make_glowicon.py res/gfx/manual/pekka.png src/amiga/PekkaKana2.info [preview.png]

Needs Pillow.
"""
import struct
import sys
from collections import deque

from PIL import Image, ImageEnhance

SIZE = 64
COLORS = 32                     # including the transparent colour 0
CROP = (46, 50, 201, 205)       # rooster head in res/gfx/manual/pekka.png
STACK = 32768


# ------------------------------------------------------------------ artwork

def is_background(c):
    r, g, b = c
    sky = b > 150 and b >= r + 15 and b >= g - 5 and r + g + b > 420
    light = r + g + b > 600 and abs(r - b) < 40
    yellow = r > 170 and g > 140 and b < 130 and abs(r - g) < 90   # title text
    return sky or light or yellow


def cut_out(img):
    """Transparent background: flood fill from the border over sky colours."""
    rgb = img.convert('RGB')
    w, h = rgb.size
    px = rgb.load()
    bg = [[False] * h for _ in range(w)]
    q = deque()
    for x in range(w):
        q.append((x, 0)); q.append((x, h - 1))
    for y in range(h):
        q.append((0, y)); q.append((w - 1, y))
    while q:
        x, y = q.popleft()
        if x < 0 or y < 0 or x >= w or y >= h or bg[x][y] or not is_background(px[x, y]):
            continue
        bg[x][y] = True
        q.extend(((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)))
    out = rgb.convert('RGBA')
    p = out.load()
    for x in range(w):
        for y in range(h):
            if bg[x][y]:
                p[x, y] = (0, 0, 0, 0)
    return out


def remove_specks(img, min_size=12):
    """Drops small opaque islands (flies, dust) left after the cut out."""
    w, h = img.size
    p = img.load()
    seen = [[False] * h for _ in range(w)]
    for sx in range(w):
        for sy in range(h):
            if seen[sx][sy] or p[sx, sy][3] == 0:
                continue
            comp, q = [], deque([(sx, sy)])
            seen[sx][sy] = True
            while q:
                x, y = q.popleft()
                comp.append((x, y))
                for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                    if 0 <= nx < w and 0 <= ny < h and not seen[nx][ny] and p[nx, ny][3] != 0:
                        seen[nx][ny] = True
                        q.append((nx, ny))
            if len(comp) < min_size:
                for x, y in comp:
                    p[x, y] = (0, 0, 0, 0)
    return img


def make_artwork(src_path):
    src = Image.open(src_path).convert('RGB').crop(CROP)
    art = cut_out(src).resize((SIZE, SIZE), Image.LANCZOS)
    # hard alpha edge: Workbench has one transparent colour, no blending
    p = art.load()
    for x in range(SIZE):
        for y in range(SIZE):
            r, g, b, a = p[x, y]
            p[x, y] = (r, g, b, 255) if a >= 128 else (0, 0, 0, 0)
    art = remove_specks(art)
    rgb = Image.new('RGB', art.size, (0, 0, 0))
    rgb.paste(art, mask=art.split()[3])
    rgb = ImageEnhance.Color(rgb).enhance(1.15)
    return rgb, art.split()[3]


def quantize(rgb, alpha):
    """Palette image: index 0 transparent, 1..COLORS-1 the picture."""
    q = rgb.quantize(colors=COLORS - 1, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG)
    pal = q.getpalette()[:3 * (COLORS - 1)]
    pal += [0] * (3 * (COLORS - 1) - len(pal))
    idx = [i + 1 for i in q.get_flattened_data()]
    for i, a in enumerate(alpha.get_flattened_data()):
        if a == 0:
            idx[i] = 0
    palette = [(0, 0, 0)] + [tuple(pal[i:i + 3]) for i in range(0, len(pal), 3)]
    return idx, palette


# ------------------------------------------------------------------ GlowIcon (IFF FORM ICON)

class BitWriter:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.nbits = 0

    def put(self, value, bits):
        self.acc = (self.acc << bits) | (value & ((1 << bits) - 1))
        self.nbits += bits
        while self.nbits >= 8:
            self.nbits -= 8
            self.out.append((self.acc >> self.nbits) & 0xFF)
        self.acc &= (1 << self.nbits) - 1

    def data(self):
        if self.nbits:
            self.out.append((self.acc << (8 - self.nbits)) & 0xFF)
            self.acc = self.nbits = 0
        return bytes(self.out)


def rle(values, depth):
    """ByteRun1 with 8-bit control codes and `depth`-bit values, as icon.library reads it."""
    bw = BitWriter()
    i, n = 0, len(values)
    while i < n:
        run = 1
        while i + run < n and values[i + run] == values[i] and run < 128:
            run += 1
        if run >= 3:
            bw.put(257 - run, 8)          # -(run-1)
            bw.put(values[i], depth)
            i += run
            continue
        start = i
        while i < n and i - start < 128:
            if i + 2 < n and values[i] == values[i + 1] == values[i + 2]:
                break
            i += 1
        bw.put(i - start - 1, 8)
        for v in values[start:i]:
            bw.put(v, depth)
    return bw.data()


def chunk(cid, data):
    body = cid + struct.pack('>I', len(data)) + data
    return body + (b'\0' if len(data) & 1 else b'')


def imag_chunk(idx, palette, depth):
    image = rle(idx, depth)
    pal = bytes(c for rgb in palette for c in rgb)
    header = struct.pack('>BBBBBBHH',
                         0,                    # transparent colour
                         len(palette) - 1,     # number of colours - 1
                         0x03,                 # has transparent colour, has palette
                         1,                    # image RLE
                         0,                    # palette not compressed
                         depth,
                         len(image) - 1,
                         len(pal) - 1)
    return chunk(b'IMAG', header + image + pal)


def glowicon(idx, palette, sel_palette):
    depth = max(1, (len(palette) - 1).bit_length())
    face = struct.pack('>BBBBH', SIZE - 1, SIZE - 1, 0x01, 0x11, len(palette) * 3 - 1)  # frameless
    body = b'ICON' + chunk(b'FACE', face) + imag_chunk(idx, palette, depth) + imag_chunk(idx, sel_palette, depth)
    return b'FORM' + struct.pack('>I', len(body)) + body


# ------------------------------------------------------------------ classic image (OS 2/3.0)

WB_PALETTE = [(170, 170, 170), (0, 0, 0), (255, 255, 255), (102, 136, 187)]


def planar_image(rgb, alpha, darken=False):
    """4 colour planar Image struct + data, nearest Workbench colour per pixel."""
    w = h = SIZE
    words = (w + 15) // 16
    planes = [bytearray(words * 2 * h) for _ in range(2)]
    px = rgb.load()
    a = alpha.load()
    for y in range(h):
        for x in range(w):
            if a[x, y] == 0:
                c = 0
            else:
                r, g, b = px[x, y]
                if darken:
                    r, g, b = r * 3 // 4, g * 3 // 4, b * 3 // 4
                c = min(range(1, 4), key=lambda i: sum((u - v) ** 2 for u, v in zip((r, g, b), WB_PALETTE[i])))
            for p in range(2):
                if c & (1 << p):
                    planes[p][y * words * 2 + x // 8] |= 0x80 >> (x % 8)
    header = struct.pack('>hhhhhIBBI', 0, 0, w, h, 2, 1, 3, 0, 0)
    return header + bytes(planes[0]) + bytes(planes[1])


def disk_object(normal, selected, tool_types):
    gadget = struct.pack('>IhhhhHHHIIIIIHI',
                         0, 0, 0, SIZE, SIZE + 1,
                         0x0006,               # GFLG_GADGIMAGE | GFLG_GADGHIMAGE
                         0x0003,               # RELVERIFY | GADGIMMEDIATE
                         0x0001,               # BOOLGADGET
                         1, 1,                 # GadgetRender, SelectRender present
                         0, 0, 0, 0,
                         1)                    # UserData: revision 1 (OS 2.0+)
    tt_ptr = 1 if tool_types else 0
    head = struct.pack('>HH', 0xE310, 1) + gadget + struct.pack('>BBIIiiIII',
                       3, 0,                   # WBTOOL
                       0,                      # DefaultTool
                       tt_ptr,
                       -0x80000000, -0x80000000,   # NO_ICON_POSITION
                       0, 0,                   # DrawerData, ToolWindow
                       STACK)
    data = head + normal + selected
    if tool_types:
        data += struct.pack('>I', (len(tool_types) + 1) * 4)
        for t in tool_types:
            s = t.encode('latin-1') + b'\0'
            data += struct.pack('>I', len(s)) + s
    return data


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    rgb, alpha = make_artwork(sys.argv[1])
    idx, palette = quantize(rgb, alpha)
    selected = [palette[0]] + [tuple(min(255, c * 5 // 4 + 24) for c in rgb_) for rgb_ in palette[1:]]

    info = disk_object(planar_image(rgb, alpha), planar_image(rgb, alpha, darken=True), [])
    info += glowicon(idx, palette, selected)

    with open(sys.argv[2], 'wb') as f:
        f.write(info)

    preview = Image.new('P', (SIZE, SIZE))
    preview.putpalette([c for rgb_ in palette for c in rgb_])
    preview.putdata(idx)
    if len(sys.argv) > 3:
        preview.save(sys.argv[3], transparency=0)
    print('%s: %d bytes, %d colours' % (sys.argv[2], len(info), len(palette)))


if __name__ == '__main__':
    main()
