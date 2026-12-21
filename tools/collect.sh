#!/bin/sh
# on the computer: run tools/test-all.sh on the phone and make build-mac/ui.jpg from its screenshots
cd "$(dirname "$0")/.."; P=${PPP_HOST:?set PPP_HOST=user@phone}
ssh -n $P 'export XDG_RUNTIME_DIR=/run/user/$(id -u); rm -f /tmp/test-all.log; systemctl --user stop ppp-test 2>/dev/null; systemd-run --user --quiet --collect -u ppp-test -p StandardOutput=file:/tmp/test-all.log -p StandardError=file:/tmp/test-all.log ~/git/camera-ppp/tools/test-all.sh'
sleep "${1:-88}"; ssh -n $P 'cat /tmp/test-all.log'; scp -q "$P:/tmp/v-*.png" build-mac/
../ppp-camera-lab/.venv/bin/python - <<'P'
import cv2,numpy as np
o=[]
for n in ('busy','front','video','rec','after','fvideo'):
    i=cv2.imread(f'build-mac/v-{n}.png')
    if i is None: print('missing',n); i=np.zeros((720,1440,3),'u1')
    s=700/max(i.shape[:2]); o.append(cv2.resize(i,None,fx=s,fy=s,interpolation=cv2.INTER_AREA))
h=max(i.shape[0] for i in o); o=[cv2.copyMakeBorder(i,0,h-i.shape[0],0,700-i.shape[1],cv2.BORDER_CONSTANT) for i in o]; cv2.imwrite('build-mac/ui.jpg',np.vstack([np.hstack(o[k:k+2]) for k in (0,2,4)]))
P
