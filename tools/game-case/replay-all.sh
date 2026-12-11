#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Replays every case of one program (case folders <cases>/<program>-e<exec>)
# and counts the verdicts: match (bit for bit, and the game changed some
# texels), differs, or checks nothing (the game's outputs equal the
# textures' contents before). Exits non-zero if any case differs.
# Usage: replay-all.sh <rig> <cases> <program>
set -u
rig=$1 cases=$2 program=$3
match=0 differs=0 nothing=0 n=0
for c in "$cases/$program"-e*; do
    [ -f "$c/case.txt" ] || continue
    n=$((n + 1))
    out=$("$rig" gamecase "$c" 2>&1 | tail -1)
    case $out in
        *"bit for bit"*) match=$((match + 1)) ;;
        *DIFFERS*) differs=$((differs + 1)); echo "  ${c##*/}: differs" ;;
        *"checks nothing"*) nothing=$((nothing + 1)) ;;
        *) differs=$((differs + 1)); echo "  ${c##*/}: $out" ;;
    esac
done
echo "$program: $n executions: $match match bit for bit, $differs differ, $nothing check nothing"
[ "$differs" -eq 0 ]
