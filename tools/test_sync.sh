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

# ---- a Readeck with untouched bookmarks for the rest, and somebody else's, with other ids
PORT3=${PORT3:-8767}
PORT4=${PORT4:-8768}
MOCK_IDS=other MOCK_USER=someone python3 "$(dirname "$0")/mock_readeck.py" $PORT3 8 &
MOCK3=$!
python3 "$(dirname "$0")/mock_readeck.py" $PORT4 120 &
MOCK4=$!
trap 'kill $MOCK $MOCK3 $MOCK4 2>/dev/null; rm -rf "$T"' EXIT
sleep 1
PORT=$PORT4
N="$T/new"
fresh() { rm -rf "$N"; mkdir -p "$N"; cfgn $PORT "$1"; }
cfgn() { printf 'server = http://127.0.0.1:%s\ntoken = testtoken\n%s\n' "$1" "$2" >"$N/config.ini"; }
runn() { "$CLI" "$N" sync 2>/dev/null || true; }
post() { curl -s -XPOST "localhost:$PORT/$1" -d "$2" >/dev/null; }
images() { curl -s "localhost:$1/_images"; }
anns() { curl -s "localhost:$PORT/_state" | ID="$1" python3 -c 'import json,os,sys; print(" ".join(sorted("%s-%s:%s" % (a["start_offset"], a["end_offset"], a["color"]) for a in json.load(sys.stdin)["annotations"].get(os.environ["ID"], {}).values())))'; }
nimg() { ls "$N/data/img/$1" 2>/dev/null | wc -l | tr -d ' '; }
bm() { printf '{"%s":{"id":"%s","title":"%s","site_name":"x","url":"u","created":"%s","read_progress":0,"is_archived":false,"is_marked":false,"labels":[],"has_article":true,"state":0,"word_count":900,%s}}' "$1" "$1" "$1" "$2" "$3"; }

echo "19. the API token goes to the Readeck server only, not to other sites with images"
post _set "$(bm tok1 2099-03-01T00:00:00Z "\"_html\":\"<p>x</p><img src='http://127.0.0.1:$PORT3/img/elsewhere.png'><img src='http://127.0.0.1:$PORT/img/ours.png'><img src='/img/redirect/http://127.0.0.1:$PORT3/img/redirected.png'><img src='http://127.0.0.1:$PORT@localhost:$PORT3/img/trick.png'>\"")"
fresh "rule = newest
rule_count = 1"
runn | grep -q "rc=0 .*downloaded=1" || fail "sync with images elsewhere"
[ "$(nimg tok1)" = 4 ] || fail "images not all downloaded: $(ls "$N/data/img/tok1")"
images $PORT3 | grep -q elsewhere || fail "the other site wasn't asked for its image"
images $PORT3 | grep -q redirected || fail "the redirect wasn't followed"
images $PORT3 | grep -q trick || fail "the user@host image wasn't asked for"
images $PORT3 | grep -q Bearer && fail "the token went to another site: $(images $PORT3)"
images $PORT | grep -q 'ours.png", "Bearer testtoken"' || fail "our own server no longer gets the token"
post _set '{"tok1":null}'

echo "20. an article whose connection drops doesn't stop the others"
post _set '{"bm119":{"_article_drop":true}}'
fresh "rule = newest
rule_count = 20"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=19 .*not_downloaded=1" || fail "a dropped article: $OUT"
post _set '{"bm119":{"_article_drop":false}}'
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=1 .*not_downloaded=0" || fail "dropped article retry: $OUT"
# several in a row are still just bad articles while the server answers
post _set '{"bm118":{"_article_drop":true},"bm117":{"_article_drop":true},"bm116":{"_article_drop":true},"bm115":{"_article_drop":true}}'
fresh "rule = newest
rule_count = 20"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=16 .*not_downloaded=4" || fail "four dropped articles: $OUT"
post _set '{"bm118":{"_article_drop":false},"bm117":{"_article_drop":false},"bm116":{"_article_drop":false},"bm115":{"_article_drop":false}}'

echo "21. highlights made and changed while a sync is sending others: each goes up once, none is lost"
fresh "rule = newest
rule_count = 10"
runn >/dev/null
hl() { RK_AS_READER=1 "$CLI" "$N" "$@"; }
hl hl bm112 "section/p[2]" 0 5 red
hl hl bm112 "section/p[2]" 10 15 blue
KEY=$(hl hls bm112 | awk '/ 0-5 /{print $1}')
post _delay '{"annotation":1}'
runn >"$T/out" &
SYNC=$!
sleep 0.6
hl hl bm112 "section/p[2]" 20 25 green      # new, while the first is on its way
hl hledit bm112 "$KEY" yellow                # and that one changed
wait $SYNC
post _delay '{"annotation":0}'
grep -q "rc=0 " "$T/out" || fail "sync while highlighting: $(cat "$T/out")"
runn >/dev/null
runn >/dev/null
[ "$(anns bm112)" = "0-5:yellow 10-15:blue 20-25:green" ] || fail "highlights on the server: $(anns bm112)"
[ "$(hl hls bm112 | grep -c .)" = 3 ] || fail "highlights on the Kindle: $(hl hls bm112)"
hl hls bm112 | grep -q dirty && fail "a sent highlight still counts as unsent"
# files from before highlights had keys
printf '[{"id":"","start_selector":"section/p[3]","start_offset":1,"end_selector":"section/p[3]","end_offset":4,"color":"red","text":"old","note":"","dirty":true,"deleted":false,"created":5}]' >"$N/data/hl/bm111.json"
runn | grep -q "highlights=1" || fail "a highlight from an older version wasn't sent"
runn >/dev/null
[ "$(anns bm111)" = "1-4:red" ] || fail "old highlight file: $(anns bm111)"

echo "22. a highlight Readeck won't take survives archiving, here or in Readeck"
post _fail '{"annotation":500}'
"$CLI" "$N" hl bm113 "section/p[2]" 0 5 red
"$CLI" "$N" hl bm114 "section/p[2]" 0 5 red
"$CLI" "$N" archive bm113
post _set '{"bm114":{"is_archived":true}}'
OUT=$(runn)
echo "$OUT" | grep -q "didn't accept a highlight" || fail "refused highlight not reported: $OUT"
[ "$(srv bm113 "b['is_archived']")" = True ] || fail "the archiving itself didn't go up"
for id in bm113 bm114; do
	"$CLI" "$N" hls $id | grep -q "0-5 red dirty" || fail "highlight on $id lost"
	[ -s "$N/data/articles/$id.html" ] || fail "article $id dropped with an unsent highlight"
done
cfgn $PORT "rule = newest
rule_count = 11" # a changed rule: full pull
runn >/dev/null
"$CLI" "$N" hls bm113 | grep -q dirty && "$CLI" "$N" hls bm114 | grep -q dirty || fail "highlight lost in a full pull"
post _fail '{"annotation":0}'
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*highlights=2" || fail "highlights not sent once Readeck takes them: $OUT"
[ "$(anns bm113) $(anns bm114)" = "0-5:red 0-5:red" ] || fail "highlights on the server"
"$CLI" "$N" list all | grep -q "^bm11[34]" && fail "archived articles kept after their highlights were sent"

echo "23. missing images come at the next sync"
post _fail '{"image":503}'
fresh "rule = newest
rule_count = 3"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=3 .*images_missing=3" || fail "missing images not reported: $OUT"
post _fail '{"image":0}'
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=0 .*images_missing=0" || fail "missing images retry: $OUT"
[ "$(nimg bm119)" = 1 ] || fail "missing image not fetched"
# switched off and on again
fresh "rule = newest
rule_count = 3
download_images = false"
runn >/dev/null
[ "$(nimg bm119)" = 0 ] || fail "images downloaded though switched off"
cfgn $PORT "rule = newest
rule_count = 3"
runn >/dev/null
[ "$(nimg bm119)" = 1 ] || fail "no images after switching them back on"
# one that doesn't exist is given up on
post _fail '{"image":404}'
fresh "rule = newest
rule_count = 1"
for i in 1 2 3; do runn >/dev/null; done
I0=$(images $PORT | grep -o pic1 | wc -l)
runn | grep -q "images_missing=0" || fail "a missing image is reported for ever"
[ "$I0" = "$(images $PORT | grep -o pic1 | wc -l)" ] || fail "a 404 image is asked for at every sync"
post _fail '{"image":0}'

echo "24. another server: its articles replace the old ones; unsent changes are never dropped unasked"
fresh "rule = newest
rule_count = 20"
runn >/dev/null
cfgn $PORT3 "rule = newest
rule_count = 20"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=8" || fail "switching server: $OUT"
"$CLI" "$N" list all | grep -v "^other" | grep -q . && fail "articles from the old server are still there"
ls "$N/data/articles" | grep -q "^bm" && fail "files from the old server are still there"
"$CLI" "$N" progress other003 40
"$CLI" "$N" hl other004 "section/p[2]" 0 5 red
cfgn $PORT "rule = newest
rule_count = 20"
OUT=$(runn)
echo "$OUT" | grep -q "rc=-2 .*unsent changes in 2 articles for http://127.0.0.1:$PORT3" || fail "unsent changes for the old server: $OUT"
"$CLI" "$N" list | grep -q "^other003	 40% dirty" && "$CLI" "$N" hls other004 | grep -q dirty || fail "unsent change dropped without asking"
curl -s "localhost:$PORT/_log" | grep -q "PATCH[^,]*other\|POST[^,]*other" && fail "a change for the old server went to the new one"
cfgn $PORT3 "rule = newest
rule_count = 20"
runn | grep -q "rc=0 pushed=1 .*highlights=1" || fail "going back to the old server doesn't send the changes"
"$CLI" "$N" progress other003 50
cfgn $PORT "rule = newest
rule_count = 20"
"$CLI" "$N" forget
runn | grep -q "rc=0 .*downloaded=20" || fail "switching after letting the changes go"

echo "25. the same account again, or the same Readeck at a new address, keeps everything"
"$CLI" "$N" pin bm117
"$CLI" "$N" fav bm116 1
printf 'server = http://localhost:%s\ntoken = testtoken\nrule = newest\nrule_count = 20\n' $PORT >"$N/config.ini"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 pushed=1 added=0 removed=0 downloaded=0" || fail "new address: $OUT"
"$CLI" "$N" list | grep -q "^bm117.*pinned" || fail "pin lost with a new address"
# a library from before this was recorded
python3 -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d.pop("owner_server"); d.pop("owner_account"); json.dump(d,open(p,"w"))' "$N/data/library.json"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 pushed=0 added=0 removed=0 downloaded=0" || fail "library from an older version: $OUT"
grep -q '"owner_account":"jonesy"' "$N/data/library.json" || fail "owner not recorded"

echo "26. re-download: a failure keeps the old copy; it works on images too"
A="$N/data/articles/bm115.html"; IMG="$N/data/img/bm115/$(ls "$N/data/img/bm115")"
printf old >"$IMG"; echo old >"$A"; echo x >"$N/data/img/bm115/unused.png"
post _set '{"bm115":{"_article_status":502}}'
"$CLI" "$N" refetch bm115 2>/dev/null | grep -q "rc=-1 .*HTTP 502" || fail "failed re-download not reported"
[ "$(cat "$A")" = old ] && [ "$(cat "$IMG")" = old ] || fail "failed re-download lost the copy"
post _set '{"bm115":{"_article_status":0}}'
cp "$N/config.ini" "$T/config.keep"
cfgn 8799 ""
"$CLI" "$N" refetch bm115 >/dev/null 2>&1 && fail "offline re-download worked?"
[ "$(cat "$A")" = old ] || fail "offline re-download lost the copy"
cp "$T/config.keep" "$N/config.ini"
"$CLI" "$N" refetch bm115 2>/dev/null | grep -q "rc=0" || fail "re-download"
grep -q "Filler paragraph" "$A" || fail "article not refreshed"
[ "$(head -c 4 "$IMG" | tail -c 3)" = PNG ] || fail "image not refreshed"
[ -f "$N/data/img/bm115/unused.png" ] && fail "image the article no longer uses left behind"

echo "27. a passing server error doesn't switch incremental sync off, and a failed list says why"
fresh "rule = newest
rule_count = 5"
runn >/dev/null
stat() { curl -s "localhost:$PORT/_stats" | python3 -c "import json,sys; print(json.load(sys.stdin)['$1'])"; }
post _fail '{"sync":502}'
runn | grep -q "rc=0 " || fail "no full pull when the incremental one fails"
post _fail '{"sync":0}'
L0=$(stat list_calls); S0=$(stat sync_calls)
runn | grep -q "rc=0 " || fail "sync after a passing error"
[ "$(stat sync_calls)" -gt "$S0" ] && [ "$(stat list_calls)" = "$L0" ] || fail "incremental sync stayed off after one error"
post _fail '{"sync":502,"list":503}'
OUT=$(runn)
echo "$OUT" | grep -q "rc=-2 .*HTTP 503" || fail "a failed list isn't explained: $OUT"
post _fail '{"sync":0,"list":0}'

echo "28. highlights that couldn't be fetched come at the next sync"
post _annotate '{"bm119":{"id":"late1","start_selector":"section/p[2]","start_offset":0,"end_selector":"section/p[2]","end_offset":9,"color":"blue"}}'
post _set '{"bm119":{"title":"Changed"}}'
post _fail '{"annotations":503}'
runn | grep -q "rc=0 " || fail "sync without highlights"
"$CLI" "$N" hls bm119 | grep -q blue && fail "the mock didn't fail"
post _fail '{"annotations":0}'
runn | grep -q "rc=0 " || fail "sync after failed highlights"
"$CLI" "$N" hls bm119 | grep -q blue || fail "highlights missed once never came"

echo "29. from an empty library to another server: everything there comes, old articles too"
PORT5=${PORT5:-8769}
PORT6=${PORT6:-8770}
MOCK_USER=nobody python3 "$(dirname "$0")/mock_readeck.py" $PORT5 0 &
MOCK5=$!
MOCK_CLOCK=-7200 MOCK_IDS="a-server-with-very-long-bookmark-ids-0123456789-" python3 "$(dirname "$0")/mock_readeck.py" $PORT6 60 &
MOCK6=$!
trap 'kill $MOCK $MOCK3 $MOCK4 $MOCK5 $MOCK6 2>/dev/null; rm -rf "$T"' EXIT
sleep 1
rm -rf "$N"; mkdir -p "$N"; cfgn $PORT5 "rule_count = 20"
runn | grep -q "rc=0 .*downloaded=0" || fail "sync with an empty server"
cfgn $PORT3 "rule_count = 20"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*downloaded=8" || fail "from an empty library to another server: $OUT"

echo "30. long ids, and a server whose clock is two hours behind ours"
PORT=$PORT6
fresh "rule = newest
rule_count = 5"
OUT=$(runn)
echo "$OUT" | grep -q "rc=0 .*added=60 .*downloaded=5" || fail "long ids: $OUT"
LONG=a-server-with-very-long-bookmark-ids-0123456789-
ALL=$(python3 -c "import json; print(json.dumps({'$LONG%03d' % i: {'title': 'Renamed'} for i in range(60)}))")
post _set "$ALL"
runn | grep -q "rc=0 " || fail "incremental sync with long ids"
[ "$("$CLI" "$N" list all | grep -c Renamed)" = 60 ] || fail "changes missed: long request or clock difference"

echo "31. the article on screen isn't taken away by a sync"
PORT=$PORT4
fresh "rule = newest
rule_count = 5"
runn >/dev/null
printf bm118 >"$N/data/.open"
post _set '{"bm118":{"is_archived":true},"bm117":{"is_archived":true}}'
runn >/dev/null
[ -f "$N/data/articles/bm118.html" ] || fail "the open article was deleted"
[ -f "$N/data/articles/bm117.html" ] && fail "an archived article was kept"
rm "$N/data/.open"
runn >/dev/null
[ -f "$N/data/articles/bm118.html" ] && fail "still there after it was closed"
post _set '{"bm118":{"is_archived":false},"bm117":{"is_archived":false}}'

echo "32. a library that can't be written leaves the last one in place"
"$CLI" "$N" list >"$T/before"
mkdir "$N/data/library.json.tmp"
"$CLI" "$N" progress bm116 77 2>/dev/null || true
rmdir "$N/data/library.json.tmp"
[ -f "$N/data/library.json" ] || fail "no library after a failed save"
"$CLI" "$N" list | cmp -s - "$T/before" || fail "library changed by a failed save"

echo "33. an address typed as Http:// works"
printf 'server = Http://127.0.0.1:%s\ntoken = testtoken\nrule = newest\nrule_count = 5\n' $PORT >"$N/config.ini"
runn | grep -q "rc=0 " || fail "Http:// address"

echo "34. all: keeps up to max_articles, the newest; the limit is for this rule only"
fresh "rule = all
pool = all
max_articles = 7"
runn | grep -q "rc=0 .*downloaded=7" || fail "max_articles"
"$CLI" "$N" list | head -1 | grep -q "^bm119" || fail "the limit doesn't keep the newest"
cfgn $PORT "rule = newest
rule_count = 9
max_articles = 7"
[ "$(runn >/dev/null; "$CLI" "$N" list | wc -l | tr -d ' ')" = 9 ] || fail "the limit for all cut rule_count"

echo "35. background sync while asleep: kept awake, tried again when it fails, Wi-Fi put back"
BG="$T/bg"; FAKE="$BG/fake"; LIPC="$BG/lipc.log"
mkdir -p "$BG/readeck/bin" "$BG/readeck/data" "$FAKE" "$BG/run"
cp "$(dirname "$0")/../kual/readeck/bin/scheduler.sh" "$(dirname "$0")/../kual/readeck/bin/awake.sh" "$BG/readeck/bin/"
echo 6h >"$BG/readeck/data/schedule"
# a Kindle of files: the time is in $BG/now, what's set goes to lipc.log, events come from events.sh
cat >"$FAKE/date" <<EOF
#!/bin/sh
cat "$BG/now"
EOF
cat >"$FAKE/lipc-set-prop" <<EOF
#!/bin/sh
shift; echo "\$2 \$3" >>"$LIPC"
EOF
cat >"$FAKE/lipc-get-prop" <<EOF
#!/bin/sh
case "\$2" in cmState) echo CONNECTED ;; *) echo 0 ;; esac
EOF
cat >"$FAKE/lipc-wait-event" <<EOF
#!/bin/sh
wait_for() { n=0; until [ "\$(grep -c "\$1" "$LIPC")" -ge "\$2" ] || [ \$n -gt 100 ]; do sleep 0.1; n=\$((n + 1)); done; }
echo readyToSuspend; wait_for rtcWakeup 1
echo 21590 >"$BG/now"; echo wakeupFromSuspend; echo readyToSuspend; wait_for rtcWakeup 2 # too early
k=1
for t in 21600 22200 24000; do echo \$t >"$BG/now"; echo wakeupFromSuspend; wait_for "preventScreenSaver 0" \$k; k=\$((k + 1)); done
EOF
cat >"$BG/readeck/bin/rk-cli" <<EOF
#!/bin/sh
echo "SYNC at \$(cat "$BG/now")" >>"$LIPC"; sleep 0.2
[ "\$(cat "$BG/now")" = 24000 ]
EOF
touch "$LIPC"; chmod +x "$FAKE"/* "$BG/readeck/bin/rk-cli"
echo 20000 >"$BG/now"
PATH="$FAKE:$PATH" RK_RUN_DIR="$BG/run" sh "$BG/readeck/bin/scheduler.sh"
[ "$(grep SYNC "$LIPC" | tr '\n' ' ')" = "SYNC at 21600 SYNC at 22200 SYNC at 24000 " ] || fail "background sync times: $(cat "$LIPC")"
[ "$(grep rtcWakeup "$LIPC" | tr '\n' ' ')" = "rtcWakeup 1600 rtcWakeup 60 rtcWakeup 600 rtcWakeup 1800 rtcWakeup 19200 " ] || fail "wake-ups asked for: $(cat "$LIPC")"
[ "$(grep -c "preventScreenSaver 1" "$LIPC")" = 3 ] && grep -q deferSuspend "$LIPC" || fail "not kept awake: $(cat "$LIPC")"
[ "$(tail -1 "$LIPC")" = "preventScreenSaver 0" ] || fail "left awake: $(tail -3 "$LIPC")"
[ "$(grep -c "wirelessEnable 0" "$LIPC")" = 3 ] || fail "Wi-Fi left on"

echo "36. articles come in batches, with their images; what a batch lacks is asked for by itself"
stat_of() { curl -s "localhost:$PORT/_stats" | python3 -c "import json,sys; print(json.load(sys.stdin)['$1'])"; }
asked() { curl -s "localhost:$PORT/_log" | python3 -c 'import json,sys; l=json.load(sys.stdin)[int(sys.argv[1]):]; print(sum(sys.argv[2] in x for x in l))' "$LOG0" "$1"; }
mark() { LOG0=$(curl -s "localhost:$PORT/_log" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))'); B0=$(stat_of batch_calls); IMG0=$(images $PORT | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))'); }
newimg() { images $PORT | python3 -c 'import json,sys; print(len(json.load(sys.stdin)) - int(sys.argv[1]))' "$IMG0"; }
whole() { for f in "$N"/data/articles/*; do tail -c 10 "$f" | grep -q "</section>" || fail "$1: $f isn't whole"; done; }
R36="rule = newest
rule_count = 25"
curl -s "localhost:$PORT/img/pic1.png" >"$T/pic1.png"
post _annotate '{"bm104":{"id":"r36","start_selector":"section/p[1]","start_offset":0,"end_selector":"section/p[1]","end_offset":5,"color":"yellow","text":"First"}}'
mark; fresh "$R36"
runn | grep -q "rc=0 .*downloaded=25" || fail "batched sync"
[ $(($(stat_of batch_calls) - B0)) = 3 ] || fail "not in 3 batches"
[ "$(asked /article)" = 0 ] || fail "articles asked for one by one too"
[ "$(asked bm104/annotations)" = 1 ] && [ "$(asked bm110/annotations)" = 0 ] || fail "highlights asked for where there are none, or not where there are"
grep -q r36 "$N/data/hl/bm104.json" || fail "the highlight didn't come"
[ "$(newimg)" = 0 ] || fail "images asked for one by one"
cmp "$T/pic1.png" "$N"/data/img/bm110/*.png || fail "the image isn't what the server sent"
[ "$(nimg bm110)" = 1 ] || fail "images the text doesn't show were kept"
whole "batches"
for how in '"cut"' '"short"' 500; do
	post _fail "{\"batch\":$how}"; mark; fresh "$R36"
	runn | grep -q "rc=0 .*downloaded=25" || fail "batch $how: not everything came"
	[ $(($(stat_of batch_calls) - B0)) -le 3 ] || fail "batch $how: kept asking"
	[ "$(asked /article)" -gt 5 ] || fail "batch $how: nothing asked for by itself"
	[ "$(ls "$N/data/articles" | wc -l | tr -d ' ')" = 25 ] || fail "batch $how: files: $(ls "$N/data/articles")"
	whole "batch $how"
done
post _fail '{"batch":0}'; mark; fresh "$R36
download_images = false"
runn | grep -q "rc=0 .*downloaded=25" || fail "batched sync without images"
[ "$(nimg bm110)" = 0 ] || fail "images came though they're off"

echo "37. tables keep their rows and columns, formulas are readable"
python3 - >"$T/art37" <<'EOF'
import json
frac = "<mfrac><mrow><mo>−</mo><mi>b</mi><mo>±</mo><msqrt><mrow><msup><mi>b</mi><mn>2</mn></msup><mo>−</mo><mn>4</mn><mi>a</mi><mi>c</mi></mrow></msqrt></mrow><mrow><mn>2</mn><mi>a</mi></mrow></mfrac>"
print(json.dumps({"bm119": {"_html": "<section>"
    "<table><caption>Cap</caption><tr><th>A</th><th>B</th><th>C</th></tr>"
    "<tr><td rowspan='2'>one</td><td colspan=\"2\">wide</td></tr><tr><td><p>x</p><p>y</p></td><td></td></tr></table>"
    "<table><tr><td>page <table><tr><td>in</td><td>ner</td></tr></table></td></tr></table>"
    f"<math display='block'><semantics><mrow><mi>x</mi><mo>=</mo>{frac}</mrow><annotation>x=\\frac</annotation></semantics></math>"
    "<p>So <math><munderover><mo>∑</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow><mi>N</mi></munderover><msub><mi>w</mi><mi>i</mi></msub></math>, "
    "10<sup>-5</sup> m, H<sub>2</sub>O, the 1<sup>st</sup>.</p><p>last <math><mi>q</mi></p><p>end</p></section>"}}))
EOF
curl -s -XPOST "localhost:$PORT/_set" -d @"$T/art37" >/dev/null
fresh "rule = newest
rule_count = 1"
runn | grep -q "downloaded=1" || fail "article with tables"
"$CLI" "$N" text bm119 >"$T/got37"
cat >"$T/want37" <<'EOF'
caption section/table/caption|Cap
p 1:0,0+1h section/table/tr/th|A
p 1:0,1+1h section/table/tr/th[2]|B
p 1:0,2+1h section/table/tr/th[3]|C
p 1:1,0+1 section/table/tr[2]/td|one
p 1:1,1+2 section/table/tr[2]/td[2]|wide
p 1:2,1+1 section/table/tr[3]/td/p|x
p 1:2,1+1 section/table/tr[3]/td/p[2]|y
p section/table[2]/tr/td|page
p 3:0,0+1 section/table[2]/tr/td/table/tr/td|in
p 3:0,1+1 section/table[2]/tr/td/table/tr/td[2]|ner
math section|x = (−b ± √(b² − 4ac))/(2a)
p section/p|So ∑ᵢ₌₁^N wᵢ, 10⁻⁵ m, H₂O, the 1st.
p section/p[2]|last q
p section/p[3]|end
EOF
diff "$T/want37" "$T/got37" || fail "tables or formulas"

echo "38. search the articles on the Kindle: text, titles, labels and notes, without the server"
curl -s -XPOST "localhost:$PORT/_set" -d '{"bm119":{"_html":"<section><p>The Donau&shy;dampf&shy;schiff stops at a CAFÉ.</p><p>They drink H<sub>2</sub>O there, and nothing else at all happens for the rest of this rather long paragraph.</p></section>","labels":["Größe"]},"bm118":{"title":"Naïve Bayes","_html":"<p>Привет, Мир</p>"}}' >/dev/null
fresh "rule = newest
rule_count = 5"
runn | grep -q "downloaded=5" || fail "articles to search"
"$CLI" "$N" hl bm117 "section/p[1]" 0 5 yellow >/dev/null
finds() { "$CLI" "$N" find "$1" | cut -f1 | sort | tr '\n' ' '; }
[ "$(finds donaudampfschiff)" = "bm119 " ] || fail "a word with soft hyphens"
[ "$(finds 'cafe h2o')" = "bm119 " ] || fail "two words in different paragraphs, folded"
[ "$(finds grosse)" = "bm119 " ] || fail "a label"
[ "$(finds 'naive BAYES')" = "bm118 " ] || fail "a title"
[ "$(finds мир)" = "bm118 " ] || fail "Cyrillic"
[ "$(finds 'cafe bayes')" = "" ] || fail "every word has to be there"
[ "$(finds 'lorem ipsum' | wc -w | tr -d ' ')" = 3 ] || fail "the other three have lorem ipsum: $(finds 'lorem ipsum')"
"$CLI" "$N" find h2o | grep -q "They drink H₂O there" || fail "snippet: $("$CLI" "$N" find h2o)"

echo "39. links in an article: found, queued by a tap, saved to Readeck with the next sync"
post _set '{"bm119":{"_html":"<section><p>See <a href=\"https://a.example/one?x=1&amp;y=2\">the <b>first</b> page</a><a href=\" https://a.example/two \">second</a>, <a href=\"#fn1\">1</a> and <a href=\"mailto:x@a.example\">mail</a>.</p></section>","labels":[]}}'
fresh "rule = newest
rule_count = 3"
runn >/dev/null
want="https://a.example/one?x=1&y=2	the 
https://a.example/one?x=1&y=2	first
https://a.example/one?x=1&y=2	page
https://a.example/two	second"
got=$("$CLI" "$N" links bm119 | sed 's/	 */	/')
[ "$(echo "$got" | tr -d ' ')" = "$(echo "$want" | tr -d ' ')" ] || fail "links: $got"
[ "$("$CLI" "$N" tap-link https://a.example/one)" = 1 ] || fail "a link wasn't queued"
[ "$("$CLI" "$N" tap-link https://a.example/one)" = 0 ] || fail "the same link was queued twice"
"$CLI" "$N" tap-link "https://a.example/two" >/dev/null
"$CLI" "$N" tap-link "ftp://a.example/three" >/dev/null
post _fail '{"save":503}'
out=$(runn) || true
echo "$out" | grep -q "pending=3" || fail "links were lost when Readeck couldn't save them: $out"
[ "$(wc -l <"$N/data/links" | tr -d ' ')" = 3 ] || fail "the queue changed"
post _fail '{"save":0}'
out=$(runn) || true
echo "$out" | grep -q "pushed=2 .*pending=0 .*ftp://a.example/three" || fail "saving links: $out"
[ ! -e "$N/data/links" ] || fail "links still queued"
[ "$("$CLI" "$N" list | grep -c "a.example")" = 2 ] || fail "the saved articles didn't come: $("$CLI" "$N" list)"
runn | grep -q "pushed=0 " || fail "links were sent again"

echo "40. authors and publication dates, also for a library from before they were kept"
fresh "rule = newest
rule_count = 5"
runn >/dev/null
item() { python3 -c "import json,sys; print([tuple(i[k] for k in sys.argv[3:]) for i in json.load(open(sys.argv[1]))['items'] if i['id']==sys.argv[2]][0])" "$N/data/library.json" "$@"; }
[ "$(item bm117 authors published)" = "('Jane Doe, José Núñez', '')" ] || fail "authors: $(item bm117 authors published)"
[ "$(item bm118 authors published)" = "('Jane Doe', '2025-11-07')" ] || fail "published: $(item bm118 authors published)"
[ "$("$CLI" "$N" find nunez | cut -f1)" = "bm117" ] || fail "searching for an author"
python3 - "$N/data/library.json" <<'P'
import json,sys
d=json.load(open(sys.argv[1]))
d["rule_key"]=d["rule_key"].rsplit("|",1)[0]
for i in d["items"]: del i["authors"], i["published"]
json.dump(d,open(sys.argv[1],"w"))
P
runn >/dev/null
[ "$(item bm118 authors published)" = "('Jane Doe', '2025-11-07')" ] || fail "an older library didn't get them"

echo "41. a note on the whole article, also when it was changed in Readeck meanwhile"
fresh "rule = newest
rule_count = 5"
post _set '{"bm118":{"note":"from the web"}}'
runn >/dev/null
note_of() { curl -s "localhost:$PORT/_state" | python3 -c "import json,sys; print(repr(json.load(sys.stdin)['bookmarks'][sys.argv[1]]['note']))" "$1"; }
[ "$(item bm118 note)" = "('from the web',)" ] || fail "note from Readeck: $(item bm118 note)"
"$CLI" "$N" note bm119 '  my "first" note 
' >/dev/null
"$CLI" "$N" note bm118 "changed here" >/dev/null
"$CLI" "$N" note bm117 "one" >/dev/null
runn | grep -q "pushed=3 .*pending=0" || fail "sending notes"
[ "$(note_of bm119)" = "'my \"first\" note'" ] || fail "new note: $(note_of bm119)"
[ "$(note_of bm118)" = "'changed here'" ] || fail "changed note: $(note_of bm118)"
"$CLI" "$N" note bm117 "one, and two" >/dev/null
"$CLI" "$N" note bm118 "" >/dev/null
"$CLI" "$N" note bm119 "mine" >/dev/null
post _set '{"bm117":{"note":"theirs"}}'
runn | grep -q "pushed=3 .*pending=0" || fail "sending changed notes"
[ "$(note_of bm117)" = "'theirs\n\none, and two'" ] || fail "both changed: $(note_of bm117)"
[ "$(note_of bm118)" = "''" ] || fail "a removed note stayed: $(note_of bm118)"
[ "$(note_of bm119)" = "'mine'" ] || fail "changed twice: $(note_of bm119)"
runn | grep -q "pushed=0 " || fail "notes were sent again"
[ "$("$CLI" "$N" find theirs | cut -f1)" = "bm117" ] || fail "searching notes"

echo "42. bookmarked pictures: a page with the picture and what Readeck says about it"
post _set "{\"bm119\":{\"type\":\"photo\",\"has_article\":false,\"word_count\":0,\"description\":\"Rain & <b>sun\",\"note\":\"\",\"resources\":{\"image\":{\"src\":\"http://127.0.0.1:$PORT/img/photo.png?a=1&b=2\",\"width\":800,\"height\":600}}},
\"bm118\":{\"type\":\"video\",\"has_article\":false,\"resources\":{\"image\":{\"src\":\"http://127.0.0.1:$PORT/img/still.png\"}}}}"
fresh "rule = newest
rule_count = 3
download_images = no"
out=$(runn) || true
echo "$out" | grep -q "rc=0 .*downloaded=3 .*errors=0" || fail "syncing a picture: $out"
"$CLI" "$N" list | grep -q "^bm119" || fail "the picture didn't come"
"$CLI" "$N" list | grep -q "^bm118" && fail "a video has nothing to read"
"$CLI" "$N" text bm119 | grep -q "^caption .*|Rain & <b>sun" || fail "its caption: $("$CLI" "$N" text bm119)"
[ "$(nimg bm119)" = 1 ] || fail "the picture itself isn't here"
runn | grep -q "downloaded=0 " || fail "the picture came twice"

echo "43. dictionaries: StarDict, packed or not, other forms of a word, broken files"
define() { "$CLI" "$N" define "$1"; }
define run | grep -q "^0 dictionaries" || fail "dictionaries out of nowhere"
python3 "$(dirname "$0")/make_dict.py" "$N/data/dict"
define "harbour" | grep -q "ships shelter.*Long entry. The end.</p>" || fail "an entry across pieces of a .dz: $(define harbour)"
define "Harbours," | grep -q "ships shelter" || fail "a plural"
define "“running”" | grep -q "To go fast" || fail "running"
define run | grep -q "<p>rʌn</p><p>plain text</p><div>.*course</div>" || fail "several fields: $(define run)"
define lying | grep -q "nothing" || fail "lying is beyond these rules"
[ "$(define TABLE | grep -o "Furniture\|Rows" | wc -l | tr -d ' ')" = 2 ] || fail "both tables: $(define TABLE)"
define "ÉTÉS" | grep -q "summer &lt; autumn<br>second line" || fail "a .syn, 64 bits, .idx.gz: $(define ÉTÉS)"
define mots | grep -q "<p>word</p>" || fail "mots"
define "zebra" | grep -q "nothing" || fail "zebra"
for f in english/english.dict.dz english/english.idx french/french.idx.gz french/french.syn mixed/mixed.dict; do
	python3 - "$N/data/dict/$f" <<'P'
import random, sys
random.seed(7)
d = bytearray(open(sys.argv[1], "rb").read())
for i in range(len(d) // 20 + 2): d[random.randrange(len(d))] = random.randrange(256)
open(sys.argv[1], "wb").write(d[:len(d) * 9 // 10])
P
done
for w in harbour run mots été a0400; do define "$w" >/dev/null || fail "broken dictionary files: $w"; done
"$CLI" "$N" list >/dev/null

echo "44. a highlights file only where there are highlights, also in libraries from before"
post _annotate '{"bm110":{"id":"r44","start_selector":"section/p[1]","start_offset":0,"end_selector":"section/p[1]","end_offset":5,"color":"yellow","text":"First"}}'
fresh "rule = newest
rule_count = 15"
runn | grep -q "rc=0 .*downloaded=1[0-9]" || fail "sync"
[ "$(ls "$N"/data/hl/*.json | grep -c bm110)" = 1 ] || fail "the highlight didn't come"
Q=
for x in $("$CLI" "$N" list | cut -f1); do [ -e "$N/data/hl/$x.json" ] || Q=$x; done
[ -n "$Q" ] || fail "every article has a highlights file: $(ls "$N/data/hl")"
printf '[\n]\n' >"$N/data/hl/$Q.json"
runn | grep -q "rc=0 pushed=0 .*pending=0" || fail "sync with an empty highlights file"
[ ! -e "$N/data/hl/$Q.json" ] && [ -e "$N/data/hl/bm110.json" ] || fail "only the empty file should go: $(ls "$N/data/hl")"
"$CLI" "$N" hl "$Q" "section/p[1]" 0 5 red >/dev/null
runn | grep -q "rc=0 .*highlights=1" || fail "the highlight wasn't sent"
"$CLI" "$N" hls "$Q" | grep -q red || fail "the highlight went missing here"
"$CLI" "$N" hldel "$Q" "$("$CLI" "$N" hls "$Q" | awk '{print $1}')" >/dev/null
runn | grep -q "rc=0 " || fail "removing it"
[ -z "$(anns "$Q")" ] && [ ! -e "$N/data/hl/$Q.json" ] || fail "the last highlight removed: $(anns $Q) $(ls "$N/data/hl")"

echo "all sync tests passed"
