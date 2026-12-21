#!/bin/sh
# on the phone: switch pipelines back and forth, then close with photos still in the queue
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus; A=tools/act.sh; S=$(date +%s)
tools/wake.sh; N=$(ls "$(xdg-user-dir PICTURES)/Camera-PPP"/*.jpg | wc -l); tools/run.sh; sleep 5; for i in 1 2 3; do $A flip; sleep 2; $A mode 0; sleep 2; $A flip; sleep 2; $A mode 1; sleep 2; done; $A shoot; sleep .7; $A shoot; sleep 1.5
timeout 8 grim /tmp/v-last.png; gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null; for i in $(seq 60); do pgrep -x camera-ppp >/dev/null || break; sleep 1; done; M=$(ls "$(xdg-user-dir PICTURES)/Camera-PPP"/*.jpg | wc -l); echo "closed after $i s, new photos: $((M - N)) of 2"; [ $((M - N)) = 2 ] || echo "FAIL: photos missing"
journalctl --user --since "@$S" --no-pager -o cat | grep -iE "shot:|refused|SEGV|failed|critical|assert" ; echo end
# the case that used to crash: camera released because the screen is dark, then a mode change and closing
tools/run.sh; sleep 4; gdbus call --session -d org.gnome.Mutter.DisplayConfig -o /org/gnome/Mutter/DisplayConfig -m org.freedesktop.DBus.Properties.Set org.gnome.Mutter.DisplayConfig PowerSaveMode '<int32 3>' >/dev/null 2>&1; sleep 4; $A mode 0; sleep 1; $A flip; sleep 1; $A mode 1; sleep 1; $A flip
gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null && echo "dark: closed cleanly"; tools/wake.sh; sleep 2; pgrep -x camera-ppp && echo "still running"
journalctl --user --since "@$S" --no-pager -o cat | grep -E "SEGV|Failed with"; tools/quit.sh
