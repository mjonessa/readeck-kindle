#!/bin/sh
# Install an update zip over this extension (called by the app after it checked the zip's SHA-256).
#   apply-update.sh <zip> <extension dir> <tmp dir>
# - your data/, config.ini and fonts/own/ are never touched;
# - the current version is kept in .previous/ first, so KUAL -> Readeck -> Undo last update can go back;
# - files the new version no longer ships are removed;
# - the running binary and launcher are staged as *.new (overwriting a running executable fails, and
#   sh reads its script as it goes); bin/readeck.sh swaps them in when the app exits;
# - if copying fails halfway, the previous version is put back.
# Exit: 0 installed, 2 the zip isn't a Readeck build, 3 install failed (previous version restored).
ZIP="$1"
BASE="$2"
TMPD="$3"
S="$TMPD/upd"
PREV="$BASE/.previous"

keep() { # paths that belong to the user, not the release
	case "$1" in
		./data | ./data/* | ./config.ini | ./fonts/own | ./fonts/own/* | ./.previous | ./.previous/* | ./bin/*.new) return 0 ;;
	esac
	return 1
}

rm -rf "$S" && mkdir -p "$S" || exit 3
cd "$S" || exit 3
unzip -q "$ZIP" -x 'readeck/data/*' 'readeck/config.ini' || { rm -rf "$S"; exit 2; }
N="$S/readeck"
[ -s "$N/bin/readeck" ] && [ -s "$N/bin/readeck.sh" ] || { rm -rf "$S"; exit 2; }

# 1. keep the current version
rm -rf "$PREV" && mkdir -p "$PREV" || exit 3
(cd "$BASE" && find . -type f) | while read -r f; do
	keep "$f" && continue
	mkdir -p "$PREV/$(dirname "$f")" && cp -p "$BASE/$f" "$PREV/$f" || exit 1
done || { rm -rf "$PREV" "$S"; exit 3; } # half a copy is no use: "Undo last update" would restore from it

# 2. drop what the new version doesn't ship
(cd "$BASE" && find . -type f) | while read -r f; do
	keep "$f" && continue
	[ -e "$N/$f" ] || rm -f "$BASE/$f"
done

# 3. copy it in, with the running binary and launcher staged
mv "$N/bin/readeck" "$N/bin/readeck.new" && mv "$N/bin/readeck.sh" "$N/bin/readeck.sh.new" || exit 3
if ! cp -r "$N/." "$BASE/"; then
	cp -r "$PREV/." "$BASE/"
	rm -f "$BASE/bin/readeck.new" "$BASE/bin/readeck.sh.new"
	cd / && rm -rf "$S"
	exit 3
fi
chmod +x "$BASE/bin/"*.sh "$BASE/bin/readeck.new" "$BASE/bin/rk-cli" 2>/dev/null
cd / && rm -rf "$S"
exit 0
