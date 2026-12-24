"""PNG pictures for ngoTool: ngt_png.c's, in Python, giving the same pixels.
libretro-thumbnails' pictures (online.py) as picoNeoGeo's carousel shows
them."""
import struct
import zlib

MAX = 4096  # pixels a side, at most


class Error(Exception):
    pass


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c


def _unfilter(d, at, rows, stride, bpp):
    """one (sub-)image's rows unfiltered in place (bytearray d from at)"""
    prev = None
    for y in range(rows):
        o = at + y * (stride + 1)
        f = d[o]
        if f > 4:
            raise Error('a PNG file whose pixels are broken')
        p = o + 1
        if f == 0:
            pass
        elif f == 1:
            for i in range(bpp, stride):
                d[p + i] = (d[p + i] + d[p + i - bpp]) & 255
        elif f == 2:
            if prev is not None:
                for i in range(stride):
                    d[p + i] = (d[p + i] + d[prev + i]) & 255
        elif f == 3:
            for i in range(stride):
                a = d[p + i - bpp] if i >= bpp else 0
                b = d[prev + i] if prev is not None else 0
                d[p + i] = (d[p + i] + (a + b) // 2) & 255
        else:
            for i in range(stride):
                a = d[p + i - bpp] if i >= bpp else 0
                b = d[prev + i] if prev is not None else 0
                c = d[prev + i - bpp] if prev is not None and i >= bpp else 0
                d[p + i] = (d[p + i] + _paeth(a, b, c)) & 255
        prev = p


def _sample(d, p, x, depth):
    if depth == 8:
        return d[p + x]
    if depth == 16:
        return d[p + 2 * x] << 8 | d[p + 2 * x + 1]
    per = 8 // depth
    shift = 8 - depth * (x % per + 1)
    return (d[p + x // per] >> shift) & ((1 << depth) - 1)


def decode(data):
    """A PNG file's pixels: (w, h, RGB bytes), its alpha (if any) laid over
    black. Error: not a PNG it takes."""
    if len(data) < 8 + 25 or data[:8] != b'\x89PNG\r\n\x1a\n':
        raise Error('not a PNG file')
    width = height = depth = interlace = 0
    typ = -1
    have_hdr = False
    pal = [[255, 255, 255, 255] for _ in range(256)]
    npal = 0
    key = [0, 0, 0]
    has_key = False
    idat = []
    at = 8
    while at + 12 <= len(data):
        n = struct.unpack('>I', data[at:at + 4])[0]
        t = data[at + 4:at + 8]
        c = at + 8
        if n > len(data) - at - 12:
            raise Error('a PNG file cut short')
        if t == b'IHDR' and n >= 13:
            width, height, depth, typ, comp, filt, interlace = struct.unpack('>IIBBBBB', data[c:c + 13])
            have_hdr = comp == 0 and filt == 0
        elif t == b'PLTE':
            npal = min(256, n // 3)
            for i in range(npal):
                pal[i][0:3] = data[c + 3 * i:c + 3 * i + 3]
        elif t == b'tRNS':
            if typ == 3:
                for i in range(min(n, 256)):
                    pal[i][3] = data[c + i]
            elif typ == 0 and n >= 2:
                key[0] = data[c] << 8 | data[c + 1]
                has_key = True
            elif typ == 2 and n >= 6:
                for k in range(3):
                    key[k] = data[c + 2 * k] << 8 | data[c + 2 * k + 1]
                has_key = True
        elif t == b'IDAT':
            idat.append(data[c:c + n])
        elif t == b'IEND':
            break
        at += 12 + n
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(typ, 0)
    depth_ok = depth in ((1, 2, 4, 8, 16) if typ == 0 else (1, 2, 4, 8) if typ == 3 else (8, 16))
    if (not have_hdr or not channels or not depth_ok or interlace > 1 or not width or not height or width > MAX
            or height > MAX or not idat or (typ == 3 and not npal)):
        raise Error('a PNG file it does not take')
    try:
        raw = bytearray(zlib.decompress(b''.join(idat)))
    except zlib.error:
        raise Error('a PNG file whose pixels cannot be unpacked')
    bits = channels * depth
    bpp = 1 if bits < 8 else bits // 8
    rgb = bytearray(width * height * 3)
    passes = ([(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
              if interlace else [(0, 0, 1, 1)])
    at = 0
    for x0, y0, dx, dy in passes:
        if x0 >= width or y0 >= height:
            continue  # a pass without pixels
        pw, ph = (width - x0 + dx - 1) // dx, (height - y0 + dy - 1) // dy
        stride = (pw * bits + 7) // 8
        if len(raw) - at < ph * (stride + 1):
            raise Error('a PNG file whose pixels are broken')
        _unfilter(raw, at, ph, stride, bpp)
        for y in range(ph):
            p = at + y * (stride + 1) + 1
            row = ((y0 + y * dy) * width + x0) * 3
            for x in range(pw):
                a = 255
                if typ == 3:
                    r, g, b, a = pal[_sample(raw, p, x, depth)]
                elif typ in (0, 4):
                    v = _sample(raw, p, x * channels, depth)
                    r = g = b = v >> 8 if depth == 16 else v if depth == 8 else v * 255 // ((1 << depth) - 1)
                    if typ == 4:
                        a = _sample(raw, p, x * 2 + 1, 16) >> 8 if depth == 16 else _sample(raw, p, x * 2 + 1, 8)
                    elif has_key and v == key[0]:
                        a = 0
                else:
                    v = [_sample(raw, p, x * channels + k, depth) for k in range(3)]
                    r, g, b = (v[0] >> 8, v[1] >> 8, v[2] >> 8) if depth == 16 else v
                    if typ == 6:
                        a = _sample(raw, p, x * 4 + 3, 16) >> 8 if depth == 16 else _sample(raw, p, x * 4 + 3, 8)
                    elif has_key and v == key:
                        a = 0
                if a != 255:  # laid over black
                    r, g, b = (r * a + 127) // 255, (g * a + 127) // 255, (b * a + 127) // 255
                o = row + x * dx * 3
                rgb[o], rgb[o + 1], rgb[o + 2] = r, g, b
        at += ph * (stride + 1)
    return width, height, bytes(rgb)


def _overlap(i, j, ns, nd):
    """source i (i * nd .. (i + 1) * nd) with destination j (j * ns .. (j + 1) * ns)"""
    lo = max(i * nd, j * ns)
    hi = min((i + 1) * nd, (j + 1) * ns)
    return hi - lo if hi > lo else 0


def scale(rgb, w, sx, sy, sw, sh, dw, dh):
    """the sw x sh pixels of rgb (w wide, RGB8) at sx, sy shrunk (or grown) to
    dw x dh by area averaging in whole numbers: dw * dh RGB555 values, a row
    at a time"""
    cols = []  # each destination column: [(source column, weight)]
    for j in range(dw):
        i0, i1 = j * sw // dw, ((j + 1) * sw + dw - 1) // dw
        cols.append([(sx + i, _overlap(i, j, sw, dw)) for i in range(i0, min(i1, sw))])
    rows = []  # each source row across: the destination columns' weighted sums
    for y in range(sh):
        base = (sy + y) * w * 3
        r = []
        for col in cols:
            s0 = s1 = s2 = 0
            for i, f in col:
                o = base + i * 3
                s0 += rgb[o] * f
                s1 += rgb[o + 1] * f
                s2 += rgb[o + 2] * f
            r.append((s0, s1, s2))
        rows.append(r)
    total = sw * sh
    out = []
    for k in range(dh):
        y0, y1 = k * sh // dh, ((k + 1) * sh + dh - 1) // dh
        ys = [(y, _overlap(y, k, sh, dh)) for y in range(y0, min(y1, sh))]
        for j in range(dw):
            a0 = a1 = a2 = 0
            for y, f in ys:
                s = rows[y][j]
                a0 += s[0] * f
                a1 += s[1] * f
                a2 += s[2] * f
            v = [(a * 31 * 2 + 255 * total) // (2 * 255 * total) for a in (a0, a1, a2)]
            out.append(v[0] << 10 | v[1] << 5 | v[2])
    return out


def screen(rgb, w, h, dw, dh):
    """a screen (a title screen, an in-game picture) as the carousel shows it:
    the 304 of 320 columns an MVS monitor shows (a picture already 304:224
    whole), the whole height"""
    x0 = 0 if w * 224 == h * 304 else (w + 20) // 40
    return scale(rgb, w, x0, 0, w - 2 * x0, h, dw, dh)


def fit(rgb, w, h, dw, dh):
    """a picture (box art) whole, as large as fits in dw x dh, centred, the
    rest black"""
    tw, th = dw, dh
    if w * dh >= h * dw:  # wider than dw:dh: as wide, less high
        th = (h * dw * 2 + w) // (2 * w)
    else:
        tw = (w * dh * 2 + h) // (2 * h)
    th = 1 if th < 1 else dh if th > dh else th
    tw = 1 if tw < 1 else dw if tw > dw else tw
    small = scale(rgb, w, 0, 0, w, h, tw, th)
    out = [0] * (dw * dh)
    top, left = (dh - th) // 2, (dw - tw) // 2
    for k in range(th):
        out[(top + k) * dw + left:(top + k) * dw + left + tw] = small[k * tw:(k + 1) * tw]
    return out
