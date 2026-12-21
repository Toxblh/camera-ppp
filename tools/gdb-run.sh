#!/bin/sh
# on the phone: run the app under gdb, switch to video, record, flip; backtrace in /tmp/gdb.log
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=wayland DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus DEBUGINFOD_URLS=; A=tools/act.sh
pkill -TERM -x camera-ppp; sleep 2; rm -f /tmp/gdb.log
gdb -batch -ex "set debuginfod enabled off" -ex "handle SIGPIPE nostop" -ex run -ex "bt 14" -ex "info registers x0 x1 x2 x8 x19 x20" -ex "x/6i $pc-16" -ex "x/10gx $x19" -ex "x/10gx $x0" ~/.local/bin/camera-ppp >/tmp/gdb.log 2>&1 &
sleep 20; $A mode 0; sleep 5; $A shoot; sleep 4; $A shoot; sleep 4; $A flip; sleep 4; $A mode 1; sleep 4; pkill -KILL -x gdb; pkill -KILL -x camera-ppp; true
