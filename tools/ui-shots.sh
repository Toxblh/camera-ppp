#!/bin/sh
# on the computer: ui-shots.sh [OUT]: build the interface around a camera that is not there (tools/ui-fake.c) and save
# (PPP_UI_PICTURE=FILE.ppm: with that picture in place of the drawn scene) pictures of it standing and lying, 360x720 logical. Needs valac, GTK 4, libadwaita, libepoxy; nothing of the engine.
set -e; cd "$(dirname "$0")/.."; B=build-ui; O=$(mkdir -p "${1:-$B/shots}" && cd "${1:-$B/shots}" && pwd); mkdir -p $B
glib-compile-resources --sourcedir=data --generate-source --target=$B/res.c data/camera-ppp.gresource.xml
# the phone draws with GLES, a desktop may only have GL
sed 's/allowed_apis = Gdk.GLAPI.GLES/allowed_apis = Gdk.GLAPI.GL | Gdk.GLAPI.GLES/' src/viewfinder.vala > $B/viewfinder.vala
valac -q --pkg gtk4 --pkg libadwaita-1 --pkg gdk-pixbuf-2.0 $(pkg-config --cflags --libs epoxy | sed "s/[^ ]*/-X &/g") -X -Isrc -X -lm -X -w -o $B/ui \
	tools/ui-fake.vala src/window.vala $B/viewfinder.vala src/dial.vala src/settings.vala src/ppp.vapi tools/ui-fake.c $B/res.c 2>&1 | grep -v "deprecated\|~\||" || true
export XDG_CONFIG_HOME="$PWD/$B/config" PPP_UI_OUT="$O"; rm -rf "$XDG_CONFIG_HOME"
STEPS="+600 @photo zoom=1.7 +300 @chip ruler=1 +200 @ruler ruler=0 zoom=4.0 lock-at=0.35,0.4 +3600 @held unlock zoom=1.0 ev=-0.7 ruler=2 +200 @bright ruler=0 ev=0.0 grid timer=1 details +300 @quick grid timer=0 details mode=2 +400 @night-chosen shoot +2600 @night-exposing mode=1 +4500 mode=0 +900 @video shoot +2300 @recording shoot +300 mode=1 +600 turn=270 zoom=2.0 ruler=1 timer=2 +300 @sideways turn=0 ruler=0 timer=0 settings +900 @settings"
for S in 360x720 411x823; do PPP_UI_SIZE=$S PPP_UI=$(echo "$STEPS" | sed "s/@/@p${S%x*}-/g") $B/ui; done
STEPS=$(echo "$STEPS" | sed 's/ turn=270 zoom=2.0 ruler=1 timer=2 +300 @sideways turn=0 ruler=0 timer=0//')
for S in 720x360 823x411; do PPP_UI_SIZE=$S PPP_UI=$(echo "$STEPS" | sed "s/@/@l${S%x*}-/g") $B/ui; done
rmdir "$HOME/Pictures/Camera-PPP" "$HOME/Movies/Camera-PPP" "$HOME/Videos/Camera-PPP" 2>/dev/null || true # made empty by the shutter
