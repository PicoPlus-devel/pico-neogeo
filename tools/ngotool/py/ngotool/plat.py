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
