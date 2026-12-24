#!/bin/bash
# Runs the browser server from this checkout's builds:
#
#   scripts/build-web.sh dist/web
#   cmake -S . -B build-server -DBUILD_CLIENT=OFF -DBUILD_GAME_QVMS=OFF
#   cmake --build build-server
#   code/web/server/dev.sh
set -euo pipefail

src=$(cd "$(dirname "$0")/../../.." && pwd)
web=${WEB_DIR:-$src/dist/web}
server=${SERVER_BUILD:-$src/build-server}/Release
run=$src/run

for f in "$web/build.json" "$server/smokinguns_dedicated"; do
	[ -f "$f" ] || { echo "missing $f, see the start of $0" >&2; exit 1; }
done
mkdir -p "$run/game/smokinguns"
ln -sf "$server/smokinguns_dedicated" "$run/game/"
ln -sf "$server/modules/smokinguns/qagame.so" "$run/game/smokinguns/"
ln -sf "$web"/build/data-*.pk3 "$run/game/smokinguns/data.pk3"
(cd "$src/code/web/server" && go build -o "$run/browser-server" .)
export WEB_DIR=$web GAME_DIR=$run/game PORT=${PORT:-3000}
exec "$run/browser-server" "$@"
