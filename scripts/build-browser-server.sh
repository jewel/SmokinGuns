#!/bin/bash
# Builds the single-file browser server for Linux: the web server with the
# browser build and the dedicated server embedded, and the game data appended
# as a pak. See code/web/README.md.
#
# usage: scripts/build-browser-server.sh [DATA_DIR]
#
# DATA_DIR is an installed copy of Smokin' Guns 1.1 to take the game data from
# (default: SmokinGuns.orig). Needs what scripts/build-web.sh does, and Go.
# scripts/fetch-emsdk.sh gets Emscripten, if it isn't in PATH. The dedicated
# server is built like the Linux release, in the chroot of
# scripts/release-chroot.sh, so that the result runs on older distributions.
# With CHROOT= it is built right here instead, for trying things out.
set -euo pipefail

src=$(cd "$(dirname "$0")/.." && pwd)
data=${1:-$src/SmokinGuns.orig}
web=$src/build-browser-server
go=$src/code/web/server
bundle=$go/bundle

if ! command -v emcc >/dev/null; then
	[ -f "$src/build-emsdk/emsdk_env.sh" ] || { echo "no Emscripten; run scripts/fetch-emsdk.sh" >&2; exit 1; }
	EMSDK_QUIET=1 . "$src/build-emsdk/emsdk_env.sh"
fi

if [ -n "${CHROOT-yes}" ]; then
	server=$src/build-release-server
	PART=server "$src/scripts/release-chroot.sh"
else
	server=$src/build-server
	cmake -S "$src" -B "$server" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_CLIENT=OFF -DBUILD_GAME_QVMS=OFF
	cmake --build "$server"
fi
"$src/scripts/build-web.sh" "$web" "$data"

find "$bundle" -mindepth 1 ! -name .gitignore -delete
mkdir -p "$bundle/web/build" "$bundle/game/smokinguns"
cp "$web"/*.{html,js} "$web/build.json" "$bundle/web/"
for f in "$web"/build/*; do
	case $f in
		*.pk3) pak=$f ;;
		*) cp -r "$f" "$bundle/web/build/" ;;
	esac
done
cp "$server/Release/smokinguns_dedicated" "$bundle/game/"
cp "$server/Release/modules/smokinguns/qagame.so" "$bundle/game/smokinguns/"
strip -g "$bundle/game/smokinguns_dedicated" "$bundle/game/smokinguns/qagame.so"

mkdir -p "$src/dist"
target=$src/dist/smokinguns-browser-server-linux-x86_64
(cd "$go" && go vet ./... && go test ./... && CGO_ENABLED=0 GOARCH=amd64 go build -trimpath -ldflags="-s -w" -o "$web/server" .)
cat "$web/server" "$pak" > "$target"
chmod 755 "$target"
ls -l "$target"
