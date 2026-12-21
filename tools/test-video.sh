#!/bin/sh
# on the phone: SECONDS of rear video, then print the log
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0; A=tools/act.sh
tools/wake.sh; tools/run.sh; sleep 5; $A mode 0; sleep 4; $A shoot; sleep "${1:-12}"; top -b -n1 -d2 | sed -n '7,11p' | cut -c1-90; $A shoot; sleep 4; $A mode 1
journalctl --user _COMM=camera-ppp --since "-40 sec" --no-pager -o cat | grep -E "video|record|isp" | tail
tools/quit.sh
