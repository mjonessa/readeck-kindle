#!/bin/sh
# Print the tail of the last run's log on screen (fixed-cell, via eips)
i=2
for f in /tmp/readeck-kindle.log /tmp/readeck-kindle-sync.log; do
	[ -f "$f" ] || continue
	tail -n 8 "$f" | while IFS= read -r line; do
		eips 0 $i "$(printf '%s' "$line" | cut -c1-48)" >/dev/null 2>&1
		i=$((i + 1))
	done
	i=$((i + 9))
done
