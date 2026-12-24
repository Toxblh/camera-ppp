#!/bin/sh
# build.sh: makes imx258.ko here for the running kernel, no root needed. ALT's headers lack two files that every module of 6.18
# is linked with; they come from kernel.org, into a copy of the headers made of links.
set -e; cd "$(dirname "$(readlink -f "$0")")"; V=$(uname -r); K=$(readlink -f "${1:-/lib/modules/$V/build}"); [ -d "$K" ] || K=/usr/src/linux-$V
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cp -rs "$K" "$T/k"
for f in module-common.c module.lds.S; do [ -e "$K/scripts/$f" ] || curl -sSf -o "$T/k/scripts/$f" "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/plain/scripts/$f?h=v${V%%-*}"; done
if [ ! -e "$K/scripts/module.lds" ]; then mkdir "$T/lds"; cp "$T/k/scripts/module.lds.S" "$T/lds/"; echo 'always-y := module.lds' > "$T/lds/Kbuild"; make -s -C "$T/k" M="$T/lds"; cp "$T/lds/module.lds" "$T/k/scripts/"; fi
make -s -C "$T/k" M="$PWD" modules; ls -l imx258.ko
