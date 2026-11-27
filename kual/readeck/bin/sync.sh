#!/bin/sh
# Background sync without opening the UI (pushes progress, pulls new articles).
BASE="$(cd "$(dirname "$0")/.." && pwd)"
LOG=/tmp/readeck-kindle-sync.log
(
	if [ "$(lipc-get-prop com.lab126.wifid cmState 2>/dev/null)" != "CONNECTED" ]; then
		lipc-set-prop com.lab126.cmd wirelessEnable 1 2>/dev/null
		i=0
		while [ $i -lt 30 ] && [ "$(lipc-get-prop com.lab126.wifid cmState 2>/dev/null)" != "CONNECTED" ]; do
			sleep 1; i=$((i + 1))
		done
		sleep 2
	fi
	RK_QUIET=1 "$BASE/bin/rk-cli" "$BASE" sync >"$LOG" 2>&1
	eips 0 0 "Readeck: $(tail -n 1 "$LOG" | cut -c1-48)" >/dev/null 2>&1
) &
