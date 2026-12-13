#!/usr/bin/env python3
"""ngotool.pyz: ngoTool's Python version in one file, for Linux and macOS
(and Windows, where ngoTool.exe is the usual one).

    NGT_VERSION=v0.2 python3 tools/ngotool/py/build.py   ->  tools/ngotool/py/build/ngotool.pyz

It runs as "python3 ngotool.pyz ..." (Python 3.8 or later, nothing else
needed). The archive is the same for the same sources and version: its
members are in name order with a fixed date.
"""
import os
import re
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PKG = os.path.join(HERE, 'ngotool')


def add(z, name, data):
    info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    z.writestr(info, data)


def main():
    version = os.environ.get('NGT_VERSION', 'dev')
    if not re.match(r'[A-Za-z0-9._+-]+\Z', version):
        raise SystemExit('NGT_VERSION: letters, digits and . _ + - only')
    out = os.path.join(HERE, 'build', 'ngotool.pyz')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    tmp = out + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(b'#!/usr/bin/env python3\n')
        with zipfile.ZipFile(f, 'w') as z:
            for n in sorted(os.listdir(PKG)):
                if not n.endswith('.py'):
                    continue
                with open(os.path.join(PKG, n), 'rb') as src:
                    data = src.read()
                if n == '__init__.py':
                    data, hit = re.subn(rb"^VERSION = '[^']*'", b"VERSION = '%s'" % version.encode(), data,
                                        flags=re.M)
                    if hit != 1:
                        raise SystemExit('__init__.py: no VERSION line')
                add(z, 'ngotool/' + n, data)
                if n == '__main__.py':
                    add(z, '__main__.py', data)  # the archive's start: the same
    os.chmod(tmp, 0o755)
    os.replace(tmp, out)
    print('%s (%s): %d bytes' % (out, version, os.path.getsize(out)))


if __name__ == '__main__':
    main()
