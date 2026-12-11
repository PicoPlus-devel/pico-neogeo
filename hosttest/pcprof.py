#!/usr/bin/env python3
"""pcprof.py <serial log> <elf>: the board's PC samples (NG_PC_PROFILE) by
function, most first."""
import bisect, re, subprocess, sys, collections

log, elf = sys.argv[1], sys.argv[2]
syms = []
for line in subprocess.run(['arm-none-eabi-nm', '-n', '-S', '-C', elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split(None, 3)
    if len(p) == 4 and p[2] in 'tTwW':
        syms.append((int(p[0], 16), int(p[1], 16), p[3]))
syms.sort()
addrs = [s[0] for s in syms]
total, by = 0, collections.Counter()
for line in open(log, errors='replace'):
    m = re.search(r'pcp total (\d+)', line)
    if m:
        total = int(m.group(1))
    m = re.search(r'pcp ([0-9a-f]{8}) (\d+)', line)
    if m:
        a, n = int(m.group(1), 16), int(m.group(2))
        i = bisect.bisect_right(addrs, a) - 1
        name = syms[i][2] if i >= 0 and a < syms[i][0] + max(syms[i][1], 32) else '?%08x' % a
        by[name] += n
shown = sum(by.values())
print('samples %d, in buckets shown %d (%.1f%%)' % (total, shown, 100.0 * shown / max(total, 1)))
for name, n in by.most_common(int(sys.argv[3]) if len(sys.argv) > 3 else 45):
    print('%6.2f%%  %s' % (100.0 * n / max(total, 1), name))
