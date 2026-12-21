#!/bin/sh
# on the computer: record on the phone, fetch the film, check it
cd "$(dirname "$0")/.."; P=${PPP_HOST:?set PPP_HOST=user@phone}
ssh -n $P "export XDG_RUNTIME_DIR=/run/user/\$(id -u); rm -f /tmp/tv.log; rm -f /tmp/last.mark; touch /tmp/last.mark; systemd-run --user --quiet --collect --wait -u ppp-test-\$(date +%s) -p StandardOutput=file:/tmp/tv.log -p StandardError=file:/tmp/tv.log ~/git/camera-ppp/tools/test-video.sh ${1:-12}; cat /tmp/tv.log"
rm -rf build-mac/v; mkdir -p build-mac/v; F=$(ssh -n $P 'find ~/Видео/Camera-PPP -name "*.mp4" -newer /tmp/last.mark'); scp -q "$P:$F" build-mac/v/last.mp4; ls -la build-mac/v/last.mp4; python3 tools/fps.py build-mac/v/last.mp4
ffmpeg -v error -y -ss 5 -i build-mac/v/last.mp4 -frames:v 1 build-mac/v.png; sips -Z 1300 build-mac/v.png >/dev/null; ffmpeg -hide_banner -i build-mac/v/last.mp4 -af volumedetect -vn -f null - 2>&1 | grep mean_volume
