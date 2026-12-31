#!/usr/bin/env python3
"""Summarize game records (g_recordGames, see code/game/g_record.c): how
well people and bots shoot by distance, how bots notice enemies, how much
their routes vary and how often they stand around.

usage: record-stats.py FILE_OR_DIRECTORY...
"""

import collections
import concurrent.futures
import glob
import itertools
import math
import os
import sys

RANGES = [(0, 300), (300, 600), (600, 1000), (1000, 1500), (1500, 99999)]
CELL = 384              # units; a route is the set of cells it went through
ROUTE_MSEC = 15000      # of the start of each round


def who(bot):
    return "bots" if bot else "people"


def load(path):
    """Everything the summary needs from one file."""
    out = {"shots": [], "notices": [], "routes": [], "still": collections.Counter(),
           "results": [], "kills": collections.Counter()}
    bot, tracks, mapname = {}, collections.defaultdict(list), "?"
    shots = {}
    # the last line is cut short if the game was killed
    lines = open(path, errors="replace").read().split("\n")[:-1]

    def end_round():
        for c, t in tracks.items():
            if len(t) < 20:
                continue
            side = "robbers" if t[0][5] & 16 else "defenders"
            cells = frozenset((x // CELL, y // CELL) for when, x, y, *_ in t if when - t[0][0] < ROUTE_MSEC)
            out["routes"].append((who(bot.get(c)), mapname, side, cells))
            for i in range(0, len(t) - 25, 25):    # five seconds
                far = max(math.dist(t[i][1:4], q[1:4]) for q in t[i:i + 26])
                out["still"][who(bot.get(c)), mapname, side, far < 48] += 1
        tracks.clear()

    for line in lines:
        f = line.split()
        if not f:
            continue
        if f[0] == "#":
            mapname = f[4]
        elif f[0] == "C":
            bot[int(f[2])] = f[4] == "1"
        elif f[0] == "M":
            tracks[int(f[2])].append((int(f[1]), int(f[3]), int(f[4]), int(f[5]), 0, int(f[10])))
        elif f[0] == "S":
            # only shots that were meant for someone
            if int(f[4]) >= 0 and int(f[6]) <= 15:
                shot = [who(bot.get(int(f[2]))), int(f[5]), 0]
                out["shots"].append(shot)
                shots[int(f[2])] = (int(f[1]), shot)
        elif f[0] == "H":
            when, shot = shots.get(int(f[2]), (-1, None))
            if when == int(f[1]):
                shot[2] = 1
        elif f[0] == "K":
            k, v = int(f[2]), int(f[3])
            if k in bot and k != v:
                out["kills"][who(bot[k]), who(bot.get(v))] += 1
        elif f[0] == "N":
            out["notices"].append((int(f[4]), int(f[5]), f[6] == "1"))
        elif f[0] == "R":
            end_round()
        elif f[0] == "E":
            out["results"].append(f[2])
    end_round()
    return out


def main():
    paths = []
    for a in sys.argv[1:]:
        paths += glob.glob(os.path.join(a, "**/records/*.txt"), recursive=True) + \
            glob.glob(os.path.join(a, "*.txt")) if os.path.isdir(a) else [a]
    if not paths:
        sys.exit(__doc__)
    with concurrent.futures.ProcessPoolExecutor() as pool:
        games = list(pool.map(load, sorted(set(paths))))
    print(f"{len(games)} games, rounds: {dict(collections.Counter(r for g in games for r in g['results']))}")
    kills = sum((g["kills"] for g in games), collections.Counter())
    print("kills:", ", ".join(f"{k} killed {v} {n}" for (k, v), n in kills.items()))

    print("\nhits per aimed shot, by distance")
    for p in ("people", "bots"):
        shots = [s for g in games for s in g["shots"] if s[0] == p]
        if shots:
            row = []
            for lo, hi in RANGES:
                hit = [s[2] for s in shots if lo <= s[1] < hi]
                row.append(f"{lo}+: {100 * sum(hit) / len(hit):.0f}% of {len(hit)}" if hit else f"{lo}+: -")
            print(f"  {p:7s}", "  ".join(row))

    notices = [n for g in games for n in g["notices"]]
    if notices:
        seen = [n for n in notices if not n[2]]
        behind = [n for n in seen if n[0] > 90]
        print(f"\nbots noticed enemies {len(notices)} times: {len(seen)} by sight, "
              f"{len(behind)} ({100 * len(behind) / max(1, len(seen)):.0f}%) of those behind them")

    print("\nroutes in the first 15 s of a round: shared ground between two rounds, and "
          "5 s spells spent within a few steps")
    routes, still = collections.defaultdict(list), sum((g["still"] for g in games), collections.Counter())
    for g in games:
        for p, m, side, cells in g["routes"]:
            routes[p, m, side].append(cells)
    for key in sorted(routes):
        pairs = [len(a & b) / len(a | b) for a, b in itertools.islice(itertools.combinations(routes[key], 2), 5000)]
        n = still[key + (True,)] + still[key + (False,)]
        print(f"  {key[0]:7s}{key[1]:20s}{key[2]:10s}{len(routes[key]):4d} routes  "
              f"shared {100 * sum(pairs) / max(1, len(pairs)):3.0f}%  still {100 * still[key + (True,)] / max(1, n):3.0f}%")


if __name__ == "__main__":
    main()
