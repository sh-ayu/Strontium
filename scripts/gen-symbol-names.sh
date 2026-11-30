#!/usr/bin/env bash
# Extracts MSVC-mangled names of every function declared in SDK headers that contain MCAPI, using
# clang's JSON AST dump. The output is copied to mods/Strontium/symbols/names.txt, and
# "/stro symbols" in game turns it into an RVA -> name map for /stro sample reports.
#
# Usage: scripts/gen-symbol-names.sh <levilamina include dir> <output file>
set -euo pipefail
INCLUDE="$1"
OUT="$2"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

(cd "$INCLUDE" && grep -rl "MCAPI" mc --include=*.h) | sort > "$WORK/headers.txt"
split -l 80 -d -a 3 "$WORK/headers.txt" "$WORK/batch_"
run() {
    sed 's|.*|#include "&"|' "$1" > "$1.cpp"
    clang-cl /std:c++latest /utf-8 /DNOMINMAX /DUNICODE /D_HAS_CXX23=1 /DLL_PLAT_C -I"$INCLUDE" /Zs \
        -Xclang -ast-dump=json "$1.cpp" 2>/dev/null |
        grep -o '"mangledName": *"[^"]*"' | sed 's/.*: *"//;s/"$//' | sort -u > "$1.names"
}
n=0
for b in "$WORK"/batch_???; do
    run "$b" &
    n=$((n + 1))
    if [ $((n % 4)) -eq 0 ]; then wait; fi
done
wait
# Drop names that are clearly standard-library members; names with std types as parameters stay.
cat "$WORK"/*.names | grep '^?' | grep -v '^?[^@]*@std@@\|^??.*@std@@[A-Z]*$' | sort -u > "$OUT"
wc -l "$OUT"
