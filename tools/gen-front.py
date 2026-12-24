#!/usr/bin/env python3
"""Lens and daylight colours of the front camera out of the phone's factory tuning (camera/rkisp1/ov8858_CameraKing_Largan-9569A2.xml in the vendor
partition of the Android image, 2021-12): gen-front.py FILE.xml writes tools/front-lens.npz for gen-calib.py.
The lens takes more red from the sides the warmer the light is: 24 % in lamp light, 14 % in the light of a window. Measured on a grey wall and a
white curtain: the factory's D50 table fits by day, the map in the camera module (no red at all) does not. Blue goes as green does there, so the file's is left out.
By lamp light the public table (ov8858.yaml) with the correction of fit-front.py keeps the wall more even than the factory's, so only the brightness is new.
The correction ends at r2 = .55, there was nothing to fit it to further out."""
import numpy as np, re, sys, os, yaml, xml.etree.ElementTree as ET
num = lambda e: np.array([float(v) for v in re.findall(r'-?[\d.]+(?:[eE][-+]?\d+)?', e.text)]); t = {}; m = {}
for e in ET.parse(sys.argv[1]).getroot().iter():
    k = {c.tag: c for c in e}
    if 'LSC_SAMPLES_red' in k:
        g = (num(k['LSC_SAMPLES_greenR']) + num(k['LSC_SAMPLES_greenB'])) / 2048; t[k['name'].text.strip()] = np.stack([num(k['LSC_SAMPLES_red']) / 1024, g, g])
    if 'manualccMatrix' in k: m.setdefault(k['name'].text.strip(), num(k['manualccMatrix']))
D = os.path.dirname(os.path.abspath(__file__)); a = [q for q in yaml.safe_load(open(D + '/ov8858.yaml'))['algorithms'] if 'LensShadingCorrection' in q][0]['LensShadingCorrection']['sets']
a = min(a, key=lambda q: abs(q['ct'] - 2856)); c = np.load(D + '/front.npz')['shade']; y, x = np.mgrid[-1:1:17j, -1:1:17j]; r = np.minimum((x * x * 3232**2 + y * y * 2432**2) / (3232**2 + 2432**2), .55).ravel()
warm = t['3264x2448_A_100']; g = (np.array(a['gr']) + a['gb']) / 2; warm[0] = warm[1] * a['r'] / g * np.exp(c[0] * r + c[1] * r * r); warm[2] = warm[1] * a['b'] / g * np.exp(c[2] * r + c[3] * r * r)
# What a white wall in lamp light still showed in two shots from the hand (.45 % rms either way): red and blue 1 to 3 % too strong around the middle, a violet
# ring. By distance from the middle, its slope from side to side left to the lamps.
at = np.arange(7) * .15; r = np.hypot(x * 3232, y * 2432).ravel() / np.hypot(3232, 2432); ring = [[0, -.46, .2, 1.46, .71, 1.37, 1.53], [0, 1.38, 2.89, 2.99, 1.61, 1.24, 1.46]]
for k in 0, 1: warm[2 * k] *= np.exp(np.mean(ring[k]) / 100 - np.interp(r, at, ring[k]) / 100)
np.savez(D + '/front-lens.npz', warm=warm, day=t['3264x2448_D50_100'], matrix=m['D65'])
