#!/usr/bin/env python3
"""enc-keys.py SOURCE.mp4 GROUP FILE.h264...: what the encoder did to frames (tools/enc-bench.c): PSNR, and in the flattest third of
the picture how much grain is left in the frames that begin a group of so many, three frames later and at the group's end"""
import os, subprocess, sys, numpy as np
W, H = 1920, 1080
def read(f):
    p = subprocess.run(['ffmpeg', '-v', 'error', '-noautorotate', '-i', f, '-map', '0:v', '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'gray', '-'], capture_output=True).stdout
    return np.frombuffer(p, np.uint8).reshape(-1, H, W)[:, :1072].astype(np.float32)
def grain(a): return a.reshape(134, 8, 240, 8).std((1, 3))
s, g = read(sys.argv[1]), int(sys.argv[2]); S = [grain(x) for x in s]; flat = [q < np.percentile(q, 30) for q in S]; print('source: grain %.3f' % np.mean([q[f].mean() for q, f in zip(S, flat)]))
for f in sys.argv[3:]:
    d = read(f); n = len(d); k = np.arange(n) % g; r = np.array([grain(x)[m].mean() for x, m in zip(d, flat)]); r[0] = np.nan
    print('%-24s %6.2f Mbit/s  Y %.2f dB  grain: first %.3f, fourth %.3f, last third %.3f' % (os.path.basename(f), os.path.getsize(f) * 240 / n / 1e6, 10 * np.log10(65025 / ((d[1:] - s[1:n]) ** 2).mean()), np.nanmean(r[k == 0]), r[k == 3].mean(), r[k > g * 2 // 3].mean()))
