#!/bin/sh
# on the phone: one photo at 1x, 2x and 4x, a look at the video viewfinder, close
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0; A=tools/act.sh; P="$(xdg-user-dir PICTURES)/Camera-PPP"; N=$(ls "$P"/*.jpg | wc -l)
timeout -s INT 6 cam -c2 -s role=viewfinder,width=1048,height=780,pixelformat=NV12 -C90 2>&1 | grep fps | tail -1
tools/wake.sh; tools/run.sh; sleep 7; $A mode 1; sleep 1; timeout 8 grim /tmp/z-photo.png; $A shoot; sleep 2; $A zoom 2.0; sleep 2; $A shoot; sleep 2; $A zoom 4.0; sleep 2; $A shoot; sleep 2; $A zoom 1.0; $A mode 0; sleep 5; timeout 8 grim /tmp/z-video.png; $A mode 1; sleep 1
tools/quit.sh; for i in $(seq 60); do pgrep -x camera-ppp >/dev/null || break; sleep 1; done; echo "new photos $(($(ls "$P"/*.jpg | wc -l) - N)) of 3"; ls -t "$P"/*.jpg | head -3; journalctl --user _COMM=camera-ppp --since "-100 sec" --no-pager -o cat | grep -E "shot|SEGV|camera:"
