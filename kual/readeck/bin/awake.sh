# Keep the Kindle awake while something runs (sourced by scheduler.sh and sync.sh):
#   awake_on; long job; awake_off
# powerd goes Active -> Screen Saver -> Ready to Suspend (about 5 s) -> suspended. preventScreenSaver
# holds the first step; deferSuspend only counts in the last one, so it's repeated every 3 s.
AWAKE_PID=
awake_on() {
	AWAKE_WAS=$(lipc-get-prop com.lab126.powerd preventScreenSaver 2>/dev/null)
	lipc-set-prop -i com.lab126.powerd preventScreenSaver 1 2>/dev/null
	AWAKE_FOR=$(exec sh -c 'echo $PPID') # this shell, also when it's a ( ) that $$ doesn't name
	(
		# ends by itself if the script it works for is killed, so the Kindle can sleep again
		while kill -0 "$AWAKE_FOR" 2>/dev/null; do
			lipc-set-prop -i com.lab126.powerd deferSuspend 10 2>/dev/null
			sleep 3
		done
		lipc-set-prop -i com.lab126.powerd preventScreenSaver "${AWAKE_WAS:-0}" 2>/dev/null
	) </dev/null >/dev/null 2>&1 &
	AWAKE_PID=$!
}
awake_off() {
	[ -n "$AWAKE_PID" ] && kill "$AWAKE_PID" 2>/dev/null && wait "$AWAKE_PID" 2>/dev/null
	AWAKE_PID=
	lipc-set-prop -i com.lab126.powerd preventScreenSaver "${AWAKE_WAS:-0}" 2>/dev/null
}
