Smokin' Guns Unofficial Builds
======

I used to play this game at work every day with my coworkers and loved it.
It's getting hard to run on modern operating systems.  This is an attempt to
make unofficial builds as well as some minor improvements.

This is an **unofficial** project.  It is not made or endorsed by the
Smokin' Guns team.  The official game is at <https://www.smokin-guns.org>.

Download
----

**[Latest release](https://github.com/jewel/SmokinGuns/releases/latest)**

Each build is a single file with the whole game inside.  There is nothing else
to download or install:

* Linux (x86_64): [smokinguns-linux-x86_64](https://github.com/jewel/SmokinGuns/releases/latest/download/smokinguns-linux-x86_64).
  Mark it executable and run it.
* Windows (x86_64):
  [smokinguns-windows-x86_64.exe](https://github.com/jewel/SmokinGuns/releases/latest/download/smokinguns-windows-x86_64.exe)
* macOS (Apple Silicon and Intel):
  [smokinguns-macos.zip](https://github.com/jewel/SmokinGuns/releases/latest/download/smokinguns-macos.zip).  The app
  isn't notarized, so macOS blocks it the first time: try to open it, then go
  to System Settings > Privacy & Security and click Open Anyway.  (Before
  macOS 15, right-click it and pick Open instead.)

To play in a browser, run the browser server on a Linux (x86_64) machine:
[smokinguns-browser-server-linux-x86_64](https://github.com/jewel/SmokinGuns/releases/latest/download/smokinguns-browser-server-linux-x86_64).
It prints the addresses to open.  See [Playing in a browser](#playing-in-a-browser).

Version: 0.1.3.9

Changes from the official Smokin' Guns 1.1 (2012)
----

**Engine**

* Rebased onto the current ioquake3, with SDL 2, CMake, 64-bit builds and
  years of engine bug fixes.
* One self-contained file per platform: the game data and game modules are
  packed into the executable.  The Linux build runs on older distributions
  too.
* Settings are kept in the standard per-user folders (XDG on Linux).
* Each crash on Linux and macOS leaves a log of its own, which is kept for 90
  days, in `~/.local/state/SmokinGuns/crashes` on Linux.
  `scripts/crash-trace.py` adds the names of the functions to it.

**Graphics and display**

* Desktop fullscreen and resizable windows that handle HiDPI screens.
* The graphics settings are now just a Windowed/Fullscreen switch.
* Widescreen support: Hor+ field of view, and the menus and HUD keep their
  proportions on 16:10, 16:9 and ultrawide screens.
* Gamma and brightness work without changing the desktop's gamma.
* Console text is sized to the screen.

**Controls and gameplay**

* New default key binds and raw mouse input.
* Weapons switch right away from the mouse wheel and number keys, and the
  weapon list is shown briefly when you do.
* Zoom sensitivity matches the zoom.
* Steadier movement: fixed 125 Hz physics and a 250 fps cap.
* Riding out wifi stalls of up to 2 seconds without freezing the player.
* 44.1 kHz sound.

**Multiplayer**

* Push-to-talk voice chat to everyone (T) or your team (V).
* LAN servers show up in the server browser.
* Everyone needs the same version as the host; anyone else is told which one
  the host has.
* 64 players by default.
* A join window when a map starts, with your name, face, the team rosters
  and team buttons.  Players who pick a team during buy time play that round.
* The host can change the settings, bots, map and gametype of a running game
  from Game Setup in the in-game menu.
* Create Server starts out as Bank Robbery on a random map, 4 against 4 with
  bots on the Auto skill, and goes through the other maps in random order.
* When the host leaves, everyone is disconnected instead of being left
  waiting.

**Bots**

* Bots fill the empty places on both teams.  Whoever joins goes on where one of
  them was, with its health and weapons, and a bot comes back when they leave.
  "Fill up with bots" in Game Setup says how many, and No lets you choose each bot.
  On a dedicated server it is `bot_minplayers`, and `g_shuffleMaps 1` shuffles
  the maps.
* Bots can play Bank Robbery: robbers blow open safes, carry the gold out and
  escape.  They go another way each round.
* Defender bots think ahead: they watch the ways the robbers might take, tell
  each other and the people on their team what they see, and once the gold is
  gone they try to cut it off on its way out.
* Bots walk when somebody might hear them and run once they've been spotted, and
  take a few seconds to buy their guns.
* The Auto skill keeps the game close: bots get better when the players win and
  worse when they lose.
* Bots no longer see behind them, shoot through walls at sounds or hit nearly
  everything far away.
* With `g_recordGames 1` in the console, the host keeps a record of each game in
  `records/`, with everyone's movements and shots but no names or chat.
  `scripts/record-stats.py` summarizes them.
* Robber bots can rob every vault of every Bank Robbery map, as long as nobody
  stops them.
* Many fixes for bots getting stuck, looping, or opening doors and trapdoors
  at the wrong time.

Playing in a browser
----

The browser server is a single file too.  Whoever opens its address in Chrome or
Edge (137 or later) gets the game, with nothing to install:

    chmod +x smokinguns-browser-server-linux-x86_64
    ./smokinguns-browser-server-linux-x86_64

* Multiplayer in the menu joins the server's own game, which starts on a random
  Bank Robbery map with 4 against 4 bots, whose places people take as they join.
  The next map is a random one too.  Single player runs in the browser, against bots.
* Everybody can change the map, gametype, bots and settings from Game Setup.
* Anybody who can reach the address can play, so keep it to your own network or
  put a proxy with a login in front.
* The first game downloads about 55 MB, and later maps 2 to 20 MB each.
* `-addr :9000` listens on another port, `-maps 'dm_*'` starts on other maps,
  and `-cfg my.cfg` adds settings for the game server.  `-help` lists the rest.
* Voice chat, and Ctrl in full screen, need `https`, or `localhost`.

Building
----

The release builds need the game data from the official Smokin' Guns 1.1.
`scripts/fetch-data.sh` downloads it into `SmokinGuns.orig`, from the unmodified
copy kept in this repository's
[gamedata-1.1 release](https://github.com/jewel/SmokinGuns/releases/tag/v1.1)
or, failing that, from <https://www.smokin-guns.org/downloads>.

* Linux: `scripts/release-chroot.sh` builds in a Debian bullseye chroot.
* Windows: `scripts/build-windows.sh` cross-builds with MinGW-w64.
* macOS: `scripts/build-release.sh` on a Mac with Xcode's command line tools,
  CMake and Ninja (`brew install cmake ninja`).  The app runs on both Apple
  Silicon and Intel.
* Browser server: `scripts/fetch-emsdk.sh` once for Emscripten, and then
  `scripts/build-browser-server.sh`.  It also needs Go, CMake, Ninja, ffmpeg,
  unzip and Pillow for Python.  See `code/web/README.md`.

The results land in `dist/`.

Making a release
----

1. Bump `PROJECT_VERSION` in `cmake/identity.cmake`.
2. Tag the commit with the version, e.g. `v0.1.3.0`, and push the tag.
3. GitHub Actions builds Linux, Windows, macOS and the browser server, attaches
   them to a draft release and publishes it as the latest, which the download
   links above go to.  When GitHub has no macOS runner free, that build is
   retried by itself.
4. If a build fails, the release stays a draft.  A missing build can be attached
   by hand, e.g. `gh release upload v0.1.3.0 dist/smokinguns-macos.zip`, and the
   draft published with "Set as the latest release" ticked.

License
----

The engine and game code are GPL v2 (see `COPYING.txt`).  The game data comes
from the official Smokin' Guns 1.1 release and is under the Smokin' Guns
license.  This is built on [ioquake3](https://github.com/ioquake/ioq3); its
original README is in `README.ioquake3.md`.
