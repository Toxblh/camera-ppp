#!/bin/sh
# on the phone: walk through both cameras, photo and video; screenshots in /tmp/v-*.png
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0; A=tools/act.sh; G() { timeout 8 grim /tmp/v-$1.png; }; rm -f /tmp/v-*.png
tools/run.sh; sleep 6; $A shoot; sleep .6; $A shoot; sleep .6; $A shoot; sleep 1; G busy
$A flip; sleep 4; G front; $A shoot; sleep 3; $A flip; sleep 1
$A mode 0; sleep 6; G video; $A shoot; sleep 10; G rec; $A shoot; sleep 4; G after; $A flip; sleep 4; G fvideo; $A flip; sleep 1; $A mode 1; sleep 30
journalctl --user _COMM=camera-ppp --since "-95 sec" --no-pager -o cat | grep -vi -e vulkan -e focus: | tail -40; ls -la "$(xdg-user-dir VIDEOS)/Camera-PPP"
tools/quit.sh
