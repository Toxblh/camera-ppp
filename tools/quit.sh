#!/bin/sh
# on the phone: close the camera. Every test ends with this: an open viewfinder draws about 6 W.
export DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus
pgrep -x camera-ppp >/dev/null && gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null; true
