#!/bin/sh
# Drives the real app on a fake 1264x1680 framebuffer against the mock server.
# Checks: it syncs, every screen draws without crashing (ASan), a highlight made in the reader
# reaches the server with a Readeck selector, the approval sign-in stores a token,
# and the phone setup page answers. Screenshots land in build/shots/*.png (needs Pillow for PNGs).
set -eu
APP="$1"
SHIM="$2"
PORT=8765
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SHOTS="$ROOT/build/shots"
T="$(mktemp -d)"
unset HTTPS_PROXY HTTP_PROXY https_proxy http_proxy || true
python3 "$ROOT/tools/mock_readeck.py" $PORT 120 &
MOCK=$!
trap 'kill $MOCK 2>/dev/null; rm -rf "$T"' EXIT
sleep 1
rm -rf "$SHOTS" && mkdir -p "$SHOTS"
cp -r "$ROOT/kual/readeck" "$T/base"
printf 'server = http://127.0.0.1:%s\ntoken = testtoken\nrule_count = 30\n' $PORT >"$T/base/config.ini"
ASAN_LIB="$(gcc -print-file-name=libasan.so)"
fail() { echo "FAIL: $*"; exit 1; }
run() {
	ASAN_OPTIONS=detect_leaks=0 RK_FAKE_DEVICE=1 RK_SCRIPT="$1" RK_SHOTS="$SHOTS" RK_TMP="$T/tmp" \
		LD_PRELOAD="$ASAN_LIB $SHIM" timeout 120 "$APP" "$T/base" 2>"$T/err" || { cat "$T/err"; fail "app exited with an error"; }
	grep -q "ERROR: AddressSanitizer\|runtime error" "$T/err" && { cat "$T/err"; fail "sanitizer"; } || true
}
S="$T/script"

echo "1. sync + library, sort, article actions, labels"
cat >"$S" <<'EOF'
shot 01_library
tap 1150 272
shot 02_sort
tap 900 692
hold 600 440
shot 03_item_actions
tap 600 100
tap 670 272
shot 04_labels
tap 100 64
quit
EOF
run "$S"
[ "$(ls "$T/base/data/articles" | wc -l)" -ge 30 ] || fail "sync didn't download"

echo "2. browse, sync settings, device"
NOSYNC=1
cat >"$S" <<'EOF'
tap 620 64
shot 05_browse
tap 100 64
tap 1010 64
shot 06_sync_settings
tap 600 516
shot 06b_collections
tap 600 532
shot 06c_collection_set
tap 1150 64
shot 07_device
quit
EOF
RK_NO_SYNC=1 run "$S"
grep -q '"rule_collection":"col1"' "$T/base/data/settings.json" || fail "collection pick not saved"
sed 's/"rule_collection":"col1"/"rule_collection":""/' "$T/base/data/settings.json" >"$T/s.tmp" && mv "$T/s.tmp" "$T/base/data/settings.json"

echo "3. reader, menu, text settings, light, highlight, contents, end, sleep"
cat >"$S" <<'EOF'
tap 600 340
shot 10_reader
key fwd
tap 600 80
shot 11_menu
tap 525 130
shot 12_text_settings
tap 1150 540
tap 600 80
tap 735 130
shot 13_light
tap 1150 1080
hold 300 760
drag 900 900
release 900 900
shot 14_select
tap 570 130
tap 260 270
shot 15_highlighted
tap 600 80
tap 315 130
shot 16_contents
tap 100 64
tap 600 80
tap 945 130
shot 17_end
key back
sleep
shot 18_sleep
wake
quit
EOF
RK_NO_SYNC=1 run "$S"
printf 'quit\n' >"$S"
run "$S" # syncs on start: pushes the highlight
curl -s "localhost:$PORT/_state" | grep -q '"start_selector": "section/p\[' || fail "highlight didn't reach the server"

echo "4. approval sign-in"
cat >"$S" <<'EOF'
tap 1010 64
tap 1150 64
tap 600 170
shot 20_server
tap 296 370
shot 21_code
wait 2
tick
wait 2
tick
wait 2
tick
quit
EOF
( sleep 4; curl -s -XPOST "localhost:$PORT/_approve" >/dev/null ) &
RK_NO_SYNC=1 run "$S"
grep -q oauth-token-1 "$T/base/data/token" || fail "approval sign-in didn't store a token"

echo "5. phone setup page"
printf 'tap 1010 64\ntap 1150 64\ntap 600 170\nwait 1\nwait 1\nwait 1\nwait 1\nwait 1\nwait 1\nquit\n' >"$S"
( sleep 3; curl -s -m 5 localhost:8080/ | grep -q "Code shown on the Kindle" &&
  curl -s -m 5 -o /dev/null -w "%{http_code}" -d "pin=0000&server=http%3A%2F%2Fevil.example&token=x" localhost:8080/save >"$T/wrongpin" &&
  curl -s -m 10 -d "pin=4711&server=http%3A%2F%2F127.0.0.1%3A$PORT&token=testtoken" localhost:8080/save >/dev/null ) &
RK_SETUP_PIN=4711 RK_NO_SYNC=1 run "$S"
[ "$(cat "$T/wrongpin")" = 403 ] || fail "phone page accepted a wrong code"
grep -q evil "$T/base/data/settings.json" && fail "wrong code changed the server"
grep -q testtoken "$T/base/data/token" || fail "phone setup didn't save the token"

if python3 -c "import PIL" 2>/dev/null; then
	python3 - "$SHOTS" <<'EOF'
import glob, sys
from PIL import Image
for f in glob.glob(sys.argv[1] + "/*.pgm"):
    im = Image.open(f); im.resize((im.size[0] // 2, im.size[1] // 2)).save(f[:-4] + ".png")
EOF
fi
echo "ui smoke test passed ($(ls "$SHOTS"/*.pgm | wc -l) screenshots in build/shots)"
