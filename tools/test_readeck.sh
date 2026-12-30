#!/bin/sh
# End-to-end sync tests against a real Readeck server in Docker (not the mock), so API changes in
# Readeck show up here before they reach a Kindle.
#   tools/test_readeck.sh <rk-cli> [image]      (make real-test)
# Readeck fetches fixture pages from a local web server, so its SSRF guard (extractor.denied_ips)
# is switched off in the throwaway config below.
set -eu
CLI="$1"
IMAGE="${2:-${READECK_IMAGE:-codeberg.org/readeck/readeck:latest}}"
RPORT=${RPORT:-8780}
PPORT=${PPORT:-8781}
NAME=rk-real-readeck-$$
T="$(mktemp -d)"
unset HTTPS_PROXY HTTP_PROXY https_proxy http_proxy || true
export RK_QUIET=1
B="http://127.0.0.1:$RPORT"
PAGES_PID=
cleanup() {
	docker rm -f "$NAME" >/dev/null 2>&1 || true
	[ -n "$PAGES_PID" ] && kill "$PAGES_PID" 2>/dev/null
	rm -rf "$T"
}
trap cleanup EXIT
fail() { echo "FAIL: $*"; docker logs "$NAME" 2>&1 | tail -20; exit 1; }

# ---- fixture pages
mkdir -p "$T/pages"
python3 - "$T/pages" <<'EOF'
import struct, sys, zlib
d = sys.argv[1]
words = " ".join("Lorem ipsum dolor sit amet word%d" % k for k in range(150))
for i in range(1, 5):
    open(f"{d}/a{i}.html", "w").write(
        f"<!doctype html><html><head><title>Fixture article {i}</title><meta name='author' content='Ann Author'>"
        f"<meta property='article:published_time' content='2025-03-31T10:00:00Z'></head><body><article>"
        f"<h1>Fixture article {i}</h1><p>{words}</p><p>Second paragraph with <b>bold</b> text.</p>"
        f"<figure><img src='/img{i}.png' width='200' height='100' alt='pic'><figcaption>A caption</figcaption></figure>"
        f"<p>{words}</p></article></body></html>")
    w, h = 200, 100
    raw = b"".join(b"\x00" + bytes((x + i * 40) % 256 for x in range(w)) for _ in range(h))
    c = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    open(f"{d}/img{i}.png", "wb").write(b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
                                        + c(b"IDAT", zlib.compress(raw)) + c(b"IEND", b""))
EOF
python3 -m http.server "$PPORT" --bind 0.0.0.0 --directory "$T/pages" >/dev/null 2>&1 &
PAGES_PID=$!

# ---- Readeck
cat >"$T/config.toml" <<EOF
[main]
log_level = "WARN"
secret_key = "ci-only-ci-only-ci-only-ci-only-ci-only-ci-only-ci-only-ci-only"
data_directory = "data"
[server]
host = "0.0.0.0"
port = $RPORT
[database]
source = "sqlite3:data/db.sqlite3"
[extractor]
denied_ips = []
EOF
chmod 644 "$T/config.toml"
if [ "$(uname)" = Linux ]; then
	NET="--network host"; PAGES="http://127.0.0.1:$PPORT"
else
	NET="-p $RPORT:$RPORT"; PAGES="http://host.docker.internal:$PPORT"
fi
docker pull -q "$IMAGE" >/dev/null 2>&1 || true
# shellcheck disable=SC2086
docker run -d --name "$NAME" $NET -v "$T/config.toml:/readeck/config.toml:ro" "$IMAGE" >/dev/null
up() { for _ in $(seq 1 60); do curl -sf "$B/api/info" >/dev/null && return 0; sleep 1; done; fail "Readeck didn't start"; }
up
VERSION=$(curl -s "$B/api/info" | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"]["canonical"])')
echo "Readeck $VERSION ($IMAGE)"
docker exec "$NAME" readeck user -config config.toml -u kindletest -p ci-password-123 -email ci@example.invalid >/dev/null
docker restart "$NAME" >/dev/null # it checks for users at start (onboarding)
up

# web sign-in, then an API token from Profile -> API tokens
JAR="$T/jar"
curl -s -c "$JAR" -b "$JAR" -o /dev/null -X POST -H "Origin: $B" --data 'username=kindletest&password=ci-password-123' "$B/login"
L=$(curl -s -c "$JAR" -b "$JAR" -o /dev/null -w '%{redirect_url}' -X POST -H "Origin: $B" "$B/profile/tokens")
TOKEN=$(curl -s -c "$JAR" -b "$JAR" "$L" | sed -n 's/.*data-clipboard-target="content" value="\([A-Za-z0-9_-]*\)".*/\1/p' | head -1)
[ -n "$TOKEN" ] || fail "couldn't create an API token"

K="$T/kindle"
mkdir -p "$K/data"
cfg() { printf 'server = %s\ntoken = %s\n%s\n' "$B" "$TOKEN" "$1" >"$K/config.ini"; }
run() { "$CLI" "$K" sync 2>/dev/null || true; }
api() { curl -s -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' "$@"; }
field() { api "$B/api/bookmarks/$1" | F="$2" python3 -c 'import json,os,sys; print(json.load(sys.stdin).get(os.environ["F"]))'; }
wait_loaded() {
	for _ in $(seq 1 30); do
		[ "$(api "$B/api/bookmarks?limit=50" | python3 -c 'import json,sys; print(sum(b.get("state",0)==2 for b in json.load(sys.stdin)))')" = 0 ] && return 0
		sleep 1
	done
	fail "Readeck is still extracting"
}

echo "R1. save links from the Kindle (POST /api/bookmarks, Bookmark-Id header)"
cfg "rule = newest
rule_count = 10"
for i in 1 2 3; do
	OUT=$("$CLI" "$K" save "$PAGES/a$i.html")
	echo "$OUT" | grep -q "save status=202 id=." || fail "save a$i: $OUT"
	eval "ID$i=\$(echo \"\$OUT\" | sed -n 's/.*id=//p')"
done
wait_loaded
[ "$(field "$ID1" title)" = "Fixture article 1" ] || fail "Readeck didn't extract the fixture: $(field "$ID1" title)"
"$CLI" "$K" search "Fixture" | grep -q "^$ID2" || fail "search didn't find the saved articles"

echo "R2. first sync: metadata, articles and images come down, in one batch"
OUT=$("$CLI" "$K" sync 2>"$T/r2.log" || true)
echo "$OUT" | grep -q "rc=0 pushed=0 added=3 removed=0 downloaded=3" || fail "first sync: $OUT"
for id in "$ID1" "$ID2" "$ID3"; do [ -s "$K/data/articles/$id.html" ] || fail "article $id not downloaded"; done
grep -q "Lorem ipsum" "$K/data/articles/$ID1.html" || fail "article text missing"
ls "$K/data/img/$ID1/" 2>/dev/null | grep -q . || fail "images not downloaded"
grep -q "batch: 3 of 3 articles, 3 images" "$T/r2.log" || fail "not a batch (POST /api/bookmarks/sync): $(cat "$T/r2.log")"
api "$B/api/bookmarks/$ID1/article" | cmp - "$K/data/articles/$ID1.html" || fail "the batch's text isn't the article's"

echo "R3. changes made on the Kindle go up: progress, favourite, labels, archive, highlight"
"$CLI" "$K" progress "$ID1" 50 >/dev/null
"$CLI" "$K" fav "$ID2" 1 >/dev/null
"$CLI" "$K" label "$ID1" +from-kindle >/dev/null
"$CLI" "$K" archive "$ID3" >/dev/null
"$CLI" "$K" hl "$ID1" "section/article/p[1]" 0 11 yellow >/dev/null
OUT=$(run)
echo "$OUT" | grep -q "rc=0 pushed=" || fail "push: $OUT"
echo "$OUT" | grep -q "errors=0" || fail "push had errors: $OUT"
[ "$(field "$ID1" read_progress)" = 50 ] || fail "progress didn't reach Readeck: $(field "$ID1" read_progress)"
[ "$(field "$ID2" is_marked)" = True ] || fail "favourite didn't reach Readeck"
field "$ID1" labels | grep -q "from-kindle" || fail "label didn't reach Readeck: $(field "$ID1" labels)"
[ "$(field "$ID3" is_archived)" = True ] || fail "archive didn't reach Readeck"
N=$(api "$B/api/bookmarks/$ID1/annotations" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')
[ "$N" = 1 ] || fail "highlight didn't reach Readeck ($N annotations)"
"$CLI" "$K" hls "$ID1" | grep -q dirty && fail "highlight still marked unsent"
"$CLI" "$K" list | grep -q "^$ID3" && fail "archived article still on the Kindle"

echo "R4. changes made in Readeck come down (incremental sync)"
api -o /dev/null -X PATCH -d '{"read_progress":30,"add_labels":["from-readeck"]}' "$B/api/bookmarks/$ID2"
OUT=$(run)
echo "$OUT" | grep -q "rc=0 " || fail "incremental: $OUT"
grep -q '"incremental":1' "$K/data/library.json" || fail "didn't use /api/bookmarks/sync"
"$CLI" "$K" list | grep "^$ID2" | grep -q " 30%" || fail "progress from Readeck didn't come down: $("$CLI" "$K" list)"

echo "R5. deleted in Readeck: gone from the Kindle"
api -o /dev/null -X DELETE "$B/api/bookmarks/$ID2"
sleep 1
OUT=$(run)
echo "$OUT" | grep -q "rc=0 " || fail "sync after delete: $OUT"
"$CLI" "$K" list | grep -q "^$ID2" && fail "deleted article still on the Kindle"

echo "R6. a Readeck collection as the sync source"
OUT=$("$CLI" "$K" save "$PAGES/a4.html")
ID4=$(echo "$OUT" | sed -n 's/.*id=//p')
[ -n "$ID4" ] || fail "save a4: $OUT"
wait_loaded
api -o /dev/null -X PATCH -d '{"add_labels":["kindle-ci"]}' "$B/api/bookmarks/$ID4"
api -o /dev/null -X POST -d '{"name":"Kindle CI","labels":"kindle-ci"}' "$B/api/bookmarks/collections"
CID=$(api "$B/api/bookmarks/collections" | python3 -c 'import json,sys; print([c["id"] for c in json.load(sys.stdin) if c["name"]=="Kindle CI"][0])')
cfg "rule = newest
rule_count = 10
rule_collection = $CID
rule_collection_name = Kindle CI"
OUT=$(run)
echo "$OUT" | grep -q "rc=0 " || fail "collection sync: $OUT"
"$CLI" "$K" list | grep -q "^$ID4" || fail "collection member not downloaded"
"$CLI" "$K" list | grep "^$ID1" | grep -q "rule" && fail "non-member counted as in the rule"
"$CLI" "$K" list | grep -q "^$ID1" || fail "in-progress article dropped by the collection rule"

echo "R7. sign in by approving the Kindle (OAuth device flow)"
cfg "rule = newest
rule_count = 10"
printf 'server = %s\n' "$B" >"$K/config.ini"
rm -f "$K/data/token"
"$CLI" "$K" oauth >"$T/oauth" 2>&1 &
OAUTH=$!
for _ in $(seq 1 20); do grep -q "^code " "$T/oauth" && break; sleep 0.5; done
UC=$(sed -n 's/^code \([^ ]*\) at.*/\1/p' "$T/oauth")
[ -n "$UC" ] || fail "no device code: $(cat "$T/oauth")"
curl -s -c "$JAR" -b "$JAR" -o /dev/null -X POST -H "Origin: $B" --data "user_code=$UC&granted=1" "$B/device?user_code=$UC"
wait $OAUTH || true
grep -q "token saved" "$T/oauth" || fail "approval didn't give the Kindle a token: $(cat "$T/oauth")"
OUT=$("$CLI" "$K" sync 2>/dev/null || true)
echo "$OUT" | grep -q "rc=0 " || fail "sync with the approved token: $OUT"

echo "R8. author and date, a tapped link, a picture, a note on an article"
kept() { K1="$1" F="$2" python3 -c 'import json,os,sys; print([i.get(os.environ["F"], "") for i in json.load(open(sys.argv[1]))["items"] if i["id"] == os.environ["K1"]][0])' "$K/data/library.json"; }
[ "$(kept "$ID1" authors)" = "Ann Author" ] || fail "author: $(kept "$ID1" authors)"
[ "$(kept "$ID1" published)" = "2025-03-31" ] || fail "publication date: $(kept "$ID1" published)"
"$CLI" "$K" tap-link "$PAGES/a2.html" >/dev/null
"$CLI" "$K" tap-link "$PAGES/img3.png" >/dev/null
OUT=$("$CLI" "$K" sync 2>/dev/null || true)
echo "$OUT" | grep -q "rc=0 pushed=2 .*pending=0" || fail "saving tapped links: $OUT"
wait_loaded
OUT=$("$CLI" "$K" sync 2>/dev/null || true)
echo "$OUT" | grep -q "rc=0 " || fail "sync after saving links: $OUT"
"$CLI" "$K" list | grep "pinned" | grep -q "Fixture article 2" || fail "the tapped link's article didn't come: $("$CLI" "$K" list)"
PIC=$(api "$B/api/bookmarks?limit=50" | python3 -c 'import json,sys; print(next((b["id"] for b in json.load(sys.stdin) if b["type"] == "photo"), ""))')
[ -n "$PIC" ] || fail "Readeck didn't make a picture of an image's address"
"$CLI" "$K" text "$PIC" | grep -q "^img" || fail "no page for the picture: $("$CLI" "$K" text "$PIC")"
ls "$K/data/img/$PIC/" 2>/dev/null | grep -q . || fail "the picture wasn't downloaded"
if grep -q '"server_notes":true' "$K/data/library.json"; then
	"$CLI" "$K" note "$ID1" "a note from the Kindle" >/dev/null
	run >/dev/null
	[ "$(field "$ID1" note)" = "a note from the Kindle" ] || fail "note: $(field "$ID1" note)"
	api -o /dev/null -X PATCH -d '{"note":"changed in Readeck"}' "$B/api/bookmarks/$ID1"
	run >/dev/null
	[ "$(kept "$ID1" note)" = "changed in Readeck" ] || fail "note from Readeck: $(kept "$ID1" note)"
else echo "   (this Readeck has no notes on articles)"; fi

echo "all real Readeck tests passed (Readeck $VERSION)"
