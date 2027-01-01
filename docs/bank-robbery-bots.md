# Bank Robbery bots

Robbers don't use the bot library's map of the level (the AAS), as it leaves
out most vaults, cellars and escapes. At map load `code/game/ai_nav.c` walks
the whole map the way a player would and keeps what it finds as a graph:
every spot a player can stand, 16 units apart, and the steps, jumps, drops and
ladders between them, along with the door or breakable each depends on. It
takes up to a few seconds. `code/game/ai_rob.c` has the robbers follow it: to
the door to blow, clear of the blast, to the gold and out.

Defenders, and bots in the other games, still go by the AAS. So do robbers
on a map that's too big for the graph.

## Testing

With the defenders hidden, the robbers should get away every time, from each
vault:

    scripts/bot-arena.py --vaults --timescale 40 --rounds 8

Each vault has a game of its own, numbered as the gold is in the map.
Leave out `--vaults` for real games.

| Setting | What it does |
|---|---|
| `bot_br_hide 1` | defenders stay out of it, unseen and unhurt |
| `bot_br_vault n` | robbers only go for the nth vault |
| `bot_br_focus 0` | defenders go out to meet the robbers instead of holding their posts |
| `bot_br_detours 0` | defenders and the old robber code always go the same way |
| `bot_br_debug 1` | logs what each robber is up to every second (`ROBAT`), and where it got stuck; 2 adds the blasts, 3 every move |
