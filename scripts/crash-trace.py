#!/usr/bin/env python3
"""Print a crash log with the names of the functions in its backtrace.

usage: crash-trace.py LOG [BINARY]

BINARY is the Linux release that crashed, by default the one the log names. It
has to be the very same build. The game leaves its logs in
~/.local/state/SmokinGuns/crashes.
"""

import bisect
import os
import re
import subprocess
import sys
import tempfile
import zipfile

FRAME = re.compile(r"(#\d+ +)(\S.*)\+0x([0-9a-f]+)( \S+)?$")


def functions(path):
    """the functions of an ELF file, as (start, size, name) by address"""
    found = set()
    for args in ([], ["-D"]):
        out = subprocess.run(["nm", "-C", "-S", *args, path], capture_output=True, text=True).stdout
        for line in out.splitlines():
            parts = line.split(None, 3)
            if len(parts) == 4 and parts[2] in "tTwW":
                found.add((int(parts[0], 16), int(parts[1], 16), parts[3]))
    return sorted(found)


def lookup(table, address):
    i = bisect.bisect_right(table, (address, float("inf"), "")) - 1
    if i >= 0:
        start, size, name = table[i]
        if address < start + size:
            return f"{name}+0x{address - start:x}"
    return None


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    with open(sys.argv[1], errors="replace") as f:
        lines = f.read().splitlines()

    named = next((l.split(None, 1)[1] for l in lines if l.startswith("Binary: ") and len(l.split()) > 1), "")
    binary = sys.argv[2] if len(sys.argv) == 3 else named
    if not os.path.isfile(binary):
        sys.exit(f"no binary at '{binary}'; pass the release that crashed")

    tables = {named: functions(binary)}
    if zipfile.is_zipfile(binary):
        with zipfile.ZipFile(binary) as pak, tempfile.TemporaryDirectory() as tmp:
            for name in pak.namelist():
                match = re.fullmatch(r"bin/(cgame|qagame|ui).*\.so", name)
                if match:
                    path = os.path.join(tmp, match[1])
                    with open(path, "wb") as f:
                        f.write(pak.read(name))
                    tables["/memfd:" + match[1]] = functions(path)

    in_trace = after_signal = False
    for line in lines:
        if line.startswith("Backtrace"):
            in_trace = True
        elif not line:
            in_trace = False
        match = FRAME.match(line) if in_trace else None
        if match and match[2] in tables:
            address = int(match[3], 16)
            # a frame has the address its call returns to, which can be the
            # start of the next function, except where the signal struck
            name = lookup(tables[match[2]], address if after_signal else address - 1)
            if name:
                line = f"{match[1]}{os.path.basename(match[2])}+0x{match[3]} {name}"
        after_signal = "libc" in line and in_trace
        print(line)


if __name__ == "__main__":
    main()
