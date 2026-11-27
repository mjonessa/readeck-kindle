#!/bin/sh
P=/tmp/readeck-kindle/scheduler.pid
[ -f "$P" ] && kill "$(cat "$P")" 2>/dev/null
pkill -f "lipc-wait-event -m com.lab126.powerd readyToSuspend" 2>/dev/null
rm -f "$P"
eips 0 0 "Readeck: background sync stopped" >/dev/null 2>&1
