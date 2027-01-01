#!/usr/bin/env python3
"""Work out the bots' navigation for the Bank Robbery maps ahead of time.

usage: bake-nav.py [--server PATH] [--basepath DIR] [MAP...]

Loads each map on a dedicated server with bot_navbake 1, which writes
maps/<map>.nav, and puts those in assets/maps, where the build packs them
with the game. The game does without one, but then takes up to several seconds
longer to load the map. Run this after changing ai_nav.c or what ai_rob.c
bakes, having counted up NAV_BAKE_VERSION there.
"""

import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
spec = importlib.util.spec_from_file_location("arena", os.path.join(ROOT, "scripts/bot-arena.py"))
arena = importlib.util.module_from_spec(spec)
spec.loader.exec_module(arena)


def bake(args, index, name):
    home = tempfile.mkdtemp(prefix="sgbake-")
    proc = subprocess.Popen(
        [args.server, "+set", "fs_basepath", args.basepath, "+set", "fs_homepath", home,
         "+set", "dedicated", "1", "+set", "net_port", str(27400 + index), "+set", "sv_pure", "0",
         "+set", "vm_game", "0", "+set", "g_gametype", "5", "+set", "com_hunkmegs", "256",
         "+set", "bot_minplayers", "0", "+set", "bot_navbake", "1", "+map", name],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", cwd=args.basepath)
    try:
        for line in proc.stdout:
            if line.startswith("Wrote maps/"):
                out = os.path.join(ROOT, "assets/maps", name + ".nav")
                shutil.copy(os.path.join(home, "smokinguns/maps", name + ".nav"), out)
                print(f"{name}: {os.path.getsize(out) // 1024} KB")
                return True
            if "ERROR" in line:
                break
        print(f"{name}: failed", file=sys.stderr)
        return False
    finally:
        proc.kill()
        proc.wait()
        shutil.rmtree(home, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--server", default=os.path.join(ROOT, "build/RelWithDebInfo/smokinguns_dedicated"))
    ap.add_argument("--basepath", default=os.path.join(ROOT, "run"))
    ap.add_argument("maps", nargs="*", default=arena.BR_MAPS)
    args = ap.parse_args()
    with ThreadPoolExecutor(max(1, os.cpu_count() // 2)) as pool:
        ok = list(pool.map(lambda job: bake(args, *job), enumerate(args.maps)))
    sys.exit(not all(ok))


if __name__ == "__main__":
    main()
