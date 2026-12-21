#!/bin/sh
# on the phone: switch pipelines back and forth, then close with photos still in the queue
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus; A=tools/act.sh; S=$(date +%s)
tools/run.sh; sleep 5; for i in 1 2 3; do $A flip; sleep 2; $A mode 0; sleep 2; $A flip; sleep 2; $A mode 1; sleep 2; done; $A shoot; sleep .7; $A shoot; sleep 1.5
timeout 8 grim /tmp/v-last.png; gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null; for i in $(seq 60); do pgrep -x camera-ppp >/dev/null || break; sleep 1; done; echo "closed after $i s"
journalctl --user --since "@$S" --no-pager -o cat | grep -iE "shot:|refused|SEGV|failed|critical|assert" ; echo end
