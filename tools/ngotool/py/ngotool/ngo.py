"""The game's optimized copy, <SET>.NGO (ngo.h, ngo.c), the packing of its
graphics and fix layer (neogeo/ng_video.c ng_c_pack(), ng_s_pack()), and
NeoSD's .neo files and MiSTer's romset.xml, as the board reads them.

The packing works on whole buffers (strided slices, bytes.translate, ORs of
big integers), byte for byte the board's: 64 MB of graphics take about half
a second.
"""
import struct
import zlib

P, M1, S, C, VA, VB = range(6)
REGIONS = 6
MAGIC = 0x314f474e  # "NGO1"
LAYOUT = 1          # the regions' form; a change makes every file again
HEADER = 4096       # the header's sector, the data after it
ALIGN = 4096        # each region from such a boundary
SOURCE = ('prom', 'm1rom', 'srom', 'crom0', 'vroma0', 'vromb0')  # Darksoft's files
PROM1 = 'prom1'     # the program's rest in Darksoft's SMA and PVC games
NEO_HEADER = 4096

# magic, layout, set[16], ofs[6], size[6], src_stamp[6], total, data_crc, header_crc
_HEAD = struct.Struct('<II16s6I6I6IIII')
_CRC_BYTES = _HEAD.size - 4


def aligned(n):
    return (n + ALIGN - 1) & ~(ALIGN - 1)


def name_bytes(s):
    """a name as the board's C code holds it: its UTF-8 bytes"""
    return s.encode('utf-8', 'surrogateescape')


class Header:
    """ngo_header_t"""

    def __init__(self):
        self.magic = self.layout = 0
        self.set = b''
        self.ofs = [0] * REGIONS
        self.size = [0] * REGIONS
        self.src_stamp = [0] * REGIONS
        self.total = self.data_crc = self.header_crc = 0

    def pack(self):
        return _HEAD.pack(self.magic, self.layout, self.set[:15].ljust(16, b'\0'), *self.ofs, *self.size,
                          *self.src_stamp, self.total, self.data_crc, self.header_crc)

    def crc(self):
        return zlib.crc32(self.pack()[:_CRC_BYTES])

    @classmethod
    def unpack(cls, data):
        h = cls()
        v = _HEAD.unpack_from(data)
        h.magic, h.layout, h.set = v[0], v[1], v[2]
        h.ofs, h.size, h.src_stamp = list(v[3:9]), list(v[9:15]), list(v[15:21])
        h.total, h.data_crc, h.header_crc = v[21], v[22], v[23]
        h._raw = bytes(data[:_HEAD.size])
        return h

    @property
    def set_name(self):
        return self.set.split(b'\0', 1)[0].decode('utf-8', 'surrogateescape')

    def check(self):
        """ngo_check(): a whole header of this layout"""
        raw = getattr(self, '_raw', None) or self.pack()
        if (self.magic != MAGIC or self.layout != LAYOUT or self.header_crc != zlib.crc32(raw[:_CRC_BYTES])
                or b'\0' not in self.set):
            return False
        at = HEADER
        for r in range(REGIONS):
            if self.size[r] and self.ofs[r] != at:
                return False
            at += aligned(self.size[r])
        return at == self.total

    def same_source(self, size, stamp=None):
        """ngo_same_source()"""
        for r in range(REGIONS):
            if self.size[r] != size[r] or (stamp is not None and self.src_stamp[r] != stamp[r]):
                return False
        return True


def layout(set_name, size, stamp=None):
    """ngo_layout(): the places of regions of these sizes"""
    h = Header()
    h.magic, h.layout = MAGIC, LAYOUT
    h.set = name_bytes(set_name)[:15]
    at = HEADER
    for r in range(REGIONS):
        h.ofs[r] = at if size[r] else 0
        h.size[r] = size[r]
        h.src_stamp[r] = stamp[r] if stamp else 0
        at += aligned(size[r])
    h.total = at
    return h


# --- The packing -------------------------------------------------------------------

def _c_tables():
    # [p][b][v]: output byte b's bits (pixels 2b and 2b + 1) from plane p's byte v
    return [[bytes((((v >> (2 * b)) & 1) << p) | (((v >> (2 * b + 1)) & 1) << (4 + p)) for v in range(256))
             for b in range(4)] for p in range(4)]


_C_T = _c_tables()


def c_pack(buf, neo=False):
    """ng_c_pack() of buf's whole 128-byte tiles (the rest stays as it is):
    Darksoft's crom0, or with neo the .neo's and MAME's order (the middle two
    bytes of every four swapped, neo_c_order()). A new bytearray."""
    n = len(buf) & ~127
    out = bytearray(buf)
    if not n:
        return out
    order = (0, 2, 1, 3) if neo else (0, 1, 2, 3)
    # each tile's 32 groups of 4: its right half's rows 0-15, then its left half's
    planes = [bytes(buf[order[p]:n:4]) for p in range(4)]
    for b in range(4):
        x = 0
        for p in range(4):
            x |= int.from_bytes(planes[p].translate(_C_T[p][b]), 'little')
        xb = x.to_bytes(n // 4, 'little')
        for r in range(16):
            out[8 * r + b:n:128] = xb[16 + r::32]  # the left 8 pixels: the low word
            out[8 * r + 4 + b:n:128] = xb[r::32]   # the right 8
    return out


def s_pack(buf):
    """ng_s_pack() of buf's whole 32-byte tiles. A new bytearray."""
    n = len(buf) & ~31
    out = bytearray(buf)
    for y in range(8):
        out[4 * y:n:32] = buf[0x10 + y:n:32]
        out[4 * y + 1:n:32] = buf[0x18 + y:n:32]
        out[4 * y + 2:n:32] = buf[y:n:32]
        out[4 * y + 3:n:32] = buf[0x08 + y:n:32]
    return out


def neo_c_order(buf):
    """neo_c_order(): the middle two bytes of every four swapped (a new bytearray)"""
    out = bytearray(buf)
    n = len(buf) & ~3
    out[1:n:4], out[2:n:4] = buf[2:n:4], buf[1:n:4]
    return out


# --- Making the copy ---------------------------------------------------------------

class Stopped(Exception):
    pass


def make(h, read, write, progress=None, chunk=1 << 20):
    """ngo_make(): the header's sector cleared, the regions, the header last.
    read(r) gives region r whole (in Darksoft's order; the graphics also as
    (data, True) when they are in the .neo's order), write(ofs, data),
    progress(done, total) True to stop (Stopped). h gets its CRCs. An
    exception from read or write goes through."""
    write(0, bytes(HEADER))
    crc = 0
    done = HEADER
    for r in range(REGIONS):
        size = h.size[r]
        if not size:
            continue
        data = read(r)
        neo = False
        if isinstance(data, tuple):
            data, neo = data
        if len(data) != size:
            raise IOError('region %d: %d bytes, not %d' % (r, len(data), size))
        padded = aligned(size)
        for at in range(0, padded, chunk):
            piece = data[at:at + chunk]
            if r == C:
                piece = c_pack(piece, neo)
            elif r == S:
                piece = s_pack(piece)
            n = min(chunk, padded - at)
            if len(piece) < n:
                piece = bytes(piece) + bytes(n - len(piece))
            crc = zlib.crc32(piece, crc)
            write(h.ofs[r] + at, piece)
            done += n
            if progress and progress(done, h.total):
                raise Stopped()
        del data
    h.data_crc = crc
    h.header_crc = h.crc()
    write(0, h.pack().ljust(HEADER, b'\0'))


# --- .neo files --------------------------------------------------------------------

class NeoInfo:
    pass


def neo_parse(hdr, file_size):
    """neo_parse(): a cartridge's .neo header whose regions lie within the
    file, else None"""
    if len(hdr) < 128 or hdr[:4] != b'NEO\1':
        return None
    order = (P, S, M1, VA, VB, C)  # the file's order, in NGO's
    info = NeoInfo()
    info.ofs = [0] * REGIONS
    info.size = [0] * REGIONS
    at = NEO_HEADER
    for i in range(6):
        n = struct.unpack_from('<I', hdr, 4 + 4 * i)[0]
        info.ofs[order[i]] = at if n else 0
        info.size[order[i]] = n
        at += n
    info.year = struct.unpack_from('<I', hdr, 28)[0]
    info.ngh = struct.unpack_from('<I', hdr, 40)[0]
    info.name = hdr[44:77].split(b'\0', 1)[0].decode('utf-8', 'replace')
    info.maker = hdr[77:94].split(b'\0', 1)[0].decode('utf-8', 'replace')
    s = info.size
    if at <= file_size and s[P] and s[M1] and s[S] and s[C] and s[C] % 128 == 0:
        return info
    return None


def neo_set_name(file, n=16):
    """neo_set_name(): what the name's last (parentheses) hold, else the name
    without ".neo"; '' when it does not fit n bytes"""
    s = file[:-4] if len(file) > 4 and file[-4] == '.' else file
    if s.endswith(')'):
        o = s.rfind('(', 0, len(s) - 1)
        if o >= 0:
            s = s[o + 1:-1]
    return s if len(name_bytes(s)) < n else ''


# --- MiSTer's romset.xml -----------------------------------------------------------

def strtoul(s, base=0):
    """C's strtoul(): leading blanks, then as many digits as there are"""
    s = s.lstrip(' \t\n\r\f\v')
    neg = s[:1] == '-'
    if s[:1] in '+-' and s:
        s = s[1:]
    if base in (0, 16) and s[:2].lower() == '0x' and len(s) > 2 and s[2] in '0123456789abcdefABCDEF':
        s, base = s[2:], 16
    elif base == 0:
        base = 8 if s[:1] == '0' else 10
    digits = '0123456789abcdefghijklmnopqrstuvwxyz'[:base]
    v = 0
    for ch in s:
        d = digits.find(ch.lower())
        if d < 0:
            break
        v = v * base + d
    v = -v if neg else v
    return v & 0xffffffffffffffff if v < 0 else min(v, 0xffffffffffffffff)


def _romset_attr(t, key, n):
    """the value of attribute key in tag text t, '' when none; the first, but
    of vromb_offset the last; n - 1 characters at most"""
    out = ''
    kl = len(key)
    for p in range(len(t) - kl - 1):
        if (p == 0 or t[p - 1] in ' \t\n\r') and t.startswith(key, p) and t[p + kl:p + kl + 2] == '="':
            v = p + kl + 2
            q = t.find('"', v)
            if q < 0:
                q = len(t)
            out = t[v:q][:n - 1]
            if key[0] != 'v':
                return out
    return out


def romset(xml, set_name=None):
    """ngo_romset(): the <romset> of xml that names set_name among its names
    (None: the first one), as a dict, else None"""
    t = 0
    while True:
        r = xml.find('<romset', t)
        c = xml.find('<!--', t)
        if r < 0:
            return None
        if 0 <= c < r:
            e = xml.find('-->', c + 4)
            if e < 0:
                return None
            t = e + 3
            continue
        t = r + 7
        if t >= len(xml) or xml[t] not in ' \t\n\r':
            continue  # <romsets>
        end = xml.find('>', t)
        if end < 0:
            return None
        tag = xml[t:end]
        names = _romset_attr(tag, 'name', 256)
        hit = set_name is None or any(len(x) == len(set_name) and x.lower() == set_name.lower()
                                      for x in names.split(','))
        if not hit:
            continue
        return dict(name=names.split(',')[0][:23], title=_romset_attr(tag, 'altname', 61),
                    maker=_romset_attr(tag, 'publisher', 48), year=_romset_attr(tag, 'year', 8),
                    vromb_offset=strtoul(_romset_attr(tag, 'vromb_offset', 24)) & 0xffffffff)


def vb_split(size, table_kb, own, lst):
    """ngo_vb_split(): V-B in vroma0 from the split on, size changed; the
    split, 0: none"""
    split = table_kb * 1024
    if not split and own:
        split = own['vromb_offset']
    if not split and lst:
        split = lst['vromb_offset']
    if size[VB] or not split or split >= size[VA] or split % 4096:
        return 0
    size[VB] = size[VA] - split
    size[VA] = split
    return split
