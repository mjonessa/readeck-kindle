#!/bin/sh
# EXPERIMENTAL background sync while the Kindle sleeps (Device -> Background sync).
# Before the Kindle suspends we ask powerd to wake us at the next slot (nightly 03:00, or every 6 h);
# when it wakes at/after that time we sync (Wi-Fi on, push + pull, Wi-Fi off) and let it sleep again.
# Needs a firmware that honours `lipc-set-prop com.lab126.powerd rtcWakeup <seconds>`.
BASE="$(cd "$(dirname "$0")/.." && pwd)"
PIDF=/tmp/readeck-kindle/scheduler.pid
LOG=/tmp/readeck-kindle-sync.log
mkdir -p /tmp/readeck-kindle
if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then exit 0; fi
echo $$ >"$PIDF"

next_slot() {
	now=$(date +%s)
	case "$(cat "$BASE/data/schedule" 2>/dev/null)" in
		nightly)
			today3=$(date -d "$(date +%Y-%m-%d) 03:00" +%s 2>/dev/null || echo $((now - now % 86400 + 10800)))
			[ "$today3" -le "$now" ] && today3=$((today3 + 86400))
			echo "$today3" ;;
		6h) echo $(((now / 21600 + 1) * 21600)) ;;
		*) echo 0 ;;
	esac
}

SCHED=$(cat "$BASE/data/schedule" 2>/dev/null)
NEXT=$(next_slot)
lipc-wait-event -m com.lab126.powerd readyToSuspend,wakeupFromSuspend,resuming 2>/dev/null | while read -r ev _; do
	[ "$(next_slot)" = 0 ] && break
	# don't run while the app is open
	[ -f /tmp/readeck-kindle/readeck.pid ] && kill -0 "$(cat /tmp/readeck-kindle/readeck.pid)" 2>/dev/null && continue
	now=$(date +%s)
	case "$ev" in
		readyToSuspend)
			S=$(cat "$BASE/data/schedule" 2>/dev/null) # changed in the app since: work out the slot again
			[ "$S" = "$SCHED" ] || { SCHED=$S; NEXT=$(next_slot); }
			secs=$((NEXT - now)); [ "$secs" -lt 60 ] && secs=60
			lipc-set-prop -i com.lab126.powerd rtcWakeup "$secs" 2>/dev/null ;;
		wakeupFromSuspend|resuming)
			if [ "$now" -ge "$NEXT" ]; then
				WASON=$(lipc-get-prop com.lab126.cmd wirelessEnable 2>/dev/null)
				lipc-set-prop -i com.lab126.cmd wirelessEnable 1 2>/dev/null
				i=0; while [ $i -lt 40 ] && [ "$(lipc-get-prop com.lab126.wifid cmState 2>/dev/null)" != CONNECTED ]; do sleep 1; i=$((i + 1)); done
				RK_QUIET=1 "$BASE/bin/rk-cli" "$BASE" sync >"$LOG" 2>&1
				[ "$WASON" != 1 ] && lipc-set-prop -i com.lab126.cmd wirelessEnable 0 2>/dev/null
				NEXT=$(next_slot)
			fi ;;
	esac
done
rm -f "$PIDF"
