#!/bin/sh
# End-to-end sync tests against tools/mock_readeck.py
set -eu
CLI="$1"
PORT=${PORT:-8765}
T="$(mktemp -d)"
unset HTTPS_PROXY HTTP_PROXY https_proxy http_proxy || true
export RK_QUIET=1
python3 "$(dirname "$0")/mock_readeck.py" $PORT 120 &
MOCK=$!
trap 'kill $MOCK 2>/dev/null; rm -rf "$T"' EXIT
sleep 1

fail() { echo "FAIL: $*"; exit 1; }
srv() { curl -s "localhost:$PORT/_state" | ID="$1" EXPR="$2" python3 -c "import json,sys,os;d=json.load(sys.stdin)['bookmarks'];b=d.get(os.environ['ID']);print('gone' if b is None else eval(os.environ['EXPR']))"; }
cfg() { printf 'server = http://127.0.0.1:%s/api/\ntoken = testtoken\n%s\n' $PORT "$1" >"$T/config.ini"; }
run() { "$CLI" "$T" sync 2>/dev/null; }
kept() { "$CLI" "$T" list | wc -l | tr -d ' '; }
# portable in-place edit (GNU and BSD sed disagree on -i)
subst() { sed "$1" "$2" >"$2.tmp" && mv "$2.tmp" "$2"; }

echo "1. newest 50 unread"
cfg "rule = newest
rule_count = 50"
run | grep -q "rc=0 pushed=0 added=120 removed=0 downloaded=50" || fail "initial: $(run)"
[ "$(kept)" = 50 ] || fail "kept $(kept)"
"$CLI" "$T" list | head -1 | grep -q "^bm119" || fail "newest first"
"$CLI" "$T" list | grep -q "^bm069" && fail "bm069 is outside newest 50"
ls "$T"/data/img/bm119/*.png >/dev/null 2>&1 || fail "image not downloaded"

echo "2. progress, archive, favourite, labels go up"
"$CLI" "$T" progress bm119 42
"$CLI" "$T" archive bm118
"$CLI" "$T" fav bm117 1
"$CLI" "$T" label bm116 +kindle
"$CLI" "$T" label bm116 -energy
run | grep -q "rc=0 pushed=4" || fail "push"
[ "$(srv bm119 "b['read_progress']")" = 42 ] || fail "progress"
[ "$(srv bm118 "b['is_archived'], b['read_progress']")" = "(True, 0)" ] || fail "archive must not reset progress"
[ "$(srv bm117 "b['is_marked']")" = True ] || fail "favourite"
[ "$(srv bm116 "b['labels']")" = "['kindle']" ] || fail "labels: $(srv bm116 "b['labels']")"
"$CLI" "$T" list all | grep -q "^bm118" && fail "archived item still local"

echo "3. read elsewhere comes down; in-progress stays even outside the rule"
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm050":{"read_progress":30},"bm115":{"read_progress":70}}' >/dev/null
run >/dev/null
"$CLI" "$T" list | grep -q "^bm115	 70%" || fail "remote progress"
"$CLI" "$T" list | grep -q "^bm050	 30%" || fail "in-progress article outside rule not kept"

echo "4. offline: changes queue, then flush"
"$CLI" "$T" progress bm119 55
subst "s/$PORT/8799/" "$T/config.ini"
run | grep -q "rc=-1.*pending=1 Couldn't reach" || fail "offline: $(run)"
"$CLI" "$T" list | grep -q "^bm119	 55% dirty" || fail "change lost offline"
subst "s/8799/$PORT/" "$T/config.ini"
run | grep -q "rc=0 pushed=1" || fail "flush"
[ "$(srv bm119 "b['read_progress']")" = 55 ] || fail "flushed value"

echo "5. local change wins over stale remote"
"$CLI" "$T" progress bm114 30
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm114":{"read_progress":10}}' >/dev/null
run >/dev/null
[ "$(srv bm114 "b['read_progress']")" = 30 ] || fail "local should win"

echo "6. oldest 10: rule swap drops the rest, keeps pinned + in progress"
"$CLI" "$T" pin bm113
cfg "rule = oldest
rule_count = 10"
run >/dev/null
"$CLI" "$T" list | grep -q "^bm000" || fail "oldest missing"
"$CLI" "$T" list | grep -q "^bm113.*pinned" || fail "pinned dropped"
"$CLI" "$T" list | grep -q "^bm112" && fail "unpinned newest kept"
"$CLI" "$T" list | grep -q "^bm119" || fail "in-progress dropped"
ls "$T/data/articles/bm112.html" 2>/dev/null && fail "files of dropped article kept"

echo "7. exclude: removed by hand stays away"
"$CLI" "$T" exclude bm000
run >/dev/null
"$CLI" "$T" list | grep -q "^bm000" && fail "excluded came back"
"$CLI" "$T" list | grep -q "^bm010" || fail "next oldest should fill in"

echo "8. favourites only, label filter"
cfg "rule = all
rule_favs = true"
run >/dev/null
"$CLI" "$T" list | grep -v "pinned\|%  *dirty" | awk '{print $1}' | grep -q "bm020" || fail "fav bm020 missing"
"$CLI" "$T" list | grep -q "^bm021" && fail "non-favourite kept"
cfg "rule = all
rule_label = energy"
run >/dev/null
"$CLI" "$T" list | grep -q "^bm006" || fail "label energy (bm006) missing"
"$CLI" "$T" list | grep -q "^bm004" && fail "label linux kept"

echo "9. random 5: reshuffle never keeps the same pick"
cfg "rule = random
rule_count = 5
shuffle = never"
run >/dev/null
A=$("$CLI" "$T" list | grep " rule" | awk '{print $1}' | sort | tr '\n' ' ')
run >/dev/null
B=$("$CLI" "$T" list | grep " rule" | awk '{print $1}' | sort | tr '\n' ' ')
[ "$A" = "$B" ] || fail "never-reshuffle changed: $A / $B"
[ "$(echo $A | wc -w | tr -d " ")" = 5 ] || fail "random count: $A"

echo "10. highlights: push, pull, delete"
cfg "rule = newest
rule_count = 50"
run >/dev/null
"$CLI" "$T" hl bm110 "section/p[2]" 0 20 red
run | grep -q "highlights=1" || fail "highlight push"
curl -s "localhost:$PORT/_state" | grep -q '"start_selector": "section/p\[2\]"' || fail "server has highlight"
curl -s -XPOST "localhost:$PORT/_annotate" -d '{"bm109":{"id":"web1","start_selector":"section/p","start_offset":0,"end_selector":"section/p","end_offset":5,"color":"blue","text":"From web"}}' >/dev/null
# timestamps below are far in the future on purpose: they must stay newer than the last sync, whatever today is
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm109":{"updated":"2099-01-01T00:00:00Z"}}' >/dev/null
run >/dev/null
"$CLI" "$T" hls bm109 | grep -q "web1 section/p 0-5 blue" || fail "highlight pull: $("$CLI" "$T" hls bm109)"
"$CLI" "$T" hldel bm110 an1
run >/dev/null
curl -s "localhost:$PORT/_state" | grep -q '"an1"' && fail "highlight delete"

echo "11. Browse 'Get': archived article fetched and pinned"
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm001":{"is_archived":true}}' >/dev/null
"$CLI" "$T" fetch bm001 | grep -q "rc=0" || fail "fetch one"
run >/dev/null
"$CLI" "$T" list | grep -q "^bm001.*pinned" || fail "pinned archived article dropped"

echo "12a. incremental sync: only changes come down"
cfg "rule = newest
rule_count = 50"
run >/dev/null                       # full pull (rule changed)
L0=$(curl -s "localhost:$PORT/_stats" | python3 -c "import json,sys;print(json.load(sys.stdin)['list_calls'])")
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm100":{"read_progress":60},"bm099":null,"bm098":{"is_archived":true}}' >/dev/null
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm300":{"id":"bm300","title":"Brand new","site_name":"x","url":"u","created":"2099-01-01T00:00:00Z","read_progress":0,"is_archived":false,"is_marked":false,"labels":[],"has_article":true,"state":0,"word_count":900}}' >/dev/null
run | grep -q "rc=0" || fail "incremental run"
L1=$(curl -s "localhost:$PORT/_stats" | python3 -c "import json,sys;print(json.load(sys.stdin)['list_calls'])")
[ "$L0" = "$L1" ] || fail "incremental sync still listed everything ($L0 -> $L1)"
"$CLI" "$T" list | grep -q "^bm100	 60%" || fail "incremental update not applied"
"$CLI" "$T" list all | grep -q "^bm099" && fail "remote delete not applied"
"$CLI" "$T" list all | grep -q "^bm098" && fail "remote archive not applied"
"$CLI" "$T" list | grep -q "^bm300" || fail "new bookmark not picked up incrementally"

echo "12b. servers without /api/bookmarks/sync fall back to a full pull"
PORT2=8766
MOCK_NO_SYNC=1 python3 "$(dirname "$0")/mock_readeck.py" $PORT2 40 &
MOCK2=$!
sleep 1
T2="$(mktemp -d)"
printf 'server = http://127.0.0.1:%s\ntoken = testtoken\n' $PORT2 >"$T2/config.ini"
"$CLI" "$T2" sync 2>/dev/null | grep -q "rc=0" || fail "first sync on old server"
"$CLI" "$T2" sync 2>/dev/null | grep -q "rc=0" || fail "fallback sync on old server"
grep -q '"incremental":-1' "$T2/data/library.json" || fail "unsupported route not remembered"
kill $MOCK2; rm -rf "$T2"

echo "12c. a Readeck collection as the sync source"
cfg "rule = all
rule_collection = col1
rule_collection_name = Energy favourites"
run | grep -q "rc=0" || fail "collection sync"
"$CLI" "$T" list | grep " rule" | awk '{print $1}' >"$T/kept"
[ -s "$T/kept" ] || fail "collection kept nothing"
for id in $(cat "$T/kept"); do
	[ "$(srv $id "'energy' in b['labels']")" = True ] || fail "$id isn't in the collection"
done
"$CLI" "$T" list | grep -q "^bm006" || fail "collection member bm006 missing"
cfg "rule = newest
rule_count = 3
rule_collection = col2
rule_collection_name = Starred"
run >/dev/null
[ "$("$CLI" "$T" list | grep -c " rule")" = 3 ] || fail "newest 3 of a collection"
cfg "rule_collection = gone
rule_collection_name = Old one"
run | grep -q "no longer exists" || fail "missing collection message"

echo "12d. an article the server won't send (proxy 502) doesn't fail the sync, and is retried"
cfg "rule = newest
rule_count = 50"
run >/dev/null
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm302":{"id":"bm302","title":"Too big for the proxy","site_name":"x","url":"u","created":"2099-02-01T00:00:00Z","read_progress":0,"is_archived":false,"is_marked":false,"labels":[],"has_article":true,"state":0,"word_count":900,"_article_status":502}}' >/dev/null
OUT=$(run)
echo "$OUT" | grep -q "rc=0 " || fail "a 502 article failed the whole sync: $OUT"
echo "$OUT" | grep -q "not_downloaded=1" || fail "502 article not counted: $OUT"
[ -f "$T/data/articles/bm302.html" ] && fail "502 article saved anyway"
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm302":{"_article_status":0}}' >/dev/null
OUT=$(run)
echo "$OUT" | grep -q "not_downloaded=0" || fail "502 article retry: $OUT"
[ -s "$T/data/articles/bm302.html" ] || fail "502 article not downloaded on retry"

echo "12e. a library.json cut short by a hard restart: kept aside, backup loaded"
N0=$("$CLI" "$T" list | wc -l | tr -d ' ')
printf '{"version":2,"items":[{"id":"bm1' >"$T/data/library.json"
N1=$("$CLI" "$T" list | wc -l | tr -d ' ')
[ "$N1" = "$N0" ] || fail "backup not loaded ($N0 -> $N1)"
[ -f "$T/data/library.json.bad" ] || fail "broken library not kept aside"
run | grep -q "rc=0" || fail "sync after recovery"

echo "12. OAuth device flow"
cfg ""
( sleep 2; curl -s -XPOST "localhost:$PORT/_approve" >/dev/null ) &
"$CLI" "$T" oauth | grep -q "token saved" || fail "oauth"
grep -q "oauth-token-1" "$T/data/token" || fail "token file"
[ "$(ls -l "$T/data/token" | cut -c1-10)" = "-rw-------" ] || fail "token permissions"
run | grep -q "rc=0" || fail "sync with oauth token"

echo "13. bad token"
rm -f "$T/data/token"
cfg "" ; subst 's/testtoken/nope/' "$T/config.ini"
run | grep -q "rejected this Kindle's sign-in" || fail "auth error"

# fresh library for the rest
T2="$T/second"
mkdir -p "$T2"
cfg2() { printf 'server = http://127.0.0.1:%s/api/\ntoken = testtoken\n%s\n' $PORT "$1" >"$T2/config.ini"; }
run2() { "$CLI" "$T2" sync 2>/dev/null; }
valid_json() { python3 -c 'import json,sys; json.load(open(sys.argv[1]))' "$1" 2>/dev/null; }

echo "14. one writer at a time: a sync skips while the library is locked (the app is open)"
cfg2 "rule = newest
rule_count = 20"
python3 -c 'import fcntl,sys,time,os; os.makedirs(sys.argv[1],exist_ok=True); f=open(sys.argv[1]+"/.lock","a"); fcntl.flock(f,fcntl.LOCK_EX); time.sleep(3)' "$T2/data" &
HOLD=$!
sleep 1
OUT=$(run2 || true)
echo "$OUT" | grep -q "rc=-3 busy" || fail "sync ran while the library was locked: $OUT"
[ -f "$T2/data/library.json" ] && fail "locked sync wrote the library"
wait $HOLD
run2 | grep -q "rc=0 " || fail "sync after the lock was released"

echo "15. a sync killed halfway leaves a readable library, and the next one finishes the job"
rm -rf "$T2/data"
cfg2 "rule = newest
rule_count = 40"
curl -s -XPOST "localhost:$PORT/_delay" -d '{"article": 0.15}' >/dev/null
"$CLI" "$T2" sync >/dev/null 2>&1 &
SYNC=$!
sleep 3
kill -9 $SYNC 2>/dev/null || fail "sync finished before it could be interrupted"
wait $SYNC 2>/dev/null || true
curl -s -XPOST "localhost:$PORT/_delay" -d '{"article": 0}' >/dev/null
for f in library.json library.json.bak; do
	[ -f "$T2/data/$f" ] && { valid_json "$T2/data/$f" || fail "$f unreadable after a kill"; }
done
OUT=$(run2 || true)
echo "$OUT" | grep -q "rc=0 " || fail "sync after the kill: $OUT"
# same result as a sync that was never interrupted
T3="$T/third"; mkdir -p "$T3"; cp "$T2/config.ini" "$T3/"
"$CLI" "$T3" sync >/dev/null 2>&1
[ "$("$CLI" "$T2" list | cut -f1 | sort)" = "$("$CLI" "$T3" list | cut -f1 | sort)" ] || fail "after the kill: different articles than a clean sync"
for f in "$T2"/data/articles/*.html; do [ -s "$f" ] || fail "empty article after the kill: $f"; done
ls "$T2"/data/articles/*.part >/dev/null 2>&1 && { ls -la "$T2"/data/articles/ | grep part; fail "half-downloaded files left behind"; }
valid_json "$T2/data/library.json" || fail "library.json after recovery"

echo "16. save a link, search the server"
OUT=$("$CLI" "$T2" save "https://example.org/a-new-link")
echo "$OUT" | grep -q "save status=202 id=saved" || fail "save link: $OUT"
"$CLI" "$T2" search "a-new-link" | grep -q "^saved" || fail "search didn't find the saved link"
"$CLI" "$T2" save "not a url" | grep -q "status=422" || fail "a bad link was accepted"

echo "17. background sync at boot: the job follows the setting"
BJ="$T/readeck-sync.conf"
BOOT="$(dirname "$0")/../kual/readeck/bin/bootjob.sh"
RK_BOOTJOB="$BJ" sh "$BOOT" install || fail "bootjob install"
grep -q "scheduler.sh" "$BJ" || fail "boot job doesn't start the helper"
RK_BOOTJOB="$BJ" sh "$BOOT" install || fail "bootjob reinstall"
[ "$(RK_BOOTJOB="$BJ" sh "$BOOT" status)" = installed ] || fail "bootjob status"
RK_BOOTJOB="$BJ" sh "$BOOT" remove || fail "bootjob remove"
[ -f "$BJ" ] && fail "boot job not removed"

echo "18. in-app update: keeps data, config and own fonts, removes stale files, can be undone"
KB="$T/ext/readeck"
BIN="$(dirname "$0")/../kual/readeck/bin"
mkdir -p "$KB/bin" "$KB/data" "$KB/fonts/own" "$T/upd-src/readeck/bin" "$T/upd-src/readeck/fonts" "$T/upd-tmp"
cp "$BIN/apply-update.sh" "$BIN/rollback.sh" "$KB/bin/"
echo old >"$KB/bin/readeck"; echo old >"$KB/bin/readeck.sh"; echo old >"$KB/stale.txt"; echo old >"$KB/menu.json"
echo mine >"$KB/data/library.json"; echo mine >"$KB/config.ini"; echo mine >"$KB/fonts/own/My.ttf"
echo new >"$T/upd-src/readeck/bin/readeck"; echo new >"$T/upd-src/readeck/bin/readeck.sh"; echo new >"$T/upd-src/readeck/menu.json"
cp "$BIN/apply-update.sh" "$BIN/rollback.sh" "$T/upd-src/readeck/bin/"
mkdir -p "$T/upd-src/readeck/data" && echo theirs >"$T/upd-src/readeck/data/library.json" && echo theirs >"$T/upd-src/readeck/config.ini"
(cd "$T/upd-src" && zip -qr "$T/update.zip" readeck)
sh "$KB/bin/apply-update.sh" "$T/update.zip" "$KB" "$T/upd-tmp" || fail "apply-update exit $?"
[ "$(cat "$KB/bin/readeck.new")" = new ] && [ "$(cat "$KB/bin/readeck")" = old ] || fail "binary not staged as readeck.new"
[ "$(cat "$KB/bin/readeck.sh.new")" = new ] || fail "launcher not staged"
[ "$(cat "$KB/menu.json")" = new ] || fail "menu.json not updated"
[ -f "$KB/stale.txt" ] && fail "stale file left behind"
[ "$(cat "$KB/data/library.json")" = mine ] && [ "$(cat "$KB/config.ini")" = mine ] && [ "$(cat "$KB/fonts/own/My.ttf")" = mine ] || fail "user files touched"
[ "$(cat "$KB/.previous/bin/readeck")" = old ] && [ -f "$KB/.previous/stale.txt" ] || fail "previous version not kept"
printf 'not a zip' >"$T/bad.zip"
sh "$KB/bin/apply-update.sh" "$T/bad.zip" "$KB" "$T/upd-tmp" 2>/dev/null && fail "a broken zip installed"
mv "$KB/bin/readeck.new" "$KB/bin/readeck"; mv "$KB/bin/readeck.sh.new" "$KB/bin/readeck.sh" # what the launcher does on exit
sh "$KB/bin/rollback.sh" >/dev/null || fail "rollback"
[ "$(cat "$KB/bin/readeck")" = old ] && [ "$(cat "$KB/menu.json")" = old ] && [ -f "$KB/stale.txt" ] || fail "rollback didn't restore"
[ "$(cat "$KB/data/library.json")" = mine ] || fail "rollback touched the library"
[ -d "$KB/.previous" ] && fail ".previous kept after rollback"

echo "all sync tests passed"
