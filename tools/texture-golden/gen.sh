#!/bin/sh
# gen.sh <larp checkout> <work dir> <out file>: builds gen.rs against a copy
# of the fork's texture.rs in <work dir> (nothing is written in the fork)
# and writes the golden digests.
set -e
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$2"
cp "$1/crates/larp-formats/src/texture.rs" "$2/texture.rs"
cp "$here/gen.rs" "$2/main.rs"
rustc -O --edition 2024 -A dead_code -o "$2/gen" "$2/main.rs"
"$2/gen" > "$3"
"$2/gen" textures > "$(dirname "$3")/textures.txt"
wc -l "$3" "$(dirname "$3")/textures.txt"
