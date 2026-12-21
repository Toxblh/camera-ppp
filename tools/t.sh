#!/bin/sh
# tools/t.sh: rebuild the offline tester and render the recorded bursts
cd "$(dirname "$0")/.."; L=../ppp-camera-lab
clang -O3 -ffast-math -std=gnu11 -w -o build-mac/develop tools/develop.c src/process.c -lm || exit 1
build-mac/develop 4 build-mac/s8.ppm $L/data/s2/00-0[0-7].raw; build-mac/develop 4 build-mac/m8.ppm $L/data/moved/00-0[4-9].raw $L/data/moved/00-1[2-3].raw; build-mac/develop 4 build-mac/m24.ppm $L/data/moved/00-*.raw
$L/.venv/bin/python tools/zoom.py build-mac/z.png build-mac/s8.ppm $L/out/stack.png build-mac/m8.ppm
