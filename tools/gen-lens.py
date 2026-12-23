#!/usr/bin/env python3
"""gen-lens.py imx258*.xml: rear lens shading out of the tuning file in the phone's factory Android (vendor/etc/camera/rkisp1),
written to tools/lens.npz for gen-calib.py. The older public file of the same name, which libcamera has too, straightens a
fall-off of 1.2 at the side of the frame; the real one is 2.4. Measured on a hand-held burst (one point of the scene seen at two places of
the frame): the factory table "70" times 1.03 +- .04 in the green, 1.06 +- .06 in red against green, but blue against green only .33 +- .03."""
import numpy as np, os, re, sys, xml.etree.ElementTree as T
num = lambda e: np.array([float(x) for x in re.findall(r'[\d.]+', e.text)]) / 1024
o = {}
for c in T.parse(sys.argv[1]).getroot().find('sensor/LSC'):
    n = c[0].text.strip()
    for key, want in (('warm', '4208x3120_A_70'), ('day', '4208x3120_D65_70')):
        if n == want:
            r, gr, gb, b = [num(c.find('LSC_SAMPLES_' + k)) for k in ('red', 'greenR', 'greenB', 'blue')]; g = (gr + gb) / 2
            o[key] = np.stack([r, g, g * (b / g) ** .33])
np.savez(os.path.dirname(os.path.abspath(__file__)) + '/lens.npz', **o); print({k: (v.min().round(3), v.max().round(3)) for k, v in o.items()})
