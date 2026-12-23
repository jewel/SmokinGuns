#!/bin/bash
# Builds the browser client: a directory to put on a web server.
#
# usage: scripts/build-web.sh [OUT_DIR] [DATA_DIR]
#
# OUT_DIR defaults to dist/web. DATA_DIR is an installed copy of Smokin' Guns
# 1.1 to take the game data from (default: SmokinGuns.orig). Needs emcc of
# Emscripten and ffmpeg in PATH, and Pillow for python3. BUILD_DIR is where to
# compile (default: build-web).
# See code/web/README.md for what the web server has to do.
set -euo pipefail

src=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$src/dist/web}
data=${2:-$src/SmokinGuns.orig}
build=${BUILD_DIR:-$src/build-web}

for f in "$data/smokinguns/sg_pak0.pk3" "$data/smokinguns/included_fanpak0.pk3" "$data/baseq3/pak0.pk3"; do
	[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done

emcmake cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" &
compile=$!

args=("$src/assets")
for f in "$data"/smokinguns/*.cfg; do
	b=$(basename "$f")
	[ "$b" = default.cfg ] || args+=("$b=$f")
done
python3 "$src/scripts/make-pak.py" "$build/full.pk3" "${args[@]}" \
	"$data/smokinguns/sg_pak0.pk3" "$data/smokinguns/included_fanpak0.pk3" "$data/baseq3/pak0.pk3"
python3 "$src/scripts/web-shrink-pak.py" "$build/full.pk3" "$build/data.pk3"
python3 "$src/scripts/web-prefetch.py" "$build/data.pk3" "$build/prefetch.json"
wait $compile

# everything big has its checksum in its name, so browsers can keep it forever
sum() { cat "$@" | sha256sum | cut -c1-12; }
engine=build/engine-$(sum "$build/Release/smokinguns.js" "$build/Release/smokinguns.wasm")
pak=build/data-$(sum "$build/data.pk3").pk3
prefetch=build/prefetch-$(sum "$build/prefetch.json").json

rm -rf "$out/build"
mkdir -p "$out/$engine"
cp "$src"/code/web/{index.html,client.js,input.js,pak.js} "$out/"
cp "$build/Release/smokinguns.js" "$build/Release/smokinguns.wasm" "$out/$engine/"
cp "$build/data.pk3" "$out/$pak"
cp "$build/prefetch.json" "$out/$prefetch"
gzip -9kf "$out/$engine"/* "$out/$prefetch"
cat > "$out/build.json" <<EOF
{"engine": "$engine/smokinguns.js", "pak": "$pak", "prefetch": "$prefetch"}
EOF
# without a server of its own the game is played against bots
[ -f "$out/config.json" ] || cp "$out/build.json" "$out/config.json"
du -sh "$out"
