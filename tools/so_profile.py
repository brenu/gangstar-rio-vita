#!/usr/bin/env python3
"""Flat profile of a vita_prof.py sample file, naming game code correctly.

Samples in libgl2jni.so are named with so_symbolize.py (function boundaries from
the unwind index, exported names only inside their own size). Samples in the
port's eboot are named from its ELF symbols. Everything else is grouped by
region (system libraries, kernel).

  tools/so_profile.py OUT.samples --so LIB.so --elf so_loader [--thread 0x40010003] [--top 40]
"""
import argparse
import bisect
import collections
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from so_symbolize import Library   # noqa: E402

SO_BASE = 0x98000000
EBOOT_BASE = 0x81000000


def elf_symbols(path):
    out = subprocess.run(['arm-vita-eabi-nm', '-nS', '--defined-only', path], capture_output=True, text=True,
                         check=True).stdout
    syms = []
    for line in out.splitlines():
        parts = line.split(None, 3)
        if len(parts) == 4 and parts[2] in 'Tt':
            syms.append((int(parts[0], 16), int(parts[1], 16), parts[3]))
    syms.sort()
    return syms


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('samples')
    parser.add_argument('--so', required=True)
    parser.add_argument('--elf', required=True, help='the unstripped so_loader ELF of the build that ran')
    parser.add_argument('--thread', type=lambda v: int(v, 0), help='default: the thread with most samples')
    parser.add_argument('--top', type=int, default=40)
    args = parser.parse_args()

    lib = Library(args.so)
    so_end = SO_BASE + lib.text_end
    eboot = elf_symbols(args.elf)
    eboot_starts = [s for s, _, _ in eboot]

    rows = []
    with open(args.samples) as f:
        header = f.readline().split()
        col = {name: i for i, name in enumerate(header)}
        for line in f:
            v = line.split()
            rows.append((int(v[col['upc']], 16), int(v[col['kpc']], 16), int(v[col['tid']], 16)))
    threads = collections.Counter(t for _, _, t in rows)
    thread = args.thread if args.thread is not None else threads.most_common(1)[0][0]

    def name(upc, kpc):
        if not upc:
            return '[kernel]'
        if SO_BASE <= upc < so_end:
            n = lib.function(upc - SO_BASE)[1]
            return 'game: ' + (n or f'outside .text {upc - SO_BASE:#x}')
        if EBOOT_BASE <= upc < SO_BASE:
            i = bisect.bisect_right(eboot_starts, upc) - 1
            if i >= 0 and eboot[i][0] <= upc < eboot[i][0] + max(eboot[i][1], 4):
                return 'port: ' + eboot[i][2]
            return f'port: ? {upc:#x}'
        if upc >= 0xe0000000:
            return f'system {upc & 0xfffff000:#x}'
        return f'other {upc & 0xfff00000:#x}'

    counts = collections.Counter(name(u, k) for u, k, t in rows if t == thread)
    total = sum(counts.values())
    unnamed = sum(c for n, c in counts.items() if n.startswith('game: sub_'))
    print(f'thread {thread:#x}: {total} samples of {len(rows)}; unexported game functions {100 * unnamed / total:.1f}%')
    for n, c in counts.most_common(args.top):
        print(f'{100 * c / total:6.2f}% {c:7d}  {n[:150]}')


if __name__ == '__main__':
    sys.exit(main())
