#!/usr/bin/env python3
"""Name addresses inside libgl2jni.so for profiles and crash reports.

The library's exported symbol table (.dynsym) names only part of its functions.
Looking up an address by "nearest exported symbol below it" credits samples in an
unexported function to whatever exported function precedes it; a route profile
(1 Dec 2026) put 5.9% of the main thread on ObjectFindRandom::update that way,
while a call counter later saw it run once per session.

Here function boundaries come from the ARM unwind index (.ARM.exidx), which has an
entry for every function the compiler emitted, exported or not. An address gets
an exported name only when it lies inside that symbol's own [start, start+size);
otherwise it is reported as an unnamed function `sub_<start>`, with the nearest
exported function before it as a hint.

  tools/so_symbolize.py LIB.so 0x4185c8 0x608d00 ...        library offsets
  tools/so_symbolize.py LIB.so --base 0x98000000 0x984185c8  absolute addresses
"""
import argparse
import bisect
import struct
import sys


class Library:
    def __init__(self, path):
        data = open(path, 'rb').read()
        if data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1:
            raise SystemExit(f'{path}: not a 32-bit little-endian ELF')
        shoff, = struct.unpack_from('<I', data, 32)
        shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 46)
        sections = [struct.unpack_from('<10I', data, shoff + i * shentsize) for i in range(shnum)]
        names_off = sections[shstrndx][4]

        def name(s):
            start = names_off + s[0]
            return data[start:data.index(b'\0', start)].decode()
        by_name = {name(s): s for s in sections}
        self.symbols = self._dynsym(data, by_name, sections)
        self.starts = self._exidx(data, by_name['.ARM.exidx'])
        text = by_name['.text']
        self.text_start, self.text_end = text[3], text[3] + text[5]
        self.symbol_starts = [s for s, _, _ in self.symbols]

    @staticmethod
    def _dynsym(data, by_name, sections):
        sym = by_name['.dynsym']
        strings = sections[sym[6]][4]   # sh_link -> .dynstr offset
        out = {}
        for off in range(sym[4], sym[4] + sym[5], 16):
            st_name, value, size, info, _, shndx = struct.unpack_from('<IIIBBH', data, off)
            if (info & 15) != 2 or not value or not shndx:   # STT_FUNC, defined
                continue
            start = value & ~1
            end = data.index(b'\0', strings + st_name)
            name = data[strings + st_name:end].decode(errors='replace')
            # Several names may alias one function (C1/C2 constructors): keep the first, longest size.
            if start not in out or size > out[start][1]:
                out[start] = (name, size)
        return sorted((s, n, z) for s, (n, z) in out.items())

    @staticmethod
    def _exidx(data, section):
        off, size, addr = section[4], section[5], section[3]
        starts = set()
        for i in range(0, size, 8):
            word, = struct.unpack_from('<I', data, off + i)
            rel = word & 0x7fffffff
            if rel & 0x40000000:
                rel -= 0x80000000                # sign-extend prel31
            starts.add((addr + i + rel) & 0xffffffff)
        return sorted(starts)

    def function(self, offset):
        """(start, name, exact) for a library offset; name is None outside .text."""
        if not self.text_start <= offset < self.text_end:
            return None, None, False
        i = bisect.bisect_right(self.starts, offset) - 1
        start = self.starts[i] if i >= 0 else self.text_start
        j = bisect.bisect_right(self.symbol_starts, offset) - 1
        if j >= 0:
            s, n, z = self.symbols[j]
            if s <= offset < s + max(z, 1) and s >= start:
                return s, n, True
            if s == start:                        # sizeless symbol starting this exidx function
                return s, n, True
        hint = self.symbols[j][1] if j >= 0 else '?'
        return start, f'sub_{start:x} (after {hint})', False

    def describe(self, offset):
        start, name, _ = self.function(offset)
        if name is None:
            return f'{offset:#x} outside the library text'
        return f'{name}+{offset - start:#x}'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('library')
    parser.add_argument('addresses', nargs='+')
    parser.add_argument('--base', type=lambda v: int(v, 0), default=0, help='load address to subtract')
    args = parser.parse_args()
    lib = Library(args.library)
    for text in args.addresses:
        offset = int(text, 0) - args.base
        print(f'{text}: {lib.describe(offset)}')


if __name__ == '__main__':
    sys.exit(main())
