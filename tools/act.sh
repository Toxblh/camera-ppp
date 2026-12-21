#!/bin/sh
# on the phone: act.sh NAME [VARIANT]: trigger a window action of the running app
export DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus
gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP/window/1 -m org.gtk.Actions.Activate "$1" "[${2:+<$2>}]" "{}" >/dev/null
