#!/bin/sh
# Start the background-sync helper (scheduler.sh) when the Kindle boots, while background sync is on.
#   bootjob.sh install   - add /etc/upstart/readeck-sync.conf (Device -> Background sync: Nightly / 6 h)
#   bootjob.sh remove    - take it away again (Background sync: Off)
#   bootjob.sh status    - prints "installed" or "absent"
# /etc is on the read-only root filesystem, so this remounts it read-write for the one file
# (mntroot rw / ro, as other Kindle hacks do) and puts it back read-only straight after.
# The job only starts the helper when the extension is still there and data/schedule isn't "off",
# so a leftover job after deleting the extension does nothing.
BASE="$(cd "$(dirname "$0")/.." && pwd)"
JOB=/etc/upstart/readeck-sync.conf
[ -n "$RK_BOOTJOB" ] && JOB="$RK_BOOTJOB" # tests

job() {
	cat <<EOF
# Readeck for Kindle: background sync helper (added by Device -> Background sync; Off removes it)
# the helper is the job's main process: upstart kills what a finished task leaves behind
start on started lab126_gui
script
	[ -x "$BASE/bin/scheduler.sh" ] || exit 0
	[ -f "$BASE/data/schedule" ] && ! grep -q off "$BASE/data/schedule" || exit 0
	exec "$BASE/bin/scheduler.sh" </dev/null >/dev/null 2>&1
end script
EOF
}

rootfs_rw() { [ -n "$RK_BOOTJOB" ] || mntroot rw >/dev/null 2>&1; }
rootfs_ro() { [ -n "$RK_BOOTJOB" ] || mntroot ro >/dev/null 2>&1; }

case "$1" in
	install)
		T=/tmp/readeck-sync.conf.$$
		job >"$T"
		if [ -f "$JOB" ] && cmp -s "$T" "$JOB"; then rm -f "$T"; exit 0; fi
		rootfs_rw
		cp "$T" "$JOB" && chmod 644 "$JOB"
		rc=$?
		rootfs_ro
		rm -f "$T"
		exit $rc ;;
	remove)
		[ -f "$JOB" ] || exit 0
		rootfs_rw
		rm -f "$JOB"
		rc=$?
		rootfs_ro
		exit $rc ;;
	status)
		[ -f "$JOB" ] && echo installed || echo absent ;;
	*)
		echo "usage: $0 install|remove|status" >&2
		exit 2 ;;
esac
