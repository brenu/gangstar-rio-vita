#!/usr/bin/env python3
"""Name the OBB entries behind RIO_ARCHIVE read traces in a Vita tty log.

Reads only the archive directory (no game data). Usage:
  python3 tools/obb_read_map.py LOG [LOG ...] [--min-ms 40] [--obb main.obb] [--top 30]
Prints every traced read at or above --min-ms with its entry name, then the
traced time per entry. Only archive 0 (the main OBB) is mapped.
"""
import argparse, bisect, re, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from inventory_textures import entries

ROOT = Path(__file__).resolve().parents[2]
TRACE = re.compile(r'RIO_ARCHIVE frame=(\d+) archive=0 offset=(\d+) .*?elapsed_us=(\d+)')

def main():
    p = argparse.ArgumentParser()
    p.add_argument('logs', nargs='+', type=Path)
    p.add_argument('--obb', type=Path, default=next(
        (ROOT / 'com.gameloft.android.ANMP.GloftG4HM').glob('main.*.obb'), None))
    p.add_argument('--min-ms', type=float, default=40)
    p.add_argument('--top', type=int, default=30)
    args = p.parse_args()
    if not args.obb: raise SystemExit('main OBB not found; pass --obb')
    rows = sorted(entries(args.obb), key=lambda x: x['offset'])
    starts = [r['offset'] for r in rows]
    def name(offset):
        i = bisect.bisect_right(starts, offset) - 1
        return rows[i]['name'] if i >= 0 and offset < rows[i]['offset'] + rows[i]['bytes'] else '?'
    totals = {}
    for log in args.logs:
        for line in log.open(errors='replace'):
            m = TRACE.search(line)
            if not m: continue
            frame, offset, us = map(int, m.groups())
            entry = name(offset)
            t = totals.setdefault(entry, [0, 0]); t[0] += 1; t[1] += us
            if us >= args.min_ms * 1000: print(f'{log}  frame={frame}  {us/1000:.0f} ms  {entry}')
    print('--- traced reads per entry: count, total ms, name')
    for entry, (count, us) in sorted(totals.items(), key=lambda x: -x[1][1])[:args.top]:
        print(f'{count:5d} {us/1000:8.0f}  {entry}')

if __name__ == '__main__':
    main()
