#!/usr/bin/env python3
"""Convert binary PPM (P6) files to PNG using only the stdlib (zlib).

    python3 hosttest/ppm2png.py [--x2 | --board] FILE.ppm...

--x2 doubles every pixel; --board shows the picture as the display does
(pico_shared's HSTX driver, stretch35_line): every 3 pixels as 5 (2, 2, 1),
every row twice, the 384x224 picture as 640x448; the upright view of a
vertical game, 224x384 (cps_host --view upright), as 374x480, its rows
scaled to the 480 lines and blended as the driver does (hstx_scale_row)."""
import struct, sys, zlib, glob, os

def read_ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'P6'):
        raise ValueError('not P6')
    # header: P6\n<w> <h>\n255\n
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3][:w * h * 3]

def write_png(path, w, h, rgb):
    def chunk(tag, payload):
        return (struct.pack('>I', len(payload)) + tag + payload +
                struct.pack('>I', zlib.crc32(tag + payload) & 0xFFFFFFFF))
    raw = b''.join(b'\x00' + rgb[y*w*3:(y+1)*w*3] for y in range(h))
    png = (b'\x89PNG\r\n\x1a\n' +
           chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
           chunk(b'IDAT', zlib.compress(raw, 6)) +
           chunk(b'IEND', b''))
    with open(path, 'wb') as f:
        f.write(png)

def double(w, h, rgb):
    rows = []
    for y in range(h):
        line = rgb[y * w * 3:(y + 1) * w * 3]
        wide = b''.join(line[x * 3:x * 3 + 3] * 2 for x in range(w))
        rows.append(wide)
        rows.append(wide)
    return 2 * w, 2 * h, b''.join(rows)

def board(w, h, rgb):
    def widen(line):
        px = [line[x * 3:x * 3 + 3] for x in range(w)]
        return b''.join(px[x] * (1 if x % 3 == 2 else 2) for x in range(w))
    rows = []
    if 2 * h <= 480:
        for y in range(h):
            wide = widen(rgb[y * w * 3:(y + 1) * w * 3])
            rows.append(wide)
            rows.append(wide)
        return len(rows[0]) // 3, 2 * h, b''.join(rows)
    lines = 480
    for line in range(lines):
        # hstx_scale_row: the row, and the next one's weight in quarters
        start = line * h
        row = start // lines
        end, boundary = start + h, (row + 1) * lines
        q = ((end - boundary) * 4 + h // 2) // h if end > boundary else 0
        if q == 4:
            row, q = row + 1, 0
        a = rgb[row * w * 3:(row + 1) * w * 3]
        if q:
            b = rgb[(row + 1) * w * 3:(row + 2) * w * 3]
            a = bytes((a[i] * (4 - q) + b[i] * q) // 4 for i in range(w * 3))
        rows.append(widen(a))
    return len(rows[0]) // 3, lines, b''.join(rows)

args = sys.argv[1:]
x2 = '--x2' in args
brd = '--board' in args
for src in [a for a in args if a not in ('--x2', '--board')]:
    for p in glob.glob(src):
        w, h, rgb = read_ppm(p)
        if x2:
            w, h, rgb = double(w, h, rgb)
        elif brd:
            w, h, rgb = board(w, h, rgb)
        out = os.path.splitext(p)[0] + '.png'
        write_png(out, w, h, rgb)
        print(out)
