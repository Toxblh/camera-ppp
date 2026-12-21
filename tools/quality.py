#!/usr/bin/env python3
"""Offline rear-camera regression tests. Run from the repository root.

python tools/quality.py --wiener --check
python tools/quality.py --display ../ppp-camera-lab/data --skip-synth --repeat 7 --check
python tools/quality.py --real ../ppp-camera-lab/data --dark ../camera-ppp/build-mac/dark/dark-imx258 --repeat 7

Synthetic options --rolling, --dim, --isoluma, --zoom and --frames vary
row-dependent motion, light level, colour-only motion, zoom and burst size.
PSNR and 11x11 Gaussian SSIM use peaks of 239 DN and 255 display codes.
Ghost is RGB MAE over the swept object mask. Green cross-power ratios
cover .04-.12, .12-.24 and .24-.40 cycles/pixel. Shadow is the spread
of channel means on a neutral patch in DN. Below220 excludes bright RGB
pixels. Highlights reports MAE in the white disc (zero if absent).

Lab edge transfer compares directional contrast on the strongest 5% of
synthetic edges with the clean render. In --display, --check enforces
the original a*/b* noise and allows up to 10% higher L* noise. It also
checks for new violet pixels in the socket crops and increased magnitude
of the mean a*/b* vector below L*=15 in hand10. Only the original engine
gets hand10 truncated to bytes, since it has no native 10-bit mode.
Fine L p95 is the 95th percentile over 90x90 blocks of the standard deviation
of L minus a Gaussian of sigma 1.5: mostly the steepness of strong edges.
Mosaic L is the grain left at the frequencies of the colour mosaic. Halo
is the overshoot of an isolated step beyond its own plateaus, in L.
The compact synthetic build changes dimensions only. Fix the reference to frame
zero for comparisons, use normal reference selection for full-size timings.
No images are written. The baseline is compiled from git, never checked out.
"""
import argparse
import ctypes as ct
from pathlib import Path
import subprocess
import tempfile
import cv2
import numpy as np

BASE = '1dd5025765f39258f449aea412b74d38b0b49cb3'
ROUND2 = 'cc65498231118727ee520d5b299f41ccc8cc4ca4'
PD = [(0, 9), (0, 25), (13, 2), (13, 18), (16, 1), (16, 17), (29, 10), (29, 26)]
CFA = [(0, 0, 0), (0, 1, 1), (1, 0, 1), (1, 1, 2)]
WB = (.59035, .70155)
cv2.setNumThreads(4)

# Hook the three planes immediately before tone analysis. Keeping this out of
# process.c also lets us test the unmodified interface of older revisions.
BRIDGE = r"""
static float *linear;
static int fixed_ref;
static void save_planes(Job *j) {
    if (!linear) return;
    for (int c=0;c<3;c++) for (int i=0;i<W*H;i++)
        linear[3*i+c]=(j->mrg[c][i]-512.f)/SCALE;
}
void calibration(float *lens, float r, float b) {
    float m[9], wb[3]; lens_for(r); color(r,b,m,wb);
    for (int c=0;c<3;c++) for(int k=0;k<289;k++) lens[c*289+k]=g_lsc[c][k]*wb[c];
}
int test(uint8_t **frames, int n, double gain, int bits, float r, float b,
         float *out, uint8_t *rgb, double *times, unsigned *bad, int count) {
    PppShot shot={gain,r,b,0,ZOOM};
#ifdef NEW
    shot.bits=bits;
#endif
    PppReport rep;
    fixed_ref=out!=NULL; linear=out;
    set_defects(bad,count);
    if (develop(frames,n,&shot,rgb,&rep)) return -1;
    times[0]=rep.ms_align; times[1]=rep.ms_merge; times[2]=rep.ms_finish; times[3]=rep.ms_total;
    return rep.used;
}
"""
# Render the noiseless RGB truth with the original camera colour and tone
# curves, bypassing all denoising, demosaicing and sharpening.
RENDER = r"""
void render(float *in, uint8_t *rgb, float r, float b) {
    Job *j=calloc(1,sizeof *j); j->ev=1; j->rgb=rgb;
    color(r,b,j->m,j->wb);
    for (int c=0;c<3;c++) {
        j->mrg[c]=malloc(W*H*2);
        for (int i=0;i<W*H;i++) j->mrg[c][i]=in[3*i+c]*SCALE+512;
    }
    analyse(j); par((PPP_OUT_H+FS-1)/FS*FNX,clean_strip,j);
    for (int c=0;c<3;c++) free(j->mrg[c]);
    for (int k=0;k<4;k++) free(j->ab[k]);
    free(j);
}
"""


def build(root, name, shape, rev=None, scalar=False):
    def source(ext):
        f = 'src/process.' + ext
        return subprocess.check_output(['git', 'show', rev+':'+f], text=True) if rev else Path(f).read_text()
    path = root / name
    path.mkdir()
    header = source('h')
    (path / 'process.h').write_text(header)
    s = source('c').replace('#define W 4208', f'#define W {shape[1]}').replace('#define H 3120', f'#define H {shape[0]}')
    if not rev:
        s += """
void sensor_noise(float gain, int bits, float *params) {
    noise_params(gain, bits==10, params, params+1);
}
"""
    if not rev and args.wiener:
        a = s.index('static int merge(')
        s = s[:a] + r'''
static void (*alternate)(float *);
void set_merge(void (*fn)(float *)) { alternate=fn; }
static Job *job;
void put_channel(int c, float *in) {
    for (int i=0;i<W*H;i++) job->mrg[c][i]=CLAMP((in[i]+BLACK)*SCALE+.5f,0,65535);
}
static void compare_merge(Job *j) {
    job=j;
    for(int y=0;y<BY;y++) for(int x=0;x<BX;x++) j->power[y][x]=1.f/j->n;
    float (*uv)[BY][BX][2]=malloc(j->n*sizeof *uv);
    for(int i=0;i<j->n;i++) for(int y=0;y<BY;y++) for(int x=0;x<BX;x++)
        flow_at(j,i,8*x+4,8*y+4,&uv[i][y][x][0],&uv[i][y][x][1]);
    alternate((float *)uv);
    free(uv);
}
''' + s[a:]
        hook = 'par(j->fine ? 4*((BY+1)/2) : BY, merge_tile, j);'
        assert hook in s
        s = s.replace(hook, 'if (alternate) compare_merge(j); else '+hook)
    if rev == BASE:
        strip = s[s.index('static void finish_strip'):s.index('static int develop(')]
        strip = strip[:strip.index('MARK(0);')] + 'memcpy(B,Y,n*4); memcpy(X,Y,n*4);\n' + strip[strip.index('/* tone */'):]
        s += strip.replace('finish_strip', 'clean_strip') + RENDER
    for hook, before in [('float rg = shot->wb_r', 'if (fixed_ref) j->ref=0; '),
                         ('analyse(j); par(' if rev == BASE else 'if (analyse(j))', 'save_planes(j); ')]:
        assert hook in s, hook
        s = s.replace(hook, before+hook, 1)
    s = s.replace('static int develop(', 'static int fixed_ref; static void save_planes(Job *);\nstatic int develop(')
    if scalar:
        s = '#define PPP_SCALAR 1\n' + s
    (path / 'test.c').write_text(s + ('\n#define NEW\n' if 'int bits' in header else '') + BRIDGE)
    lib = path / 'engine.so'
    subprocess.run(['clang', '-O3', '-ffast-math', '-std=gnu11', f'-DZOOM={2 if args.zoom else 0}', '-w', '-shared', '-fPIC', '-Isrc',
                    str(path / 'test.c'), '-lm', '-pthread', '-o', str(lib)], check=True)
    return ct.CDLL(str(lib))


def ptr(a):
    return ct.c_void_p(a.ctypes.data)


def run(lib, raw, gain, wb, bad, timed=False, alternate=False):
    h, w = raw[0].shape
    frames = np.array(raw, order='C', copy=True)  # the engine repairs defects in place
    addr = (ct.c_void_p * len(frames))(*(f.ctypes.data for f in frames))
    linear = None if timed else np.empty((h, w, 3), 'f')
    rgb = np.empty((h-96, w-96, 3), 'u1')
    times = np.empty(4, 'd')
    if alternate:
        completed = []
        @ct.CFUNCTYPE(None,ct.POINTER(ct.c_float))
        def merge(uv):
            f = np.ctypeslib.as_array(uv, shape=(len(frames),h//16,w//16,2))
            result = wiener(frames,f,coefficients(lib,gain,8))
            for c in range(3):
                plane = np.ascontiguousarray(result[:,:,c])
                lib.put_channel(c,ptr(plane))
            completed.append(True)
        lib.set_merge(merge)
    used = lib.test(addr, len(raw), ct.c_double(gain), 10 if frames.itemsize==2 else 8, *map(ct.c_float, wb),
                    None if timed else ptr(linear), ptr(rgb), ptr(times), ptr(bad), bad.size)
    if alternate:
        lib.set_merge(None)
        assert completed, "Wiener callback failed"
    assert used > 0
    return linear, rgb, times, used


def calibration(lib, shape, wb):
    grid = np.empty((3, 17, 17), 'f')
    lib.calibration(ptr(grid), *map(ct.c_float, wb))
    h, w = shape
    y, x = np.mgrid[:h, :w].astype('f')
    return np.stack([cv2.remap(c, x*(16/(w-1)), y*(16/(h-1)), cv2.INTER_LINEAR) for c in grid], axis=-1)


def mosaic(image):
    out = np.empty(image.shape[:2], 'f')
    for y, x, c in CFA:
        out[y::2, x::2] = image[y::2, x::2, c]
    return out


def coefficients(lib, gain, bits):
    # Use the engine calibration for both the generator and Wiener comparison.
    params = np.empty(2,'f')
    lib.sensor_noise(ct.c_float(gain),bits,ptr(params))
    return params


def synthetic(lens, params, seed, n, rolling):
    rng = np.random.default_rng(seed)
    h, w = lens.shape[:2]
    y, x = np.mgrid[:h, :w].astype('f')
    # Multiscale random texture, sloping edges, lettering, flat shadows,
    # a swept-frequency grating and highlights beyond green saturation.
    img = np.full(lens.shape, 72., 'f')
    for step in (2, 5, 18, 65, 180):
        z = rng.standard_normal((h//step, w//step, 3), dtype='f')
        img += cv2.resize(z*7 + z[:, :, 1:2]*14, (w,h), interpolation=cv2.INTER_CUBIC)
    for i in range(145):
        a, b = int(rng.integers(w)), int(rng.integers(h))
        color = tuple(rng.uniform(5, 160, 3))
        cv2.line(img, (a, b), (a+int(rng.integers(-100,100)), b+70), color, int(rng.integers(1, 13)))
    img[90:205, 80:480] = (80+60*np.sin(.003*x[90:205,80:480]**2))[:, :, None]
    img[230:335, 70:425] = 8
    # An isolated neutral step with room on either side to measure ringing.
    img[230:335,320:425] = 85
    label = np.zeros((h,w),'u1')
    cv2.putText(label, 'Pine 258', (500, 285), cv2.FONT_HERSHEY_SIMPLEX, 2.8, 255, 6)
    img[label != 0] = (173, 182, 159)
    cv2.circle(img, (813, 605), 62, (315, 310, 305), -1)
    img = np.clip(img, .6, 340)
    if args.isoluma:
        img[382:541,280:721] = (53,88,145)
    frames, motion = [], np.zeros((h, w), bool)
    for i in range(n):
        scene = img.copy()
        x0 = 317 + (i*29)%270
        scene[415:516, x0:x0+97] = (182, 113, 42)
        scene[439:473, x0+7:x0+88] = (35, 32, 36)
        motion[411:520, x0-4:x0+101] = True
        if args.isoluma:
            # Nearly equal CFA-cell mean, radically different colour.
            scene[415:516, x0:x0+97] = (169,88,47)
        scene = cv2.GaussianBlur(scene, (7,7), .88)
        if args.dim:
            scene *= .125
        if not i:
            truth = scene
        else:
            mat = cv2.getRotationMatrix2D((w/2,h/2), rng.uniform(-.35,.35), 1)
            mat[:, 2] += rng.uniform(-6,6,2)
            if rolling:
                m = cv2.invertAffineTransform(mat).astype('f')
                bend = 1.6*np.sin(2*np.pi*y/h + i)
                scene = cv2.remap(scene, m[0,0]*x+m[0,1]*y+m[0,2]+bend,
                                  m[1,0]*x+m[1,1]*y+m[1,2], cv2.INTER_CUBIC, borderMode=cv2.BORDER_REFLECT)
            else:
                scene = cv2.warpAffine(scene, mat, (w,h), flags=cv2.INTER_CUBIC, borderMode=cv2.BORDER_REFLECT)
        a = mosaic(scene/lens)
        for row, col in PD:
            a[row::32,col::32] *= .5
        z = rng.standard_normal((h,w), dtype='f')
        frames.append([a + z*np.sqrt(shot*a + read) for shot,read in params])
    hot = rng.choice(w*h, w*h//900, replace=False)
    for f in frames:
        for plane in f:
            plane.flat[hot] = 255
    return np.stack(frames,axis=1), truth, motion, np.sort(hot[::2]).astype('u4')


def scores(a, b, peak):
    a, b = a.astype('f')/peak, b.astype('f')/peak
    def blur(z):
        return cv2.GaussianBlur(z, (11,11), 1.5)
    u, v = blur(a), blur(b)
    ssim = ((2*u*v+.01**2)*(2*(blur(a*b)-u*v)+.03**2) /
            ((u*u+v*v+.01**2)*(blur(a*a)+blur(b*b)-u*u-v*v+.03**2)))
    return -10*np.log10(np.mean((a-b)**2)), np.mean(ssim)


def bands(a, b):
    # Real cross power / truth power, 1 means faithful contrast, 0 no detail.
    h, w = a.shape
    win = np.outer(np.hanning(h), np.hanning(w))
    f = np.hypot(np.fft.fftfreq(h)[:,None], np.fft.rfftfreq(w))
    x, y = [np.fft.rfft2((t-t.mean())*win) for t in (a, b)]
    p, q = (x*y.conj()).real, abs(y)**2
    return [p[m].sum()/q[m].sum() for lo,hi in ((.04,.12),(.12,.24),(.24,.40))
            for m in [(f>=lo)&(f<hi)]]


def edge_transfer(rgb, truth):
    """Gradient component along known edges. Random grain does not earn credit."""
    def gradient(image):
        lab = cv2.cvtColor(image.astype('f')/255,cv2.COLOR_RGB2LAB)
        return np.stack([cv2.Sobel(lab,cv2.CV_32F,dx,1-dx)/8 for dx in (0,1)],axis=-1)
    x,y = gradient(rgb),gradient(truth)
    result = []
    for c in [slice(0,1),slice(1,3)]:
        p = (x[:,:,c]*y[:,:,c]).sum(axis=(2,3))
        q = (y[:,:,c]**2).sum(axis=(2,3))
        strong = q>np.percentile(q,95)
        result.append(p[strong].sum()/q[strong].sum())
    return result


def step_metrics(rgb,display):
    lab = cv2.cvtColor(rgb.astype('f')/255,cv2.COLOR_RGB2LAB)
    flat = lab[202:263,48:222].std(axis=(0,1))
    clean = cv2.cvtColor(display.astype('f')/255,cv2.COLOR_RGB2LAB)
    # Overshoot of the row-averaged L profile beyond its own plateaus on
    # either side of the step. A steeper edge is not a halo, a rim is.
    # The clean render gives the bias of the measure (blur tail, tone base).
    def rim(image):
        e = image[202:263,:,0].mean(axis=0)
        x = 320-48
        dark = e[x-18:x-12].mean()-e[x-10:x].min()
        light = e[x:x+10].max()-e[x+12:x+18].mean()
        return max(dark,light)
    return flat, rim(lab)-rim(clean)


def evaluate(tag, linear, rgb, truth, display, motion):
    crop = np.s_[48:-48,48:-48]
    ghost = np.abs(linear[motion]-truth[motion]).mean()
    shade = linear[90:180,80:270] if args.zoom else linear[250:311,96:406]
    neutral = np.ptp(shade.mean(axis=(0,1),dtype='d'))
    valid = truth[crop].max(axis=-1)<220
    highlights = truth[crop].min(axis=-1)>270
    unclip = -10*np.log10(np.mean(((linear[crop][valid]-truth[crop][valid])/239)**2))
    clip = np.abs(linear[crop][highlights]-truth[crop][highlights]).mean() if highlights.any() else 0
    gd = bands(rgb[:,:,1].astype('f'),display[:,:,1].astype('f'))
    detail = bands(linear[crop][:,:,1], truth[crop][:,:,1])
    suffix = ''
    if not args.zoom:
        flat,halo = step_metrics(rgb,display)
        suffix = ' flat Lab %.3f %.3f %.3f halo %.3f' % (*flat,halo)
    print(f'{tag:18} linear %5.2f %.4f  display %5.2f %.4f  ghost %.3f DN  G bands %.3f %.3f %.3f display %.3f %.3f %.3f shadow %.3f below220 %.2f highlights %.2f Lab edge transfer L %.3f ab %.3f' %
          (*scores(linear[crop], truth[crop], 239), *scores(rgb,display,255), ghost, *detail, *gd, neutral, unclip, clip, *edge_transfer(rgb,display)) + suffix, flush=True)


def wiener(frames, flow, params):
    """HDR+ style temporal shrinkage on 50%-overlapping 16x16 CFA tiles.

    Same repaired samples and fitted motion as the kernel merge. Align each
    CFA lattice separately, shrink Fourier differences towards the reference,
    then bilinearly fill missing colours. The same C reconstruction and finish follow.
    """
    n, h, w = frames.shape
    yy, xx = np.mgrid[:h//2,:w//2].astype('f')
    maps = [cv2.resize(f,(w//2,h//2)) + np.dstack((xx,yy)) for f in flow]
    t = 16
    hann = np.sin((np.arange(t)+.5)*np.pi/t)**2
    window = np.outer(hann,hann).astype('f')
    result = np.zeros((h,w,3),'f')
    for row,col,ch in CFA:
        aligned = np.stack([cv2.remap(f[row::2,col::2].astype('f'), m, None,
                                      cv2.INTER_CUBIC, borderMode=cv2.BORDER_REFLECT)
                            for m,f in zip(maps,frames)]) - 15.7
        out = np.zeros_like(xx)
        for y in (0,8):
            for x in (0,8):
                hh, ww = (h//2-y)//t, (w//2-x)//t
                src = aligned[:,y:y+hh*t,x:x+ww*t].reshape(n,hh,t,ww,t).transpose(0,1,3,2,4)
                var = params[0]*np.maximum(src[0].mean(axis=(2,3)),0)+params[1]
                power = (8*var)[:,:,None,None]
                delta = np.fft.rfft2(src[1:]-src[0],norm='ortho')
                correction = (delta*power/(abs(delta)**2+power)).sum(axis=0)/n
                merged = src[0] + np.fft.irfft2(correction,s=(t,t),axes=(-2,-1),norm='ortho')
                out[y:y+hh*t,x:x+ww*t] += (merged*window).transpose(0,2,1,3).reshape(hh*t,ww*t)
        result[row::2,col::2,ch] = out
    k = np.array([.5,1,.5],'f')
    for ch in (0,2):
        result[:,:,ch] = cv2.sepFilter2D(result[:,:,ch],-1,k,k)
    result[:,:,1] = cv2.filter2D(result[:,:,1],-1,np.array([[0,.25,0],[.25,1,.25],[0,.25,0]],'f'))
    return result


def synth(root, args):
    shape = 800,1056
    old, new = build(root,'old',shape,BASE), build(root,'new',shape)
    r2 = build(root,'r2',shape,ROUND2)
    lens = calibration(old,shape,WB)
    if args.check:
        scalar = build(root,'scalar',shape,scalar=True)
        empty = np.array([], 'u4')
        levels = []
        for code in range(256,260):
            data = np.full((1,*shape),code,'u2')
            linear = run(new,data,1,WB,empty)[0]
            levels.append(float(linear[400,528,1]))
        print('10-bit green response to codes 256..259 in DN',levels)
        assert np.all(np.diff(levels)>.20)
    for gain in args.gains:
        seed = {1:17,4:43,8:81}.get(gain, 91+int(gain*4))
        params = [coefficients(new,gain,b) for b in (8,10)]
        frames, truth, motion, bad = synthetic(lens,params,seed,args.frames,args.rolling)
        if args.zoom:
            h, w = shape
            y, x = np.mgrid[:h,:w].astype('f')
            x = x*.5 + ((w//4+8)//16)*16 - .25
            y = y*.5 + ((h//4+8)//16)*16 - .25
            truth = cv2.remap(truth,x,y,cv2.INTER_CUBIC)
            motion = cv2.remap(motion.astype('u1'),x,y,cv2.INTER_NEAREST).astype(bool)
        display = np.empty((shape[0]-96,shape[1]-96,3),'u1')
        for bits, lib, name in [(8,old,'base'), (8,r2,'r2'), (8,new,'new'),
                                (10,r2,'r2'), (10,new,'new')]:
            if bits == 10:
                raw = np.rint(4*frames[1]+64.4).clip(0,1023).astype('u2')
            else:
                raw = np.rint(frames[0]+15.7).clip(0,255).astype('u1')
            linear, rgb, _, _ = run(lib, raw,gain,WB,bad)
            if args.check and lib is new:
                ref, disp, _, _ = run(scalar,raw,gain,WB,bad)
                np.testing.assert_allclose(linear,ref,rtol=0,atol=.125)
                np.testing.assert_allclose(rgb,disp,rtol=0,atol=1)
            if lib is old:
                old.render(ptr(truth),ptr(display),*map(ct.c_float,WB))
            evaluate(f'{name} {bits}b gain {gain:g}',linear,rgb,truth,display,motion)
            if args.wiener and lib is new and bits==8:
                lin, out, _, _ = run(lib,raw,gain,WB,bad,alternate=True)
                evaluate(f'Wiener 8b gain {gain:g}',lin,out,truth,display,motion)


def average(raw, bad, ids):
    """Independent registration on quarter-size images, Lanczos on each CFA lattice."""
    h, w = raw[0].shape
    result = np.zeros((h,w),'f')
    held = np.zeros_like(result)
    assert 0 in ids
    for i, frame in enumerate(raw):
        a = frame.copy()
        for row, col in PD:
            # Use two diagonally adjacent greens, including on the top row.
            yy, xx = np.ogrid[row:h:32,col:w:32]
            a[yy,xx] = (a[np.abs(yy-1),xx-1].astype('u2')+a[yy+1,xx+1]+1)//2
        a.flat[bad] = a.flat[bad+np.where(bad%w>1,-2,2)]
        small = cv2.resize(a,None,fx=.25,fy=.25,interpolation=cv2.INTER_AREA).astype('f')
        if not i:
            ref = small
            result += a
            continue
        _, m = cv2.findTransformECC(ref,small,np.eye(2,3,dtype='f'),cv2.MOTION_AFFINE,(3,40,1e-7))
        for y,x,_ in CFA:
            mat = m.copy()
            off = np.array([x,y]) - 1.5
            mat[:,2] = (4*m[:,2]+m[:,:2] @ off-off)/2
            plane = cv2.warpAffine(a[y::2,x::2].astype('f'),mat,(w//2,h//2),
                                   flags=cv2.INTER_LANCZOS4|cv2.WARP_INVERSE_MAP)
            result[y::2,x::2] += plane
            if i not in ids:
                held[y::2,x::2] += plane
    return result/len(raw)-15.7, held/(len(raw)-len(ids))-15.7


def lightness(rgb):
    return cv2.cvtColor(rgb.astype('f')/255,cv2.COLOR_RGB2LAB)[:,:,0].copy()


def reference_l(old, raw, lens, wb):
    # Bilinear interpolation on the registered CFA, then the same clean
    # rendering path as the synthetic truth. Keep grain out of the metric
    # by also measuring against a disjoint average (no shared frames).
    h,w = raw.shape
    rgb = np.zeros((h,w,3),'f')
    for y,x,c in CFA:
        rgb[y::2,x::2,c] = (raw*lens)[y::2,x::2]
    k = np.array([.5,1,.5],'f')
    for c in (0,2):
        rgb[:,:,c] = cv2.sepFilter2D(rgb[:,:,c],-1,k,k)
    rgb[:,:,1] = cv2.filter2D(rgb[:,:,1],-1,np.array([[0,.25,0],[.25,1,.25],[0,.25,0]],'f'))
    np.maximum(rgb,0,out=rgb)
    display = np.empty((h-96,w-96,3),'u1')
    old.render(ptr(rgb),ptr(display),*map(ct.c_float,wb))
    return lightness(display)


def spectra(images):
    """Band transfer and correlation. Pool cross power over windowed tiles."""
    t = 256
    win = np.outer(np.hanning(t),np.hanning(t)).astype('f')
    f = np.hypot(np.fft.fftfreq(t)[:,None],np.fft.fftfreq(t))
    masks = np.stack([(f>=lo)&(f<hi) for lo,hi in ((.04,.12),(.12,.24),(.24,.40))])
    power = np.zeros((len(images),len(images),t,t),'d')
    h,w = images[0].shape
    for y in range(80,h-80-t+1,t):
        for x in range(80,w-80-t+1,t):
            tiles = [a[y:y+t,x:x+t] for a in images]
            z = [cv2.dft((a-a.mean())*win,flags=cv2.DFT_COMPLEX_OUTPUT) for a in tiles]
            for i in range(len(z)):
                for j in range(i+1):
                    power[i,j] += z[i][:,:,0]*z[j][:,:,0]+z[i][:,:,1]*z[j][:,:,1]
    sums = np.stack([power[:,:,m].sum(axis=-1) for m in masks],axis=-1)
    for i in range(2,len(images)):
        yield [(sums[i,j]/sums[j,j],sums[i,j]/np.sqrt(sums[i,i]*sums[j,j])) for j in range(2)]


def black_from_phase(frames):
    """Fit phase vs ordinary green in flat patches. Both should coincide at black.
    Group by a disjoint outer ring to avoid selecting on the measured noise.
    """
    sites = []
    for y,x in PD:
        yy,xx = np.mgrid[y+32:3100:32,x+32:4192:32]
        sites.append(np.stack([frames[:,yy+dy,xx+dx] for dy,dx in
                      [(0,0),(-1,-1),(-1,1),(1,-1),(1,1),
                       (-2,-2),(-2,2),(2,-2),(2,2),(-2,0),(2,0),(0,-2),(0,2)]],
                      axis=-1).reshape(-1,13))
    raw = np.vstack(sites)
    for shift in (0,2):
        a = (raw>>shift).astype('f')
        phase, green, outer = a[:,0], a[:,1:5].mean(axis=1), a[:,5:]
        level = outer.mean(axis=1)
        scale = 1<<shift
        flat = ((outer.std(axis=1)*scale < 6) & (abs(phase-level)*scale < 120)
                & (abs(green-level)*scale < 20))
        bins = [0,66,68,71,75,79,85,94,110,135]
        pairs = []
        for lo,hi in zip(bins,bins[1:]):
            k = flat & (level*scale>=lo) & (level*scale<hi)
            if k.sum()>100:
                pairs.append((green[k].mean(),phase[k].mean()))
        if len(pairs)>2:
            slope, intercept = np.polyfit(*zip(*pairs),1)
            print(f'hand10 {10-shift}-bit phase slope {slope:.3f}, estimated black {intercept/(1-slope):.2f}')


def carrier(l):
    """RMS of L within .06 cycles of half a cycle per pixel on either axis,
    where a static burst leaves the pattern of the mosaic: 95th percentile
    of 128x128 tiles. Optics pass almost nothing there, so it is all artefact
    and grain.
    """
    t = 128
    win = np.outer(np.hanning(t),np.hanning(t)).astype('f')
    f = abs(np.fft.fftfreq(t))
    mask = (f[:,None]>.44)|(f[None,:]>.44)
    h,w = np.array(l.shape)//t
    tiles = l[:h*t,:w*t].reshape(h,t,w,t).transpose(0,2,1,3)
    z = np.fft.fft2((tiles-tiles.mean(axis=(2,3),keepdims=True))*win)
    power = (abs(z)**2*mask).sum(axis=(2,3))/(t*t*(win**2).sum())
    return np.percentile(np.sqrt(power),95)


def display_metrics(name, rgb):
    lab = cv2.cvtColor(rgb.astype('f')/255, cv2.COLOR_RGB2LAB)
    hp = lab - cv2.GaussianBlur(lab,(0,0),8)
    # Leave one block at the boundary. No selection by the candidate's
    # brightness, noise or colour except the stated percentile.
    h,w = np.array(lab.shape[:2])//90-2
    blocks = hp[90:(h+1)*90,90:(w+1)*90].reshape(h,90,w,90,3)
    noise = np.percentile(blocks.std(axis=(1,3)),15,axis=(0,1))
    l = lab[:,:,0]
    fine = l - cv2.GaussianBlur(l,(0,0),1.5)
    fine = fine[90:(h+1)*90,90:(w+1)*90].reshape(h,90,w,90)
    texture = np.percentile(fine.std(axis=(1,3)),95)
    print('flat Lab',noise.round(3),f'fine L p95 {texture:.3f} mosaic L p95 {carrier(l):.3f}',end=' ')
    tint = 0.
    counts = []
    if name == 'hand10':
        shadow = lab[lab[:,:,0]<15].mean(axis=0,dtype='d')
        tint = np.linalg.norm(shadow[1:])
        print('mean Lab below L=15',shadow.round(3),end=' ')
    if name == 's2':
        for x,y,x1,y1 in [(1950,1250,2150,1330),(1950,850,2570,1180)]:
            l,a,b = cv2.split(lab[y:y1,x:x1])
            violet = np.minimum(a,-b)
            edge = np.hypot(cv2.Sobel(l,cv2.CV_32F,1,0),cv2.Sobel(l,cv2.CV_32F,0,1))/8
            counts.append((violet>10).sum())
            print(f'ROI {x},{y} violet>10 {counts[-1]} peak {violet.max():.2f}'
                  f' L gradient p99 {np.percentile(edge,99):.2f}', end=' ')
    print(flush=True)
    return noise, tint, np.array(counts)


def display_test(root,args):
    """Match develop.c's automatic reference and WB, no dark list."""
    shape = (3120,4208)
    libs = {k:build(root,k+'display',shape,rev)
            for k,rev in [('base',BASE),('r2',ROUND2),('new',None)]}
    for name,ids in [('s2',range(8)), ('moved',[4,5,6,7,8,9,12,13]), ('hand10',range(8,16))]:
        if name=='hand10':
            path = args.display/name
            raw = np.memmap(path/'full.raw','<u2','r',shape=(20,*shape))[8:16]
            metadata = (path/'full.txt').read_text().splitlines()[1:]
            gains = {float(metadata[i].split('gain ')[1].split()[0]) for i in ids}
            assert len(gains)==1
            gain = gains.pop()
            black_from_phase(raw)
            old = (raw>>2).astype('u1')
        else:
            raw = np.stack([np.fromfile(args.display/name/f'00-{i:02d}.raw','u1').reshape(shape) for i in ids])
            gain,old = 4,raw
        times = {k:[] for k in libs}
        for i in range(args.repeat):
            for k in list(libs)[::1 if i%2==0 else -1]:
                _,rgb,t,used = run(libs[k],old if k=='base' else raw,gain,(0,0),np.array([],'u4'),True)
                times[k].append(t)
                if not i:
                    print(name,k,'used',used,end=' ')
                    measured,tint,counts = display_metrics(name,rgb)
                    if k=='base':
                        target = measured * [1.10,1,1]
                        tint_limit, count_limits = tint, counts
                    elif k=='new' and args.check:
                        assert np.all(measured <= target), (name, measured, target)
                        assert tint <= tint_limit, (name, tint, tint_limit)
                        assert np.all(counts <= count_limits), (name, counts, count_limits)
        for k in times:
            print(name,k,'median align/merge/finish/total ms',np.median(times[k],axis=0).round(2))


def real(root,args):
    shape, wb = (3120,4208), (.82,.38)
    libs = {k:build(root,k+'full',shape,rev) for k,rev in [('base',BASE),('r2',ROUND2),('new',None)]}
    bad = np.fromfile(args.dark,'u4') if args.dark else np.array([],'u4')
    assert np.all(bad < np.prod(shape))
    lens = mosaic(calibration(libs['base'],shape,wb))
    for name in ('s2','moved'):
        raw = [np.fromfile(p,'u1').reshape(shape) for p in sorted((args.real/name).glob('00-*.raw'))]
        assert len(raw)==24
        # Sample all six focus groups in moved. Hold out 128 pixels at
        # the borders so every frame covers the test region.
        ids = range(8) if name=='s2' else (0,3,6,9,12,15,18,21)
        burst = [raw[i] for i in ids]
        truth,held = average(raw,bad,ids)
        images = []
        crop = np.s_[128:-128,128:-128]
        for k,lib in libs.items():
            linear,rgb,_,used = run(lib,burst,4,wb,bad)
            images.append(lightness(rgb))
            pred = mosaic(linear) / lens
            print(f'{name} {k} used {used} CFA vs 24: %.3f dB %.5f SSIM' %
                  scores(pred[crop],truth[crop],239), flush=True)
        refs = [reference_l(libs['base'],a,lens,wb) for a in (truth,held)]
        for k,metrics in zip(libs,spectra(refs+images)):
            for n,(transfer,corr) in zip([24,16],metrics):
                print(name,k,'L cross vs',n,transfer.round(3),'correlation',corr.round(3),flush=True)
        # Timing only. These archives have no extra precision.
        wide = [a.astype('u2')*4 for a in burst]
        times = {k:[] for k in [*libs, 'new10-expanded']}
        for i in range(args.repeat):
            for k in list(times)[::1 if i%2==0 else -1]:
                lib, data = (libs[k],burst) if k in libs else (libs['new'],wide)
                times[k].append(run(lib,data,4,(0,0),bad,True)[2])
        for k in times:
            print(name,k,'median align/merge/finish/total ms', np.median(times[k],axis=0).round(2),flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--frames', type=int, choices=range(1,33), default=8)
    parser.add_argument('--gains', type=float, nargs='+', default=[.25,.5,1,4,8,16])
    parser.add_argument('--isoluma', action='store_true')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--zoom', action='store_true')
    parser.add_argument('--dim', action='store_true')
    parser.add_argument('--rolling', action='store_true')
    parser.add_argument('--wiener', action='store_true')
    parser.add_argument('--display', type=Path, help='Lab noise, socket edges and hand10 shadows under DATA')
    parser.add_argument('--real', type=Path)
    parser.add_argument('--dark', type=Path)
    parser.add_argument('--repeat', type=int, default=3)
    parser.add_argument('--skip-synth', action='store_true')
    args = parser.parse_args()
    if any(not .25<=g<=16 for g in args.gains):
        parser.error('--gains must be in [0.25,16]')
    if args.repeat < 1:
        parser.error('--repeat must be positive')
    if args.zoom and (args.wiener or args.real or args.display):
        parser.error('--zoom is synthetic only and incompatible with --wiener')
    with tempfile.TemporaryDirectory(prefix='build-quality-',dir='.') as tmp:
        root = Path(tmp).resolve()
        if not args.skip_synth:
            synth(root,args)
        if args.display:
            display_test(root,args)
        if args.real:
            real(root,args)
