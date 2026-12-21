#!/usr/bin/env python3
"""Measure what tools/astro-sim wrote against its truth: astro-measure.py PREFIX FRAMES run [run...]
Star signal to noise by magnitude and the magnitude at which it falls to 5, star width and colour, sharpness of the
bar target on the ground, what is left of hot pixels, the satellite and the plane, and how flat the sky is."""
import numpy as np, sys, cv2
from scipy import ndimage, optimize
P = sys.argv[1]; FR = int(sys.argv[2]); runs = sys.argv[3:]
g = cv2.imread(P + '-ground.pgm', -1); H, W = g.shape
S = np.loadtxt(P + '-stars.txt'); T = [l.split() for l in open(P + '-truth.txt')]
house = [list(map(int, t[1:5])) for t in T if t[0] == 'house'][0]; hot = np.array([[float(v) for v in t[1:5]] for t in T if t[0] == 'hot'])
sat = [t for t in T if t[0] == 'satellite'][0]; pl = [t for t in T if t[0] == 'plane'][0]
F, OM, AX, K1, EXPO = 3250., 7.2921e-5, np.array([.05, -.12, .99] if __import__('os').environ.get('POLE') else [.30, -.80, .52]), float(__import__('os').environ.get('K1', -.04)), .717
def at_time(x, y, t):
    """where the star that was at x,y in frame 0 (t = EXPO/2) is at time t"""
    def unproj(x, y):
        dx, dy = (x - (W - 1) / 2) / F, (y - (H - 1) / 2) / F; ux, uy = dx.copy(), dy.copy()
        for _ in range(8): s = 1 + K1 * (ux * ux + uy * uy); ux, uy = dx / s, dy / s
        return np.stack([ux, uy, np.ones_like(ux)])
    k = AX / np.linalg.norm(AX); th = OM * (t - EXPO / 2); Kx = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]]); R = np.eye(3) + np.sin(th) * Kx + (1 - np.cos(th)) * Kx @ Kx
    r = R @ unproj(x, y); ux, uy = r[0] / r[2], r[1] / r[2]; s = 1 + K1 * (ux * ux + uy * uy); return ux * s * F + (W - 1) / 2, uy * s * F + (H - 1) / 2
far = cv2.erode((g == 0).astype('u1'), np.ones((121, 121), 'u1')) > 0   # sky, 60 px away from any ground
sx, sy, mag = S[:, 0], S[:, 1], S[:, 2]; inside = (sx > 40) & (sy > 40) & (sx < W - 40) & (sy < H - 40); ok = np.zeros(len(S), bool); ok[inside] = far[sy[inside].astype(int), sx[inside].astype(int)]
# stars with no brighter or similar neighbour within 14 px
order = np.argsort(mag); grid = {}; lone = np.ones(len(S), bool)
for i in order:
    if not inside[i]: continue
    cx, cy = int(sx[i] // 14), int(sy[i] // 14)
    for a in (-1, 0, 1):
        for b in (-1, 0, 1):
            for j in grid.get((cx + a, cy + b), ()):
                if abs(sx[j] - sx[i]) < 14 and abs(sy[j] - sy[i]) < 14 and mag[j] < mag[i] + 2.5: lone[i] = False
    grid.setdefault((cx, cy), []).append(i)
starmap = np.zeros((H, W), bool); b = inside & (mag < 9.0); starmap[sy[b].astype(int), sx[b].astype(int)] = True
yy, xx = np.mgrid[-10:11, -10:11]; rr = np.hypot(xx, yy); AP = rr <= 2.5; AN = (rr >= 6) & (rr <= 9.5)
def photo(img, x, y):
    ix, iy = np.rint(x).astype(int), np.rint(y).astype(int); out = np.zeros(len(x)); 
    for k in range(len(x)):
        c = img[iy[k] - 10:iy[k] + 11, ix[k] - 10:ix[k] + 11]
        d = np.hypot(xx - (x[k] - ix[k]), yy - (y[k] - iy[k])); out[k] = (c[d <= 2.5] - np.median(c[AN])).sum() * AP.sum() / max((d <= 2.5).sum(), 1)
    return out
def gfit(c):
    n = c.shape[0]; y, x = np.mgrid[0:n, 0:n]
    def f(p): return (p[0] * np.exp(-(((x - p[1]) * np.cos(p[5]) + (y - p[2]) * np.sin(p[5])) ** 2 / (2 * p[3] ** 2) + (-(x - p[1]) * np.sin(p[5]) + (y - p[2]) * np.cos(p[5])) ** 2 / (2 * p[4] ** 2))) + p[6] - c).ravel()
    try: r = optimize.least_squares(f, [c.max() - np.median(c), n // 2, n // 2, 1.2, 1.2, 0, np.median(c)]); a, b = abs(r.x[3]), abs(r.x[4]); return 2.3548 * np.sqrt(a * b), 1 - min(a, b) / max(a, b)
    except Exception: return np.nan, np.nan
rng = np.random.default_rng(1)
for run in runs:
    lin = np.fromfile(P + '-' + run + '.lin', 'f4').reshape(H, W, 3); G = lin[:, :, 1]; n = 1 if run == 'single' else FR
    print('== %s (%d frames)' % (run, n))
    # where the stars are in this picture: the first frame for the tracked sky and one frame, the middle of the trail for the plain sum
    px, py = (sx, sy) if run != 'plain' else at_time(sx, sy, (FR - 1) * .7171 / 2 + EXPO / 2)
    # noise of an aperture on empty sky
    near = ndimage.binary_dilation(starmap, iterations=12) if run != 'plain' else ndimage.binary_dilation(starmap, iterations=12 + int(FR * .16))
    cand = np.argwhere(far & ~near); cand = cand[rng.choice(len(cand), 6000, replace=False)]; cand = cand[(cand[:, 0] > 12) & (cand[:, 1] > 12) & (cand[:, 0] < H - 12) & (cand[:, 1] < W - 12)]
    e = photo(G, cand[:, 1].astype(float), cand[:, 0].astype(float)); sig_ap = 1.4826 * np.median(np.abs(e - np.median(e))); pix = 1.4826 * np.median(np.abs(G[far & ~near][::97] - np.median(G[far & ~near][::97])))
    sel = ok & lone & (px > 14) & (py > 14) & (px < W - 14) & (py < H - 14); sel[sel] = far[py[sel].astype(int), px[sel].astype(int)]
    f = photo(G, px[sel], py[sel]); snr = f / sig_ap; m = mag[sel]; line = []
    for lo in np.arange(3, 9.5, .5):
        q = (m >= lo) & (m < lo + .5)
        if q.sum() >= 3: line.append((lo + .25, np.median(snr[q]), q.sum()))
    line = np.array(line); print('  aperture noise %.3f DN, pixel noise %.3f DN' % (sig_ap, pix)); print('  mag:snr', ' '.join('%.1f:%.1f' % (a, b) for a, b, c in line))
    good = line[line[:, 1] > 1]; lim = np.interp(np.log10(5), np.log10(good[::-1, 1]), good[::-1, 0]) if len(good) > 1 and good[:, 1].max() > 5 > good[:, 1].min() else np.nan
    print('  magnitude at SNR 5: %.2f   stars above SNR 5: %d of %d measured' % (lim, (snr > 5).sum(), len(snr)))
    # width and colour of clear, unsaturated stars
    br = sel & (mag > 2.5) & (mag < (4.5 if n == 1 else 6.0)); w = []; col = []
    r2 = ((px - W / 2) ** 2 + (py - H / 2) ** 2) / ((W / 2) ** 2 + (H / 2) ** 2)
    for k in np.nonzero(br)[0][:400]:
        ix, iy = int(round(px[k])), int(round(py[k])); c = G[iy - 7:iy + 8, ix - 7:ix + 8]
        if run == 'plain': c = G[iy - 20:iy + 21, ix - 20:ix + 21]
        fw, el = gfit(c); w.append((r2[k], fw, el))
        ap = [(lin[iy - 4:iy + 5, ix - 4:ix + 5, ch] - np.median(lin[iy - 9:iy + 10, ix - 9:ix + 10, ch][AN[1:-1, 1:-1]])).sum() for ch in range(3)]
        if ap[1] > 0: col.append((ap[0] / ap[1] / (S[k, 3] / .59035), ap[2] / ap[1] / (S[k, 4] / .70155)))
    w = np.array(w); col = np.array(col)
    if len(w) > 4:
        c0, c1 = w[:, 0] < .3, w[:, 0] > .6
        print('  star FWHM px: centre %.2f, corners %.2f; elongation %.2f (%d stars); truth 2.4 to 3.2' % (np.nanmedian(w[c0, 1]), np.nanmedian(w[c1, 1]), np.nanmedian(w[:, 2]), len(w)))
        print('  star colour against truth: r/g x%.3f +-%.3f, b/g x%.3f +-%.3f' % (np.median(col[:, 0]), 1.4826 * np.median(np.abs(col[:, 0] - np.median(col[:, 0]))), np.median(col[:, 1]), 1.4826 * np.median(np.abs(col[:, 1] - np.median(col[:, 1])))))
    # bars on the house: amplitude of the fundamental against the square wave that was drawn (0.6 * 4/pi of the mean)
    x0, y0, x1, y1 = house; ym = (y0 + y1) // 2; res = []
    for z, per in enumerate((8, 6, 4)):
        a, b = x0 + (x1 - x0) * z // 4 + 12, x0 + (x1 - x0) * (z + 1) // 4 - 12; blk = G[y0 + 12:ym - 12, a:b]; ys, xs = np.mgrid[y0 + 12:ym - 12, a:b]; u = xs + .08 * ys
        amp = abs((blk * np.exp(-2j * np.pi * u / per)).mean()) * 2 / blk.mean(); res.append(amp / (.6 * 4 / np.pi))
    flat = G[ym + 20:y1 - 20, x0 + 20:x0 + (x1 - x0) // 2]; print('  ground: bar contrast at 8, 6, 4 px: %.2f %.2f %.2f of the truth; noise on the wall %.1f %% of its level' % (*res, 100 * flat.std() / flat.mean()))
    # what stands out of the empty sky by more than 5 sigma, by its cause
    bgd = ndimage.median_filter(G[::4, ::4], 9); bgf = cv2.resize(bgd, (W, H), interpolation=cv2.INTER_LINEAR); brightmap = np.zeros((H, W), bool); bb = inside & (mag < 5); brightmap[sy[bb].astype(int), sx[bb].astype(int)] = True
    d = (G - bgf)[:H // 128 * 128, :W // 128 * 128].reshape(H // 128, 128, W // 128, 128)[:, ::3, :, ::3]; sdm = 1.4826 * np.median(np.abs(d), axis=(1, 3)); sdl = cv2.resize(sdm.astype('f4'), (W, H), interpolation=cv2.INTER_LINEAR)   # the lens correction lifts the noise towards the corners
    out = (G - bgf > 5 * sdl) & far & ~cv2.dilate(starmap.astype('u1'), np.ones((13, 13), 'u1')).astype(bool) & ~cv2.dilate(brightmap.astype('u1'), np.ones((41, 41), 'u1')).astype(bool)
    oy, ox = np.nonzero(out); cause = np.zeros(len(oy), int)
    hs = hot[(hot[:, 0] < W) & (hot[:, 1] < H)]; hm = np.zeros((H, W), bool); hm[hs[:, 1].astype(int), hs[:, 0].astype(int)] = True; hm = ndimage.binary_dilation(hm, iterations=3 + int(FR * .16)); cause[hm[oy, ox]] = 1
    def near_line(t):
        x0, y0, vx, vy, t0, dur = float(t[1]), float(t[2]), float(t[3]), float(t[4]), float(t[6]), float(t[8]); L = np.hypot(vx, vy) * (dur + 1); dx, dy = vx / np.hypot(vx, vy), vy / np.hypot(vx, vy)
        a = (ox - x0) * dx + (oy - y0) * dy; d = abs(-(ox - x0) * dy + (oy - y0) * dx); return (a > -20) & (a < L + 20) & (d < 14 + FR * .17)
    cause[near_line(sat) & (cause == 0)] = 2; cause[near_line(pl) & (cause == 0)] = 3
    print('  pixels 5 sigma above the empty sky: %d by hot pixels, %d by the satellite, %d by the plane, %d other (of %.1f M)' % ((cause == 1).sum(), (cause == 2).sum(), (cause == 3).sum(), (cause == 0).sum(), (far & ~near).sum() / 1e6))
    # flatness of the sky: spread of its level over 128 px cells, against the mean level
    cells = []; 
    for cy in range(0, H - 128, 128):
        for cx in range(0, W - 128, 128):
            if far[cy:cy + 128:16, cx:cx + 128:16].all(): cells.append(np.median(G[cy:cy + 128:2, cx:cx + 128:2]))
    cells = np.array(cells); print('  sky level %.3f DN, spread over the sky %.3f DN (%.0f %%)' % (np.median(cells), cells.std(), 100 * cells.std() / abs(np.median(cells))))
    gh = hot[(hot[:, 0] > 3) & (hot[:, 1] > 3) & (hot[:, 0] < W - 3) & (hot[:, 1] < H - 3)]; gh = gh[g[gh[:, 1].astype(int), gh[:, 0].astype(int)] == 1]
    ex = np.array([G[int(y), int(x)] - np.median(G[int(y) - 3:int(y) + 4, int(x) - 3:int(x) + 4]) for x, y, r, l in gh]); gn = 1.4826 * np.median(np.abs(ex - np.median(ex)))
    gm = cv2.erode(g, np.ones((41, 41), 'u1')) > 0; gm[house[1] - 30:house[3] + 30, house[0] - 30:house[2] + 30] = False; yy2, xx2 = np.mgrid[0:H, 0:W]; dc = np.hypot(W - xx2, H - yy2)
    print('  ground level by distance from the glowing corner: %.3f DN within 150 px, %.3f at 300..500, %.3f beyond 1500' % (np.median(G[gm & (dc < 150)]), np.median(G[gm & (dc > 300) & (dc < 500)]), np.median(G[gm & (dc > 1500)])))
    print('  hot pixels on the ground: %d of %d still stand out by 5 sigma' % ((ex > 5 * max(gn, pix * .5)).sum(), len(gh)))
