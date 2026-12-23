#!/usr/bin/env python3
"""Make a relocatable wasm object behave like a shared library of its own.

usage: wasm-isolate-module.py IN.o OUT.o NAME KEEP...

The browser build links cgame, qagame and ui into the engine's binary. They
define many of the same symbols, and the engine expects to unload them and load
them again with fresh data. So this makes every symbol local except the KEEP
ones, and puts all writable data in one segment called NAME_data, for which the
linker provides __start_NAME_data and __stop_NAME_data.
"""

import sys

SEGMENT_INFO, SYMBOL_TABLE = 5, 8
KIND_DATA, KIND_SECTION = 1, 3
BINDING_MASK, BINDING_LOCAL, UNDEFINED, EXPLICIT_NAME = 0x03, 0x02, 0x10, 0x40


class Reader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def done(self):
        return self.pos >= len(self.data)

    def byte(self):
        self.pos += 1
        return self.data[self.pos - 1]

    def uint(self):
        value = shift = 0
        while True:
            b = self.byte()
            value |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                return value

    def bytes(self, n):
        self.pos += n
        return self.data[self.pos - n:self.pos]

    def name(self):
        return self.bytes(self.uint())


def uint(value):
    out = bytearray()
    while True:
        b = value & 0x7F
        value >>= 7
        out.append(b | (0x80 if value else 0))
        if not value:
            return bytes(out)


def name(value):
    return uint(len(value)) + value


def segment_info(data, segment):
    r = Reader(data)
    count = r.uint()
    out = uint(count)
    for _ in range(count):
        old = r.name()
        writable = old.split(b".")[1:2] in ([b"data"], [b"bss"])
        out += name(segment if writable else old) + uint(r.uint()) + uint(r.uint())
    return out


def symbol_table(data, keep):
    r = Reader(data)
    count = r.uint()
    out = uint(count)
    missing = set(keep)
    for _ in range(count):
        kind, flags = r.byte(), r.uint()
        rest = b""
        sym = None
        if kind == KIND_SECTION:
            rest = uint(r.uint())
        elif kind == KIND_DATA:
            sym = r.name()
            rest = name(sym)
            if not flags & UNDEFINED:
                rest += uint(r.uint()) + uint(r.uint()) + uint(r.uint())
        else:
            rest = uint(r.uint())
            if not flags & UNDEFINED or flags & EXPLICIT_NAME:
                sym = r.name()
                rest += name(sym)
        if not flags & UNDEFINED and kind != KIND_SECTION:
            if sym in keep:
                missing.discard(sym)
            else:
                flags = flags & ~BINDING_MASK | BINDING_LOCAL
        out += bytes([kind]) + uint(flags) + rest
    if missing:
        raise SystemExit(f"no such symbols: {b' '.join(sorted(missing)).decode()}")
    return out


def main():
    if len(sys.argv) < 5:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as f:
        data = f.read()
    segment = sys.argv[3].encode() + b"_data"
    keep = {k.encode() for k in sys.argv[4:]}

    r = Reader(data)
    out = bytearray(r.bytes(8))
    found = False
    while not r.done():
        section = r.byte()
        body = r.bytes(r.uint())
        if section == 0:
            s = Reader(body)
            if s.name() == b"linking":
                found = True
                body = name(b"linking") + uint(s.uint())
                while not s.done():
                    sub = s.byte()
                    content = s.bytes(s.uint())
                    if sub == SEGMENT_INFO:
                        content = segment_info(content, segment)
                    elif sub == SYMBOL_TABLE:
                        content = symbol_table(content, keep)
                    body += bytes([sub]) + name(content)
        out += bytes([section]) + name(body)
    if not found:
        raise SystemExit(f"{sys.argv[1]}: not a relocatable wasm object")
    with open(sys.argv[2], "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
