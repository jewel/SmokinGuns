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
#
# PARTS picks some of the steps, so that a container build can keep the results
# of the slow ones (default: "shrink pak engine pages"):
#   shrink  make the original game data smaller, into BUILD_DIR/base.pk3
#           and BUILD_DIR/intro.mp4
#   pak     add our own files to that and put it in OUT_DIR
#   engine  compile the engine and put it in OUT_DIR
#   pages   put the web page in OUT_DIR
set -euo pipefail

src=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$src/dist/web}
data=${2:-$src/SmokinGuns.orig}
build=${BUILD_DIR:-$src/build-web}

parts=" ${PARTS:-shrink pak engine pages} "
wants() { [[ $parts == *" $1 "* ]]; }
mkdir -p "$build" "$out/build"

# everything big has its checksum in its name, so browsers can keep it forever
sum() { cat "$@" | sha256sum | cut -c1-12; }

shrink() {
	for f in "$data/smokinguns/sg_pak0.pk3" "$data/smokinguns/included_fanpak0.pk3" "$data/baseq3/pak0.pk3"; do
		[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
	done
	# the originals never change, so this is done once
	[ "$build/base.pk3" -nt "$src/scripts/web-shrink-pak.py" ] && [ -f "$build/intro.mp4" ] && return
	local args=() f b
	for f in "$data"/smokinguns/*.cfg; do
		b=$(basename "$f")
		[ "$b" = default.cfg ] || args+=("$b=$f")
	done
	python3 "$src/scripts/make-pak.py" "$build/full.pk3" "${args[@]}" \
		"$data/smokinguns/sg_pak0.pk3" "$data/smokinguns/included_fanpak0.pk3" "$data/baseq3/pak0.pk3"
	# the page plays the intro while the game loads. The original has black bars
	# and is made to be shown at 4:3.
	unzip -p "$build/full.pk3" video/idlogo.RoQ > "$build/idlogo.roq"
	ffmpeg -v error -y -i "$build/idlogo.roq" -vf crop=512:288:0:112,setsar=4/3,scale=out_range=tv,format=yuv420p \
		-c:v libx264 -preset veryslow -crf 22 -c:a aac -b:a 96k -movflags +faststart "$build/intro.mp4"
	rm "$build/idlogo.roq"
	python3 "$src/scripts/web-shrink-pak.py" "$build/full.pk3" "$build/base.pk3.new"
	mv "$build/base.pk3.new" "$build/base.pk3"
	rm "$build/full.pk3"
}

pak() {
	# without the times of our files, or each checkout would make another pak
	SOURCE_DATE_EPOCH=1356998400 python3 "$src/scripts/make-pak.py" "$build/data.pk3" "$src/assets" "$build/base.pk3"
	python3 "$src/scripts/web-prefetch.py" "$build/data.pk3" "$build/prefetch.json"
	rm -f "$out"/build/data-* "$out"/build/prefetch-* "$out"/build/intro-*
	cp "$build/intro.mp4" "$out/build/intro-$(sum "$build/intro.mp4").mp4"
	cp "$build/data.pk3" "$out/build/data-$(sum "$build/data.pk3").pk3"
	local prefetch=$out/build/prefetch-$(sum "$build/prefetch.json").json
	cp "$build/prefetch.json" "$prefetch"
	gzip -9kfn "$prefetch"
}

engine() {
	emcmake cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
	cmake --build "$build"
	local js=$build/Release/smokinguns.js wasm=$build/Release/smokinguns.wasm
	local dir=$out/build/engine-$(sum "$js" "$wasm")
	rm -rf "$out"/build/engine-*
	mkdir "$dir"
	cp "$js" "$wasm" "$dir/"
	gzip -9kfn "$dir"/*
}

pages() {
	cp "$src"/code/web/{index.html,client.js,input.js,intro.js,pak.js} "$out/"
	# the one from below, when nobody changed it, goes by the old names
	if cmp -s "$out/build.json" "$out/config.json"; then rm "$out/config.json"; fi
	(cd "$out" && cat > build.json <<EOF
{"engine": "$(ls build/engine-*/smokinguns.js)", "pak": "$(ls build/data-*.pk3)", "prefetch": "$(ls build/prefetch-*.json)", "intro": "$(ls build/intro-*.mp4)"}
EOF
	)
	# without a server of its own the game is played against bots
	[ -f "$out/config.json" ] || cp "$out/build.json" "$out/config.json"
}

if wants engine; then engine & compile=$!; fi
if wants shrink; then shrink; fi
if wants pak; then pak; fi
if wants engine; then wait $compile; fi
if wants pages; then pages; fi
du -sh "$out"
