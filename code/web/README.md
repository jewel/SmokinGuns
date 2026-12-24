The game in the browser
====

`scripts/build-web.sh` builds the client with Emscripten into a directory for a
web server.  It runs in current Chrome and Edge (137 or later), which can pause
WebAssembly while something is fetched (JSPI) and capture the keyboard.

    scripts/fetch-emsdk.sh
    . build-emsdk/emsdk_env.sh
    scripts/build-web.sh dist/web

The build is made with emsdk 7.0.5 and also needs CMake, Ninja, ffmpeg, unzip and
Pillow for Python.

How it differs from the desktop builds
----

* The OpenGL 2 renderer draws with WebGL 2.  `assets/web.cfg` turns its extra
  effects off, so it looks like the desktop game.
* The game modules are linked in, as the browser can't load them later.
  `scripts/wasm-isolate-module.py` keeps their symbols and data apart, and
  their data is reset each time one is loaded.
* The game data is one pak that isn't downloaded as a whole.  `pak.js` gets the
  files the engine reads with range requests and keeps them in IndexedDB, by
  their checksums, so a new version only costs what changed.  When a map loads,
  the files on its list from `scripts/web-prefetch.py` are fetched together;
  "pak: fetching" in the console shows files that weren't on it.
* `scripts/web-shrink-pak.py` turns images without transparency into JPEG and
  long sounds into Ogg.  The first map then takes about 55 MB, later ones 2 to
  20 MB.  The menu shows after the first 5, and the rest follows meanwhile.
* The page shows the intro, as H.264, while the game loads.
  It starts with a click, because Chrome allows no sound before one.
* Settings are kept in the browser's `localStorage`, so each browser has its own.
* The page has keys of its own to look after, see `input.js`.  In a window Ctrl
  never reaches the game, because Ctrl+W would close the tab.  C crouches.
  Losing the mouse counts as Esc.

The browser server
----

`server/` is a Go program that does everything below: it serves the build,
starts the dedicated server when the first person opens the page, passes packets
between the two, and stops the dedicated server ten minutes after the last one
left.  The next game starts over with the settings of `server/server.cfg`.

`scripts/build-browser-server.sh` makes the release of it, a single file with
the build, the dedicated server and the game data in it.  `server/dev.sh` runs it
from the builds in a checkout.  The options can also be set in the environment:

| Option | Environment | What it is |
| --- | --- | --- |
| `-addr` | `PORT` | Where to listen, `:8080` by default. |
| `-cfg` | `SERVER_CFG` | A file with more settings for the dedicated server. |
| `-maps` | `MAPS` | The maps to start on, `br_*` by default. |
| `-user-header` | `USER_HEADER` | The request header in which a proxy says who is signed in.  Their name is then made from the address, pat.smith@example.com being "Pat Smith", and can't be changed. Only use this when nobody can get around the proxy. |
| `-web`, `-game` | `WEB_DIR`, `GAME_DIR` | Directories to use instead of what is in the file. |

What the web server has to do
----

* Answer range requests (`206`) for the pak, without compressing it.
* Send a `Content-Security-Policy` that has `'wasm-unsafe-eval'` in
  `script-src`, if it sends one at all.
* Serve `config.json`:

  | Key | What it is |
  | --- | --- |
  | `engine`, `pak`, `prefetch`, `intro` | From `build.json`, which the build writes. |
  | `relay` | Address of a relay to a game server, which Multiplayer in the menu joins.  Without it there is only single player. |
  | `name` | The player's name, which they then can't change. |
  | `map` | The map to start right away without a relay.  Otherwise the main menu shows. |
  | `title` | For the top bar. |
  | `args` | More arguments for the engine. |

  The build writes one without a relay, enough for a plain web server.

The relay
----

A browser can't send UDP packets, so the page opens a WebSocket to a relay
beside the game server.  The browser server has one.

* The relay's first message is text: `{"session": "...", "map": "..."}`, sent
  once the game server answers.  The session is different for each start of the
  game server; when it changes, the page joins again.
* After that each binary message is a packet, the same in both directions.  The
  relay gives each player a UDP port of their own.
* The page connects again by itself when the connection closes.
* `lockname <address:port> "<name>"` on the server's console sets what the
  player on that port is called, whatever their client says.
  `lockname <address:port>` drops them when they are gone.

Everybody is the host
----

With `g_everyoneHosts 1` on a server, every player gets Game Setup and the Bots
menu as if they were hosting.  This isn't only for browsers.  See
`code/game/g_host.c` for what they may change.
