#!/bin/sh
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=wayland DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus DEBUGINFOD_URLS=
Q() { gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null 2>&1; }
Q; sleep 3; timeout -s KILL 60 gdb -batch -ex "set debuginfod enabled off" -ex run -ex bt ~/.local/bin/camera-ppp > /tmp/gdb.log 2>&1 & sleep 22; Q; sleep 8; grep -E "^#|SIG" /tmp/gdb.log | cut -c1-200 | head -24
