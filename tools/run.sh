#!/bin/sh
# on the phone: (re)start the app in the running phosh session; survives the SSH session
# log: journalctl --user _COMM=camera-ppp
export XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus
if pgrep -x camera-ppp >/dev/null; then # ask politely: photos in progress are finished first
	gdbus call --session -d ru.toxblh.CameraPPP -o /ru/toxblh/CameraPPP -m org.gtk.Actions.Activate quit '[]' '{}' >/dev/null
	for i in $(seq 40); do pgrep -x camera-ppp >/dev/null || break; sleep .5; done
fi
systemd-run --user --quiet --collect -u "camera-ppp-$(date +%s)" -E WAYLAND_DISPLAY=wayland-0 -E GDK_BACKEND=wayland -E G_MESSAGES_DEBUG=camera-ppp "$HOME/.local/bin/camera-ppp"
