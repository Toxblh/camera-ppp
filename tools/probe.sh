#!/bin/sh
cd "$(dirname "$0")/.."; export XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0; rm -f /tmp/ppp-rows; touch /tmp/ppp-rows; tools/wake.sh; tools/run.sh; sleep 16; mv /tmp/ppp-rows /tmp/ppp-rows.done; timeout 8 grim /tmp/v-probe.png
tools/quit.sh
