#!/bin/sh
# KUAL -> Readeck -> Undo last update: put back the version an in-app update replaced (.previous/).
# Your library and settings are left as they are.
if [ "$1" = "--copy" ]; then BASE="$2"; else BASE="$(cd "$(dirname "$0")/.." && pwd)"; fi
PREV="$BASE/.previous"
say() { eips 0 0 "Readeck: $1" >/dev/null 2>&1; echo "$1"; }
[ -s "$PREV/bin/readeck" ] || { say "no earlier version kept"; exit 1; }
PIDF=/tmp/readeck-kindle/readeck.pid
if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then say "close Readeck first"; exit 1; fi
# the copy below replaces this script too: run from a copy in /tmp
if [ "$1" != "--copy" ]; then
	cp "$0" /tmp/readeck-rollback.sh && exec sh /tmp/readeck-rollback.sh --copy "$BASE"
fi
rm -f "$BASE/bin/readeck.new" "$BASE/bin/readeck.sh.new"
# files the newer version added go too (data/, config.ini and fonts/own/ stay)
(cd "$BASE" && find . -type f) | while read -r f; do
	case "$f" in ./data/* | ./config.ini | ./fonts/own/* | ./.previous/*) continue ;; esac
	[ -e "$PREV/$f" ] || rm -f "$BASE/$f"
done
cp -r "$PREV/." "$BASE/" && chmod +x "$BASE/bin/"*.sh "$BASE/bin/readeck" "$BASE/bin/rk-cli" 2>/dev/null
rm -rf "$PREV"
say "restored the previous version"
rm -f /tmp/readeck-rollback.sh
