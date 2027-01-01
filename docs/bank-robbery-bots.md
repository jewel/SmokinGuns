# Bank Robbery bots

Robbers don't use the bot library's map of the level (the AAS), as it leaves
out most vaults, cellars and escapes. At map load `code/game/ai_nav.c` walks
the whole map the way a player would and keeps what it finds as a graph:
every spot a player can stand, 16 units apart, and the steps, jumps, drops and
ladders between them, along with the door or breakable each depends on. `code/game/ai_rob.c` has the robbers follow it: to
the door to blow, clear of the blast, to the gold and out.

Defenders go by the same graph, see below. Bots in the other games still use
the AAS, and so does everybody on a map that's too big for the graph.

Working out the graph takes seconds, so the maps that come with the game have
it ready made, in `assets/maps/<map>.nav`, with the spots to throw dynamite
from. The game works it out at map load when there's no such file, or when it's
for another version of the map. After changing how the graph is made or what a
throw takes, raise `NAV_BAKE_VERSION` in `ai_nav.c` and make the files again:

    scripts/bake-nav.py

That starts the server on each map with `bot_navbake 1`, which has it write
the file.

## Defenders

`code/game/ai_guard.c` works out at map load which ways the robbers might
take: up to three to each vault, and two from there to each way out. It also
looks for 300 spots that some of those can be watched from.

- **Posts.** Each defender takes a spot that adds the most to what the others
  watch already, with some luck in it, so that it's another one each round. It
  looks at where the robbers would come into view. Ways and vaults the robbers
  were seen to use in earlier rounds count for more.
- **What they know.** Only what one of them sees or hears: a robber, the vault
  blown up, the gold lying around or gone. The others know a moment later; the
  better the bots, the sooner. Easy bots don't always listen.
- **Helping.** Good bots go to where a mate has found the robbers; the others
  think again about which way they're coming.
- **Cutting off.** Once the gold is gone, each works out where on the way to
  an exit it can be before the gold is, and they spread over the exits. Which
  exit is more likely goes by how far it is, which way the robber with the gold
  was going, and what the robbers did before.
- **Gold on the ground.** Most of them watch it, the rest the way out.

They tell people on their team too, in the team chat.

## Walking and running

Running can be heard, by people and bots, and walking can't. Robbers run until
they're near the gold, where somebody might hear them, and walk from there.
They run again once they've been spotted, or a mate next to them has, and after
the first stick of dynamite, with the gold, and late in the round. Defenders
run to their first post and to where they're needed, and walk up to a robber
and to another post. Easy bots often don't think of it.

## Testing

With the defenders hidden, the robbers should get away every time, from each
vault:

    scripts/bot-arena.py --vaults --timescale 40 --rounds 8

Each vault has a game of its own, numbered as the gold is in the map.
Leave out `--vaults` for real games, and add `-- +set br_teamrole 3` to have
the red team rob every round, as with `--red-skill 5 --blue-skill 1`.

| Setting | What it does |
|---|---|
| `bot_br_hide 1` | defenders stay out of it, unseen and unhurt |
| `bot_br_vault n` | robbers only go for the nth vault |
| `bot_br_talk 0` | defenders don't say in the team chat what they see |
| `bot_br_focus 0` | defenders go out to meet the robbers instead of holding their posts |
| `bot_br_detours 0` | the old code for maps without the graph always goes the same way |
| `bot_br_debug 1` | logs what each robber is up to every second (`ROBAT`), and where it got stuck; 2 adds the blasts, 3 every move. For defenders, where each is going and why (`GUARDAT`) and what they find out about the gold (`GUARDNEWS`) |
