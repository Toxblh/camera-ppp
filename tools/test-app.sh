#!/bin/sh
# on the phone: BINARY through every mode, and the camera closed in the middle of a long shot. Prints what went wrong; closes the app
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0; A=tools/act.sh; D=$(xdg-user-dir PICTURES)/Camera-PPP; U=ppp-test-$(date +%s)
pgrep -x camera-ppp >/dev/null && { echo "the app is open"; exit 1; }; touch /tmp/ppp-t0; tools/wake.sh
systemd-run --user --quiet --collect -u $U -E WAYLAND_DISPLAY=wayland-0 -E GDK_BACKEND=wayland -E PPP_STARS=1 ${PPP_BRACKET:+-E PPP_BRACKET=1} -E G_MESSAGES_DEBUG=camera-ppp "${1:-$HOME/.local/bin/camera-ppp}"
alive() { pgrep -x camera-ppp >/dev/null && echo "ok: $1" || { echo "CRASHED: $1"; exit 1; }; }
sleep 7; $A mode 1; sleep 3; $A shoot; sleep 1; $A shoot; sleep 1; grim /tmp/ppp-photo.png; sleep 24; alive "two photos"
$A mode 2; sleep 2; $A shoot; sleep 22; alive "night"
$A mode 4; sleep 2; $A shoot; sleep 38; $A mode 0; sleep 9; alive "camera closed 38 s into the stars"; grim /tmp/ppp-video.png
$A mode 1; sleep 3; $A shoot; sleep 26; alive "photo after that"
journalctl --user -u $U --no-pager -o cat | grep -E "shot:|short frames|astro:|night:|viewfinder:|rror|CRIT|WARN" | grep -v orientation | cut -c1-190
echo "files: $(find "$D" -newer /tmp/ppp-t0 -name '*.jpg' | wc -l) of 5"; find "$D" -newer /tmp/ppp-t0 -name '*.jpg' | sort; tools/quit.sh; sleep 3; pgrep -x camera-ppp >/dev/null && echo "still open"; echo "END $(cat /sys/class/thermal/thermal_zone0/temp)"
