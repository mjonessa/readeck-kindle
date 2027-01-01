#!/bin/sh
# Text drawn by src/glyph.c has to look exactly as FBInk draws it
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir "$T/ours" "$T/fbink"
export ASAN_OPTIONS=detect_leaks=0 LD_PRELOAD="$(gcc -print-file-name=libasan.so) $ROOT/$2"
"$1" "$ROOT/kual/readeck/fonts" "$T/ours/" >"$T/ours/widths" 2>"$T/err" || { cat "$T/err"; echo "FAIL: text test"; exit 1; }
RK_FBINK_TEXT=1 "$1" "$ROOT/kual/readeck/fonts" "$T/fbink/" >"$T/fbink/widths" 2>/dev/null
unset LD_PRELOAD
diff -rq "$T/ours" "$T/fbink" || { echo "FAIL: our text differs from FBInk's"; exit 1; }
echo "text test passed ($(wc -l <"$T/ours/widths") strings look the same as FBInk's)"
