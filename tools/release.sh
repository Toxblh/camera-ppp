#!/bin/sh
# on the phone: build the release archive into dist/
set -e; cd "$(dirname "$0")/.."; V=$(sed -n "s/.*version: '\([0-9.]*\)', license.*/\1/p" meson.build); N=camera-ppp-$V; rm -rf build-release dist; meson setup build-release --prefix=/usr >/dev/null; ninja -C build-release >/dev/null; mkdir -p "dist/$N"
strip -o "dist/$N/camera-ppp" build-release/camera-ppp; cp data/ru.toxblh.CameraPPP.svg data/ru.toxblh.CameraPPP.metainfo.xml LICENSE README.md "dist/$N/"; cp data/ru.toxblh.CameraPPP.desktop "dist/$N/ru.toxblh.CameraPPP.desktop.in"
cat > "dist/$N/install.sh" <<'I'
#!/bin/sh
# install.sh [PREFIX]: default ~/.local
set -e; cd "$(dirname "$0")"; P=${1:-$HOME/.local}; A=ru.toxblh.CameraPPP
install -Dm755 camera-ppp "$P/bin/camera-ppp"; install -Dm644 $A.svg "$P/share/icons/hicolor/scalable/apps/$A.svg"; install -Dm644 $A.metainfo.xml "$P/share/metainfo/$A.metainfo.xml"
mkdir -p "$P/share/applications"; sed "s|@bindir@|$P/bin|" $A.desktop.in > "$P/share/applications/$A.desktop"
update-desktop-database "$P/share/applications" 2>/dev/null || true; gtk-update-icon-cache -f -t "$P/share/icons/hicolor" 2>/dev/null || true
echo "Installed to $P. Remove: rm $P/bin/camera-ppp $P/share/applications/$A.desktop $P/share/icons/hicolor/scalable/apps/$A.svg $P/share/metainfo/$A.metainfo.xml"
I
chmod +x "dist/$N/install.sh"; tar -C dist --owner=0 --group=0 -czf "dist/$N-aarch64.tar.gz" "$N"; (cd dist && sha256sum "$N-aarch64.tar.gz" | tee "$N-aarch64.tar.gz.sha256")
