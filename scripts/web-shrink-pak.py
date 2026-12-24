#!/usr/bin/env python3
"""Make a pak smaller for playing over a network.

usage: web-shrink-pak.py IN.pk3 OUT.pk3

Images without transparency that are .tga become .jpg, and long .wav sounds
become .ogg. The engine looks for those by itself when the file it was asked for
isn't there. Everything else is copied as it is. Needs Pillow and ffmpeg.
"""

import importlib.util
import io
import os
import struct
import subprocess
import sys
import zipfile
from concurrent.futures import ProcessPoolExecutor

from PIL import Image, ImageFile

MIN_IMAGE = 4 << 10     # leave what is small already (compressed sizes)
MIN_SOUND = 100 << 10
QUALITY = 92

ImageFile.MAXBLOCK = 16 << 20    # optimize needs room for the whole file

spec = importlib.util.spec_from_file_location("make_pak", os.path.join(os.path.dirname(__file__), "make-pak.py"))
make_pak = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_pak)


def image(data):
    img = Image.open(io.BytesIO(data), formats=["TGA"])
    if img.mode == "RGBA" and img.getchannel("A").getextrema() != (255, 255):
        return None
    if img.mode not in ("RGB", "RGBA"):
        return None
    out = io.BytesIO()
    img.convert("RGB").save(out, "JPEG", quality=QUALITY, subsampling=0, optimize=True)
    return out.getvalue()


def sound(data):
    # one output for one input, so an unchanged sound isn't downloaded again
    run = subprocess.run(["ffmpeg", "-v", "error", "-i", "pipe:0", "-map_metadata", "-1", "-c:a", "libvorbis",
                          "-q:a", "5", "-fflags", "+bitexact", "-flags:a", "+bitexact", "-f", "ogg", "pipe:1"],
                         input=data, stdout=subprocess.PIPE, check=True)
    return run.stdout


def convert(job):
    path, name = job
    with zipfile.ZipFile(path) as z:
        data = z.read(name)
        size = z.getinfo(name).compress_size
    small = (image if name.lower().endswith(".tga") else sound)(data)
    return small if small and len(small) < size else None


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    source, target = sys.argv[1:]
    with zipfile.ZipFile(source) as z:
        infos = z.infolist()
    names = {i.filename.lower() for i in infos}
    jobs = {}
    for i in infos:
        base, ext = os.path.splitext(i.filename)
        if os.path.basename(base).lower().startswith("icon_"):
            continue    # the player menu lists these by their extension
        elif ext.lower() == ".tga" and i.compress_size >= MIN_IMAGE:
            others = (".jpg", ".jpeg", ".png")
            new = base + ".jpg"
        elif ext.lower() == ".wav" and i.compress_size >= MIN_SOUND:
            others = (".ogg", ".opus")
            new = base + ".ogg"
        else:
            continue
        # not where the engine could mean another file by the new name
        if not any(base.lower() + o in names for o in others):
            jobs[i.filename] = new

    writer = make_pak.Writer(target)
    with ProcessPoolExecutor() as pool:
        converted = dict(zip(jobs, pool.map(convert, [(source, n) for n in jobs], chunksize=8)))
    before = after = 0
    with zipfile.ZipFile(source) as z, open(source, "rb") as raw:
        for i in infos:
            small = converted.get(i.filename)
            if small:
                before += i.compress_size
                after += len(small)
                writer.add_raw(jobs[i.filename], 0, 0, 0, 0x5C21, zipfile.crc32(small), len(small), len(small), small)
                continue
            raw.seek(i.header_offset + 26)
            name_length, extra_length = struct.unpack("<HH", raw.read(4))
            raw.seek(i.header_offset + 30 + name_length + extra_length)
            writer.add_raw(i.filename, i.compress_type, i.flag_bits & 0x800, 0, 0x5C21, i.CRC,
                           i.compress_size, i.file_size, raw.read(i.compress_size))
    writer.close()
    count = sum(1 for c in converted.values() if c)
    print(f"{count} files shrunk from {before / 1e6:.0f} to {after / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
