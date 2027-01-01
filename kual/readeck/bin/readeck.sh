#!/bin/sh
# Launch Readeck full-screen: pause the stock UI, run, then hand the screen back.
#
# framework_mode (config.ini):
#   pause (default) - SIGSTOP the window manager (awesome) while we run, as KOReader does on FW 5.x.
#                     The framework (cvm) keeps running: powerd asks it (com.lab126.kaf frameworkStarted)
#                     before it will sleep, so a SIGSTOPped cvm means the power button is ignored.
#   stop            - stop lab126_gui entirely and restart it on exit. Slower, most robust.
#   none            - leave it alone (debugging only: the stock UI will fight over the screen).

BASE="$(cd "$(dirname "$0")/.." && pwd)"
LOG=/tmp/readeck-kindle.log
TMPD=/tmp/readeck-kindle
PIDF=$TMPD/readeck.pid
mkdir -p "$TMPD"
setting() { sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$BASE/config.ini" 2>/dev/null | tr -d '\r' | tail -n 1; }
MODE="${FRAMEWORK_MODE:-$(setting framework_mode)}"
[ -z "$MODE" ] && MODE=pause
# RK_RELAUNCH=1: we're the new copy started by "Relaunch" after an in-app update. The stock UI is
# still paused from the previous run, so skip pausing.
# Whether we stopped the statusbar is kept in a file, not a variable, so it survives the relaunch
# (even into an older or newer launcher) and gets restored by whichever copy exits last.
SBF=$TMPD/statusbar-stopped
AGAIN=

run() {
	if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then exit 0; fi
	echo $$ >"$PIDF"
	if [ -n "$RK_RELAUNCH" ]; then
		echo "--- $(date) mode=$MODE (relaunched after an update)" >"$LOG"
	else
		echo "--- $(date) mode=$MODE" >"$LOG"
		sleep 1 # let KUAL close its menu
		lipc-set-prop com.lab126.pillow disableEnablePillow disable 2>/dev/null
		# FW 5.16+: the clock/battery bar is its own upstart job and keeps drawing over us otherwise
		# (KOReader does the same; verified on FW 5.17.1)
		if [ -f /etc/upstart/statusbar.conf ] && status statusbar 2>/dev/null | grep -q running; then
			stop statusbar >/dev/null 2>&1 && : >"$SBF"
		fi
		case "$MODE" in
			pause) killall -STOP awesome 2>/dev/null ;;
			stop) stop lab126_gui >/dev/null 2>&1; sleep 2 ;;
		esac
	fi

	"$BASE/bin/readeck" "$BASE" >>"$LOG" 2>&1
	echo "exit code $?" >>"$LOG"
	# an in-app update stages the binary as readeck.new (it can't overwrite itself while running)
	if [ -s "$BASE/bin/readeck.new" ]; then
		mv -f "$BASE/bin/readeck.new" "$BASE/bin/readeck" && chmod +x "$BASE/bin/readeck" && echo "updated the app" >>"$LOG"
	fi
	# "Relaunch" after an update: keep the stock UI paused and start again (below)
	if [ -f "$TMPD/relaunch" ]; then
		rm -f "$TMPD/relaunch" "$PIDF"
		AGAIN=1
		return
	fi

	case "$MODE" in
		pause) killall -CONT awesome 2>/dev/null ;;
		stop) start lab126_gui >/dev/null 2>&1 ;;
	esac
	if [ -f "$SBF" ]; then start statusbar >/dev/null 2>&1; rm -f "$SBF"; fi
	lipc-set-prop com.lab126.pillow disableEnablePillow enable 2>/dev/null
	if [ -f "$TMPD/exit-home" ]; then
		lipc-set-prop com.lab126.appmgrd start app://com.lab126.booklet.home 2>/dev/null
	else
		# back to whatever was open: the resumed framework repaints on its next update;
		# a full-screen flash clears our last frame meanwhile
		eips -c >/dev/null 2>&1 || true
	fi
	rm -f "$PIDF"
	# background sync helper (experimental), if switched on in Settings, Syncing
	if [ -f "$BASE/data/schedule" ] && ! grep -q off "$BASE/data/schedule"; then
		"$BASE/bin/scheduler.sh" </dev/null >/dev/null 2>&1 &
	fi
}

# Detach from KUAL (which lives inside the framework we're about to pause)
if [ "$1" != "--fg" ]; then
	if command -v setsid >/dev/null 2>&1; then setsid "$0" --fg </dev/null >/dev/null 2>&1 &
	else nohup "$0" --fg </dev/null >/dev/null 2>&1 &
	fi
	exit 0
fi
run
# ...and this script as readeck.sh.new: swap it in last, with exec, so sh never reads the new file
# mid-run
if [ -n "$AGAIN" ]; then
	[ -s "$BASE/bin/readeck.sh.new" ] && mv -f "$BASE/bin/readeck.sh.new" "$BASE/bin/readeck.sh"
	exec env RK_RELAUNCH=1 sh "$BASE/bin/readeck.sh" --fg
fi
if [ -s "$BASE/bin/readeck.sh.new" ]; then exec mv -f "$BASE/bin/readeck.sh.new" "$BASE/bin/readeck.sh"; fi
