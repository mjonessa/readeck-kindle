#!/bin/sh
# Add (or with "remove", take away) the Readeck shortcut in the Kindle library.
# Needs the jailbreak hotfix's scriptlet support (sh_integration), which lists .sh files in documents/.
BASE="$(cd "$(dirname "$0")/.." && pwd)"
DST=/mnt/us/documents/Readeck.sh
say() { eips 0 2 "$(printf '%-40s' "$1")" >/dev/null 2>&1; } # padded: wipes a longer earlier message

if [ "$1" = remove ]; then
	if [ -f "$DST" ]; then rm -f "$DST" && say "Readeck removed from the library"
	else say "Readeck isn't in the library"; fi
	exit 0
fi
if cp -f "$BASE/Readeck.sh" "$DST" && chmod 755 "$DST"; then
	say "Readeck added to the library"
else
	say "Couldn't add Readeck to the library"
fi
