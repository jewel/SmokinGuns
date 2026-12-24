#!/bin/bash
# Gets the Emscripten SDK that the browser build is made with.
#
# usage: scripts/fetch-emsdk.sh [DIR]
#
# DIR is where to put it (default: build-emsdk).
set -euo pipefail

src=$(cd "$(dirname "$0")/.." && pwd)
dir=${1:-$src/build-emsdk}
version=7.0.5

[ -d "$dir" ] || git clone --quiet --depth 1 --branch $version https://github.com/emscripten-core/emsdk "$dir"
"$dir/emsdk" install $version
"$dir/emsdk" activate $version
