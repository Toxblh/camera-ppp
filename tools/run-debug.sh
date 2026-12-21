#!/bin/sh
# on the phone: run the app with GST_DEBUG=$1, record $2 seconds, keep the log in /tmp/gst.log
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus; A=tools/act.sh
gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null 2>&1; sleep 3
WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=wayland G_MESSAGES_DEBUG=camera-ppp GST_DEBUG=$1 GST_DEBUG_NO_COLOR=1 ~/.local/bin/camera-ppp >/tmp/gst.log 2>&1 &
sleep 6; $A mode 0; sleep 4; $A shoot; sleep "${2:-5}"; $A shoot; sleep 4; kill %1; true
tools/quit.sh
