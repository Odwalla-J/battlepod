#!/usr/bin/env python3
"""mw4pack: read the game's resource packs (resource\\*.mw4, "#VBD" databases).

The format, as worked out:
  header   '#VBD', u32 version (4), u32 ?, u32 the directory's end (the data's start), u16 entries, u16 entries
  entry    (from 0x14) u64 FILETIME, u32 size, u32 stored size, u32 offset (from the data's start),
           u16 index, u8 name length, name (e.g. "textures\\skin!0.tga")
  data     stored as is when size == stored size, else LZW: codes LSB-first, 9 bits growing to 12
           (a code wider once the table reaches 2^bits), 256 clears the table, 257 ends it.

usage: mw4pack.py list PACK [filter]
       mw4pack.py get PACK NAME-or-filter OUTDIR
"""
import os
import re
import struct
import sys


def entries(d):
    """[(name, size, stored, offset)], the data's start."""
    o = 0x14
    out = []
    while o + 23 <= len(d):
        ft, a, b, c, t, ln = struct.unpack_from('<QIIIHB', d, o)
        name = d[o + 23:o + 23 + ln]
        if not name or not all(32 <= ch < 127 for ch in name):
            break
        out.append((name.decode(), a, b, c))
        o += 23 + ln
    return out, o


def lzw(src, size=None):
    out = bytearray()
    pos = nbits = bitbuf = bitcnt = 0
    nbits = 9
    table, prev, n = None, None, len(src)
    while True:
        while bitcnt < nbits:
            if pos >= n:
                return bytes(out)
            bitbuf |= src[pos] << bitcnt
            pos += 1
            bitcnt += 8
        code = bitbuf & ((1 << nbits) - 1)
        bitbuf >>= nbits
        bitcnt -= nbits
        if code == 256:
            table = [bytes([i]) for i in range(256)] + [b'', b'']
            nbits, prev = 9, None
            continue
        if code == 257 or table is None:
            return bytes(out)
        if prev is None:
            e = table[code]
        elif code < len(table):
            e = table[code]
            table.append(prev + e[:1])
        elif code == len(table):
            e = prev + prev[:1]
            table.append(e)
        else:
            raise ValueError('bad LZW code %d' % code)
        out += e
        prev = e
        if size is not None and len(out) >= size:
            return bytes(out[:size])
        if len(table) >= (1 << nbits) and nbits < 12:
            nbits += 1


class Pack:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.d = f.read()
        if self.d[:4] != b'#VBD':
            raise ValueError('%s: not a #VBD pack' % path)
        ents, self.base = entries(self.d)
        self.ents = {e[0].lower(): e for e in ents}

    def names(self, pat=''):
        rx = re.compile(pat, re.I)
        return [e[0] for e in self.ents.values() if rx.search(e[0])]

    def get(self, name):
        n, a, b, c = self.ents[name.lower()]
        raw = self.d[self.base + c:self.base + c + b]
        return raw if a == b else lzw(raw, a)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    p = Pack(sys.argv[2])
    if sys.argv[1] == 'list':
        for n in p.names(sys.argv[3] if len(sys.argv) > 3 else ''):
            e = p.ents[n.lower()]
            print('%10d %10d  %s' % (e[1], e[2], n))
    elif sys.argv[1] == 'get':
        want = sys.argv[3]
        names = [want] if want.lower() in p.ents else p.names(want)
        for n in names:
            f = os.path.join(sys.argv[4], *n.split('\\'))
            os.makedirs(os.path.dirname(f), exist_ok=True)
            with open(f, 'wb') as o:
                o.write(p.get(n))
            print(f)


if __name__ == '__main__':
    main()
