#!/usr/bin/env python3
"""List the files of a pak that the browser client needs for each map.

usage: web-prefetch.py PAK OUT.json

The browser build fetches these together when a map loads (see code/web/pak.js).
What the list misses still works: the engine fetches it when it comes to it,
which takes a round trip for each file. Watch for "pak: fetching" in the
browser's console to see those.
"""

import fnmatch
import json
import re
import struct
import sys
import zipfile

IMAGES = (".tga", ".jpg", ".png", ".jpeg", ".pcx", ".bmp")
SKY_SIDES = ("_rt", "_bk", "_lf", "_ft", "_up", "_dn")

# needed for the main menu
MENU = """
*.cfg scripts/* ui/*.menu ui/*.txt ui/*.h fonts/* menu/* menu/*/*
ui/wq3_assets/* ui/assets/* ui/bg/* ui/players/* gfx/2d/* gfx/misc/* hud/crosshair* models/wq3_players/*/icon_*
sound/misc/* sound/feedback/* gameinfo.txt music/menu.ogg
""".split()

# needed whatever the map is
COMMON = MENU + """
hud/* hud/*/* gfx/* gfx/*/* gfx/*/*/* wqfx/* particles/* sprites/*
models/weapons2/* models/weapons2/*/* models/weaphits/* models/ammo/* models/ammo/*/*
models/wq3_players/* models/wq3_players/*/* models/players/*/*
sound/weapons/* sound/weapons/*/* sound/player/* sound/player/*/* sound/footsteps/*
models/items/* models/powerups/*/* models/gibs/* models/misc/* textures/effects/*
sound/gibs/* sound/damage/* music/duel_start* music/track*
sound/items/* sound/movers/*/* sound/world/*
""".split()


class Pak:
    def __init__(self, path):
        self.zip = zipfile.ZipFile(path)
        self.names = {}
        for info in self.zip.infolist():
            if not info.filename.endswith("/"):
                self.names.setdefault(info.filename.lower(), info)

    def read(self, name):
        return self.zip.read(self.names[name])

    def image(self, name):
        """the file the renderer loads for an image name"""
        name = name.lower().replace("\\", "/")
        base = name[:name.rindex(".")] if name.endswith(IMAGES) else name
        for candidate in (name, *(base + ext for ext in IMAGES)):
            if candidate in self.names:
                return candidate
        return None


def shaders(pak):
    """shader name -> the images it uses"""
    found = {}
    for path in sorted(n for n in pak.names if n.startswith("scripts/") and n.endswith(".shader")):
        text = pak.read(path).decode("latin1")
        text = re.sub(r"/\*.*?\*/", " ", re.sub(r"//[^\n]*", "", text), flags=re.S)
        depth, name, images = 0, None, None
        for line in re.sub(r"([{}])", r"\n\1\n", text).split("\n"):
            words = line.lower().split()
            if not words:
                continue
            if words[0] == "{":
                depth += 1
                if depth == 1:
                    images = set()
            elif words[0] == "}":
                depth -= 1
                if depth == 0 and name:
                    found.setdefault(name, images)
                    name = None
            elif depth == 0:
                name = words[0].strip('"')
            elif words[0] in ("map", "clampmap") and len(words) > 1:
                images.add(words[1])
            elif words[0] in ("animmap", "clampanimmap"):
                images.update(words[2:])
            elif words[0] == "skyparms" and len(words) > 1 and words[1] != "-":
                images.update(words[1] + side for side in SKY_SIDES)
    return found


class Needs:
    def __init__(self, pak):
        self.pak, self.shaders, self.files = pak, shaders(pak), set()

    def shader(self, name):
        name = name.lower().replace("\\", "/")
        if name.endswith(IMAGES):
            name = name[:name.rindex(".")]
        for image in self.shaders.get(name, {name}):
            if not image.startswith(("$", "*")):
                self.file(self.pak.image(image))

    def file(self, name):
        if name and name.lower() in self.pak.names:
            self.files.add(name.lower())

    def model(self, name):
        name = name.lower()
        if name in self.files or name not in self.pak.names or not name.endswith(".md3"):
            return
        self.file(name)
        data = self.pak.read(name)
        if data[:4] != b"IDP3":
            return
        surfaces, offset = struct.unpack_from("<i", data, 84)[0], struct.unpack_from("<i", data, 100)[0]
        for _ in range(surfaces):
            count, = struct.unpack_from("<i", data, offset + 76)
            at, = struct.unpack_from("<i", data, offset + 92)
            for i in range(count):
                self.shader(string(data, offset + at + 68 * i))
            offset += struct.unpack_from("<i", data, offset + 104)[0]


def string(data, at, size=64):
    return data[at:at + size].split(b"\0")[0].decode("latin1")


def map_files(pak, table, name):
    needs = Needs.__new__(Needs)
    needs.pak, needs.shaders, needs.files = pak, table, set()
    needs.file(f"maps/{name}.bsp")
    needs.file(pak.image(f"levelshots/{name}"))
    for ext in ("tex", "cfg"):
        needs.file(f"maps/{name}.{ext}")

    data = pak.read(f"maps/{name}.bsp")
    entities_at, entities_size, shaders_at, shaders_size = struct.unpack_from("<4i", data, 8)
    for at in range(shaders_at, shaders_at + shaders_size, 72):
        needs.shader(string(data, at))
    # surfaces with their lightmaps as images of their own
    for file in pak.names:
        if file.startswith(f"maps/{name}/"):
            needs.file(file)

    entities = data[entities_at:entities_at + entities_size].decode("latin1")
    for value in re.findall(r'"[^"\n]*"\s+"([^"\n]*)"', entities):
        value = value.lower().replace("\\", "/")
        for word in value.split():
            if word.endswith(".md3"):
                needs.model(word)
            elif word.startswith(("sound/", "music/")):
                needs.file(word if "." in word else word + ".wav")
    return needs.files


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    pak = Pak(sys.argv[1])
    table = shaders(pak)
    size = lambda files: sum(pak.names[f].compress_size for f in files) / 1e6

    menu = {n for n in pak.names if any(fnmatch.fnmatchcase(n, p) for p in MENU)}
    common = {n for n in pak.names if any(fnmatch.fnmatchcase(n, p) for p in COMMON)}
    bots = {n for n in pak.names if n.startswith("botfiles/")}
    maps = {}
    for file in sorted(pak.names):
        match = re.fullmatch(r"maps/([^/]+)\.bsp", file)
        if match:
            maps[match[1]] = sorted(map_files(pak, table, match[1]) - common)
            print(f"{match[1]:24} {len(maps[match[1]]):4} files {size(maps[match[1]]):6.1f} MB")
    print(f"{'bots':24} {len(bots):4} files {size(bots):6.1f} MB")
    print(f"{'menu':24} {len(menu):4} files {size(menu):6.1f} MB")
    print(f"{'common':24} {len(common):4} files {size(common):6.1f} MB")
    with open(sys.argv[2], "w") as f:
        json.dump({"menu": sorted(menu), "common": sorted(common), "bots": sorted(bots), "maps": maps}, f, separators=(",", ":"))


if __name__ == "__main__":
    main()
