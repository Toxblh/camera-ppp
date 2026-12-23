"""gyro-fit.py GYRO.TXT (tools/gyro.c): how the turning of the phone maps to the movement of the picture, and the time between them."""
import sys, numpy as np
L = [l.split() for l in open(sys.argv[1])]
f = np.array([[float(x) for x in l[1:]] for l in L if l[0] == 'f']); g = np.array([[float(x) for x in l[1:]] for l in L if l[0] == 'g'])
b = [float(l[1]) for l in L if l[0] == 'b'][0]; t0 = g[0, 0]; tg = (g[:, 0] - t0) / 1e9; tf = (f[:, 0] * 1e3 + b - t0) / 1e9
def fit(lag, ok=None):
    a = np.stack([np.interp(tf - lag, tg, g[:, k]) for k in (1, 2, 3)], 1); d = np.diff(a, axis=0); dt = np.diff(tf); y = f[1:, 2:5]
    good = (tf[:-1] - lag > tg[0]) & (tf[1:] - lag < tg[-1]) & (dt < .05) & (np.abs(y).sum(1) > 0) if ok is None else ok
    X = np.c_[d, dt]; keep = good
    for _ in range(6):
        c, *_ = np.linalg.lstsq(X[keep], y[keep], rcond=None); r = y - X @ c; s = 1.48 * np.median(np.abs(r[keep]), 0) + 1e-6; keep = good & (np.abs(r) < 4 * s).all(1)
    return c, r, keep, good
lags = np.arange(-.03, .08, .001); q = [np.median(np.abs(fit(l)[1][:, :2][fit(l)[3]])) for l in lags]; lag = lags[int(np.argmin(q))]
c, r, keep, good = fit(lag); y = f[1:, 2:5]
print(f'{len(f)} frames, {good.sum()} fit for use, {keep.sum()} agree; exposure {np.median(f[:,1])/1e3:.0f} ms; best lag {lag*1e3:.0f} ms (frame stamp minus gyro)')
print('picture x, y, roll by turning round x, y, z, and drift per second:'); print(np.array2string(c.T, precision=4, suppress_small=True))
print('movement a frame, rms', np.sqrt((y[good]**2).mean(0)).round(4), ' left after the gyroscope, middle', np.median(np.abs(r[good]), 0).round(4), ' largest', np.abs(y[good]).max(0).round(3))
print('median error by lag:', ' '.join(f'{l*1e3:.0f}:{v:.2f}' for l, v in list(zip(lags, q))[::6]))
