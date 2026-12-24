"""What the converter needs from the system (ngt_plat.h, ngt_posix.c)."""
import os
import shutil
import struct
import sys
import time


def fat_stamp(mtime):
    """a file's time as FAT keeps it (local): date << 16 | time"""
    t = time.localtime(int(mtime))
    if t.tm_year < 1980:
        return (1 << 5 | 1) << 16  # FAT's first day
    return (((t.tm_year - 1980) << 9 | t.tm_mon << 5 | t.tm_mday) << 16) | (
        t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec // 2)


class Stat:
    __slots__ = ('size', 'stamp', 'dir')


def stat(path):
    """ngt_stat(): its size, stamp and whether it is a folder; None: nothing there"""
    try:
        s = os.stat(path)
    except (OSError, ValueError):
        return None
    st = Stat()
    st.dir = os.path.isdir(path)
    st.size = s.st_size if not st.dir and os.path.isfile(path) else 0
    st.stamp = fat_stamp(s.st_mtime)
    return st


def listdir(path):
    """ngt_list(): the names in a folder, sorted as their bytes; None: no such folder"""
    try:
        names = os.listdir(path)
    except (OSError, ValueError):
        return None
    return sorted(names, key=lambda n: n.encode('utf-8', 'surrogateescape'))


def mkdirs(path):
    try:
        os.makedirs(path, exist_ok=True)
    except OSError:
        return False
    return os.path.isdir(path)


def free_space(path):
    """the bytes free on path's disk, None: not known"""
    try:
        return shutil.disk_usage(path).free
    except OSError:
        return None


def _cluster(path):
    """ngt_cluster(): the bytes of a cluster of path's disk, which a file takes whole"""
    try:
        if hasattr(os, 'statvfs'):
            return os.statvfs(path).f_frsize or 32768
        import ctypes
        k32 = ctypes.windll.kernel32
        root = ctypes.create_unicode_buffer(1024)
        sectors, size, free, total = (ctypes.c_ulong() for _ in range(4))
        if (k32.GetVolumePathNameW(ctypes.c_wchar_p(os.path.abspath(path)), root, 1024) and
                k32.GetDiskFreeSpaceW(root, ctypes.byref(sectors), ctypes.byref(size), ctypes.byref(free),
                                      ctypes.byref(total))):
            return sectors.value * size.value or 32768
    except (OSError, ImportError, AttributeError, ValueError):
        pass
    return 32768


class Disk:
    """ngt_disk_t: the room on path's disk, which need not be there yet; each
    file is counted in whole clusters. free None: not known"""

    def __init__(self, path):
        while stat(path) is None:  # the folder above
            up = os.path.dirname(path)
            if up == path or not up:
                path = up or '.'
                break
            path = up
        self.free, self.cluster = free_space(path), _cluster(path)

    def on_disk(self, size):
        return (size + self.cluster - 1) // self.cluster * self.cluster


class Need:
    """ngt_need_t: files written one after another, the most they take together"""

    def __init__(self):
        self.now = self.most = self.n = 0

    def add(self, room):
        self.now += room
        self.most = max(self.most, self.now)
        self.n += 1

    def total(self, disk):
        """with something to spare (the folders' own lists, a BIOS file)"""
        return self.most + 2 * disk.cluster + (1 << 20)

    def short(self, disk, what):
        """'' when disk has room for them or that is not known, else a line
        that says so; what: 'game', 'disc'"""
        need = self.total(disk)
        if self.most <= 0 or disk.free is None or disk.free >= need:
            return ''  # also when they only replace files as large
        return 'Not enough free space for %s: %d MB needed, %d MB free.' % (
            'these %d %ss' % (self.n, what) if self.n > 1 else 'this ' + what, (need + (1 << 20) - 1) >> 20,
            disk.free >> 20)


def now():
    return time.monotonic()


_FS_IOC_FIEMAP = 0xc020660b
_FIEMAP_EXTENT_LAST = 1
_FIEMAP_FLAG_SYNC = 1  # the file's data on the disk first


def extents(path, batch=256):
    """the pieces a file lies in on its disk (Linux: FIEMAP, which the FAT
    driver gives too); -1: not known"""
    if not sys.platform.startswith('linux'):
        return -1
    try:
        import fcntl
    except ImportError:
        return -1
    pieces, start, last_end = 0, 0, None
    try:
        with open(path, 'rb') as f:
            while True:
                # struct fiemap: start, length, flags, mapped, count, reserved; then the extents
                req = bytearray(struct.pack('=QQIIII', start, 0xffffffffffffffff, _FIEMAP_FLAG_SYNC, 0, batch, 0) +
                                bytes(56 * batch))
                fcntl.ioctl(f.fileno(), _FS_IOC_FIEMAP, req, True)
                mapped = struct.unpack_from('=I', req, 20)[0]
                if not mapped:
                    break
                last = False
                for i in range(mapped):
                    logical, physical, length, _r1, _r2, flags = struct.unpack_from('=QQQQQI', req, 32 + 56 * i)
                    if physical != last_end:  # a piece of its own, not one going on from the last
                        pieces += 1
                    last_end = physical + length
                    start = logical + length
                    last = flags & _FIEMAP_EXTENT_LAST
                if last:
                    break
    except OSError:
        return -1
    return pieces
