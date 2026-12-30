#!/bin/sh
# EXPERIMENTAL background sync while the Kindle sleeps (Device -> Background sync).
# Before the Kindle suspends we ask powerd to wake us at the next slot (nightly 03:00, or every 6 h);
# when it wakes at/after that time we sync (Wi-Fi on, push + pull, Wi-Fi off) and let it sleep again.
# It's kept awake while that runs. A sync that fails is tried again after 10, 30 and 60 minutes.
# Needs a firmware that honours `lipc-set-prop com.lab126.powerd rtcWakeup <seconds>`.
BASE="$(cd "$(dirname "$0")/.." && pwd)"
RUN="${RK_RUN_DIR:-/tmp/readeck-kindle}" # tests
PIDF=$RUN/scheduler.pid
LOG="${RK_RUN_DIR:-/tmp}/readeck-kindle-sync.log"
mkdir -p "$RUN"
. "$BASE/bin/awake.sh"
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

schedule() { cat "$BASE/data/schedule" 2>/dev/null; }

arm() { # ask to be woken at NEXT
	secs=$((NEXT - $(date +%s))); [ "$secs" -lt 60 ] && secs=60
	lipc-set-prop -i com.lab126.powerd rtcWakeup "$secs" 2>/dev/null
}

sync_now() { # exit status: 0 done, 3 the library is in use, else it failed
	WASON=$(lipc-get-prop com.lab126.cmd wirelessEnable 2>/dev/null)
	lipc-set-prop -i com.lab126.cmd wirelessEnable 1 2>/dev/null
	i=0; while [ $i -lt 40 ] && [ "$(lipc-get-prop com.lab126.wifid cmState 2>/dev/null)" != CONNECTED ]; do sleep 1; i=$((i + 1)); done
	RK_QUIET=1 "$BASE/bin/rk-cli" "$BASE" sync >"$LOG" 2>&1
	rc=$?
	[ "$WASON" != 1 ] && lipc-set-prop -i com.lab126.cmd wirelessEnable 0 2>/dev/null
	return $rc
}

SCHED=$(schedule)
NEXT=$(next_slot)
TRIES=0
lipc-wait-event -m com.lab126.powerd readyToSuspend,wakeupFromSuspend,resuming 2>/dev/null | while read -r ev _; do
	[ "$(next_slot)" = 0 ] && break
	# don't run while the app is open
	[ -f "$RUN/readeck.pid" ] && kill -0 "$(cat "$RUN/readeck.pid")" 2>/dev/null && continue
	case "$ev" in
		readyToSuspend)
			S=$(schedule) # changed in the app since: work out the slot again
			[ "$S" = "$SCHED" ] || { SCHED=$S; NEXT=$(next_slot); TRIES=0; }
			arm ;;
		wakeupFromSuspend|resuming)
			[ "$(date +%s)" -ge "$NEXT" ] || continue
			awake_on
			sync_now
			rc=$?
			NEXT=$(next_slot)
			if [ $rc = 0 ] || [ $rc = 3 ]; then TRIES=0
			else
				TRIES=$((TRIES + 1))
				case $TRIES in 1) wait=600 ;; 2) wait=1800 ;; 3) wait=3600 ;; *) wait=0; TRIES=0 ;; esac
				again=$(($(date +%s) + wait))
				[ $wait -gt 0 ] && [ "$again" -lt "$NEXT" ] && NEXT=$again
				echo "failed (exit $rc), next try at $(date -d "@$NEXT" 2>/dev/null || echo "$NEXT")" >>"$LOG"
			fi
			arm # here too: the "ready to suspend" that comes next may be one we already held back
			awake_off ;;
	esac
done
rm -f "$PIDF"
