#!/bin/sh
# deploy.sh [USER@PHONE]: copy the sources to the phone, build and install into ~/.local
set -e; cd "$(dirname "$0")"; P=${1:-${PPP_HOST:?set PPP_HOST=user@phone}}
rsync -a --exclude build-mac --exclude .git ./ "$P:git/camera-ppp/"
ssh -n "$P" 'cd ~/git/camera-ppp && { [ -d build ] || meson setup build --prefix="$HOME/.local" >/dev/null; } && ninja -C build 2>&1 | grep -E "error|warning: .*(unused|implicit)|FAILED|ninja:|\[[0-9]+/[0-9]+\] Linking" ; ninja -C build install >/dev/null && ls -la ~/.local/bin/camera-ppp'
