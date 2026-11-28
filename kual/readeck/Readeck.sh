#!/bin/sh
# Name: Readeck
# Author: Readeck for Kindle
# Icon: /mnt/us/extensions/readeck/icon.png
# DontUseFBInk
#
# Library shortcut (a scriptlet: the jailbreak hotfix lists .sh files in /mnt/us/documents as books
# and runs them when tapped). KUAL -> Readeck -> Add to library copies this file there.
# DontUseFBInk: otherwise the hotfix prints our output over the app's screen.
exec /bin/sh /mnt/us/extensions/readeck/bin/readeck.sh
