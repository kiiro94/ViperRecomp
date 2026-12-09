#!/bin/sh
# Disassemble and translate each given game folder's Data/race.bin into build/<version>/ (v10, v11).
# Usage: tools/gen.sh <python> <build dir> <game folder>...   (run by `make gen`; missing folders are skipped)
PY=$1; B=$2; shift 2
n=0
for g in "$@"; do
    exe="$g/Data/race.bin"
    if [ ! -f "$exe" ]; then echo "gen: skipping \"$g\" (no Data/race.bin)"; continue; fi
    v=$($PY tools/lift.py "$exe" --print-version | tr -d '\r') || exit 1      # (\r: Windows Python)
    [ -n "$v" ] || exit 1
    echo "gen: \"$g\" is $v"
    mkdir -p analysis "$B/$v"
    $PY tools/disasm.py "$exe" "analysis/$v.db" > /dev/null || exit 1
    rm -f "$B/$v"/gen_*.c "$B/$v"/gen_*.o "$B/$v/gen.h"
    $PY tools/lift.py "$exe" "analysis/$v.db" --all "$B/$v/" | tail -1 || exit 1
    n=$((n + 1))
done
[ $n -gt 0 ] || { echo "gen: no game folder found (GAMES=...)"; exit 1; }
