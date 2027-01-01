#!/bin/sh
# Drives the real app on a fake 1264x1680 framebuffer against the mock server.
# Checks: it syncs, every screen draws without crashing (ASan), a highlight made in the reader
# reaches the server with a Readeck selector, the approval sign-in stores a token,
# and the phone setup page answers. Screenshots land in build/shots/*.png (needs Pillow for PNGs).
set -eu
APP="$1"
SHIM="$2"
PORT=${PORT:-8765}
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

echo "2. browse, settings"
NOSYNC=1
cat >"$S" <<'EOF'
tap 620 64
shot 05_browse
tap 100 64
tap 1010 64
shot 06_settings
tap 600 240
shot 06a_keep
tap 900 256
shot 06b_collections
tap 600 532
shot 06c_collection_set
tap 100 64
tap 600 400
shot 06d_syncing
tap 100 64
tap 600 580
shot 06e_reading
tap 1070 256
shot 06f_font
tap 1160 1240
tap 100 64
tap 600 780
tap 800 471
shot 07_device
quit
EOF
RK_NO_SYNC=1 run "$S"
ls "$T/base/data/articles/"*.html >/dev/null 2>&1 || fail "one tap on Clear all downloads was enough"
# a tap refreshes only what it changed: the row of choices and the summary at the bottom
printf 'tap 1010 64\ntap 600 240\ntap 1180 760\ntap 450 760\nquit\n' >"$S"
RK_FB_LOG="$T/fb" RK_NO_SYNC=1 run "$S"
awk '/wfm=1 /{n++; if ($4 > 200) big++} END{exit !(n >= 4 && !big)}' "$T/fb" || { cat "$T/fb"; fail "a tap in settings refreshed too much"; }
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
tap 600 960
shot 20_server
tap 800 648
shot 20b_server_form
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
# a phone that connects and then sends nothing must not freeze the app: it's dropped after 5 s
# and the real requests behind it still get answered
printf 'tap 1010 64\ntap 600 960\ntap 800 648\n' >"$S"
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do printf 'wait 1\ntick\n' >>"$S"; done
printf 'quit\n' >>"$S"
( sleep 2; python3 -c 'import socket,time; s=socket.create_connection(("127.0.0.1",8080)); time.sleep(8)' ) &
( sleep 3; curl -s -m 10 localhost:8080/ | grep -q "Code shown on the Kindle" &&
  curl -s -m 5 -o /dev/null -w "%{http_code}" -d "pin=0000&server=http%3A%2F%2Fevil.example&token=x" localhost:8080/save >"$T/wrongpin" &&
  curl -s -m 10 -d "pin=4711&server=http%3A%2F%2F127.0.0.1%3A$PORT&token=testtoken" localhost:8080/save >/dev/null ) &
RK_SETUP_PIN=4711 RK_NO_SYNC=1 run "$S"
[ "$(cat "$T/wrongpin")" = 403 ] || fail "phone page accepted a wrong code"
grep -q evil "$T/base/data/settings.json" && fail "wrong code changed the server"
grep -q testtoken "$T/base/data/token" || fail "phone setup didn't save the token"

echo "6. browse: search the server, save a link (downloaded and pinned)"
# keyboard keys at 1264x1680: a 152,1370  r 452,1250  t 572,1250  ".com" 893,1610; Go 1134,898
cat >"$S" <<'EOF'
tap 620 64
tap 400 422
tap 152 1370
tap 452 1250
tap 572 1250
shot 30_search_typing
tap 1134 898
shot 31_search_results
tap 1029 422
tap 152 1370
tap 893 1610
shot 32_save_link
tap 1134 898
shot 33_link_saved
quit
EOF
RK_NO_SYNC=1 run "$S"
curl -s "localhost:$PORT/_log" | grep -q "search=art" || fail "Browse search didn't reach the server"
curl -s "localhost:$PORT/_state" | grep -q '"url": "https://a.com"' || fail "the saved link didn't reach the server"
ls "$T/base/data/articles/"saved*.html >/dev/null 2>&1 || fail "the saved link wasn't downloaded"

echo "6b. search the articles on the Kindle, then find the words in one"
cat >"$S" <<'EOF'
tap 470 64
tap 152 1370
tap 452 1250
tap 572 1250
shot 33b_find_typing
tap 1134 898
shot 33c_found
tap 600 340
tap 600 80
tap 315 130
shot 33d_found_in_article
tap 600 480
quit
EOF
RK_NO_SYNC=1 run "$S"

echo "6c. look a word up"
python3 "$ROOT/tools/make_dict.py" "$T/base/data/dict"
cat >"$S" <<'EOF'
tap 600 340
hold 230 730
release 230 730
tap 1060 1450
shot 33e_look_up
key fwd
tap 1140 800
quit
EOF
RK_NO_SYNC=1 run "$S"

echo "7. auto-rotate follows the accelerometer"
# settings.json (written by the app) wins over config.ini
cp "$T/base/data/settings.json" "$T/settings.keep"
python3 -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["orient"]="auto"; json.dump(d,open(p,"w"))' "$T/base/data/settings.json"
cat >"$S" <<'EOF'
turn 3
shot 34_auto_landscape
turn 2
shot 35_auto_upside_down
tap 600 340
shot 36_auto_reader_upside_down
turn 0
quit
EOF
RK_NO_SYNC=1 run "$S"
grep -q "auto-rotate: held at turn 3, screen now turn 3" "$T/err" || { cat "$T/err"; fail "didn't turn to landscape"; }
grep -q "auto-rotate: held at turn 2" "$T/err" || fail "didn't turn upside down"
mv "$T/settings.keep" "$T/base/data/settings.json"

echo "8. fonts: pick one of the Kindle's own (stand-ins here: DejaVu copied under Bookerly's names)"
KF="$T/kindle-fonts"; mkdir -p "$KF"
cp "$T/base/fonts/DejaVuSans.ttf" "$KF/Bookerly-Regular.ttf"; cp "$T/base/fonts/DejaVuSans-Oblique.ttf" "$KF/Bookerly-Italic.ttf"
cp "$T/base/fonts/DejaVuSans-Bold.ttf" "$KF/Bookerly-Bold.ttf"; cp "$T/base/fonts/DejaVuSans-BoldOblique.ttf" "$KF/Bookerly-BoldItalic.ttf"
cp "$T/base/config.ini" "$T/config.keep"
printf 'kindle_fonts_dir = %s\n' "$KF" >>"$T/base/config.ini"
cat >"$S" <<'EOF'
tap 600 340
tap 600 80
tap 525 130
tap 1070 669
shot 37_font_list
tap 340 1472
shot 38_font_picked
tap 1150 540
shot 39_reader_kindle_font
quit
EOF
RK_NO_SYNC=1 run "$S"
grep -q '"font":"kindle"' "$T/base/data/settings.json" && grep -q '"kindle_font":"Bookerly"' "$T/base/data/settings.json" || { grep font "$T/base/data/settings.json"; fail "Kindle font not picked"; }
grep -q "Kindle font\|couldn't load" "$T/err" && { cat "$T/err"; fail "Kindle font didn't load"; }
mv "$T/config.keep" "$T/base/config.ini"

echo "9. a page turn is saved once the screen is idle, without leaving the app"
place() { python3 -c 'import json,sys; print(sum(i["pos"] for i in json.load(open(sys.argv[1]))["items"]))' "$T/base/data/library.json" 2>/dev/null || echo none; }
BEFORE="$(place)"
printf 'tap 600 340\nkey fwd\nkey fwd\nwait 2\nwait 30\n' >"$S"
ASAN_OPTIONS=detect_leaks=0 RK_NO_SYNC=1 RK_FAKE_DEVICE=1 RK_SCRIPT="$S" RK_TMP="$T/tmp" LD_PRELOAD="$ASAN_LIB $SHIM" "$APP" "$T/base" 2>"$T/err" &
APP_PID=$!
SAVED=
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
	sleep 1
	NOW="$(place)"
	[ "$NOW" = none ] || [ "$NOW" = "$BEFORE" ] || { SAVED=1; break; }
done
kill -9 $APP_PID 2>/dev/null || true
wait $APP_PID 2>/dev/null || true
[ -n "$SAVED" ] || { cat "$T/err"; fail "the page turn wasn't saved"; }

echo "10. words longer than a line: Chinese, and addresses with accents"
python3 - "$T/base/data" <<'EOF'
import glob, json, sys
html = "<section><p>" + "可再生能源的发展，正在改变世界各国的电力市场。" * 60 + "</p><p>https://example.org/" + "é" * 500 + "</p><p>" + "W" * 900 + "</p></section>"
for f in glob.glob(sys.argv[1] + "/articles/*.html"): open(f, "w").write(html)
EOF
printf 'tap 600 340\nshot 40_long_words\nkey fwd\nshot 41_long_words_2\nquit\n' >"$S"
RK_NO_SYNC=1 run "$S"
cmp -s "$SHOTS/40_long_words.pgm" "$SHOTS/41_long_words_2.pgm" && fail "the long words didn't fill a page"

if python3 -c "import PIL" 2>/dev/null; then
	python3 - "$SHOTS" <<'EOF'
import glob, sys
from PIL import Image
for f in glob.glob(sys.argv[1] + "/*.pgm"):
    im = Image.open(f); im.resize((im.size[0] // 2, im.size[1] // 2)).save(f[:-4] + ".png")
EOF
fi
echo "ui smoke test passed ($(ls "$SHOTS"/*.pgm | wc -l) screenshots in build/shots)"
