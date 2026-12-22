/* Astrophotography on a standing phone.
 *
 * The plan (astro_plan). The lens is 3.64 mm at f/2.2 over 1.12 um pixels: one pixel sees 63.5 arc seconds, and the sky
 * moves at most 15.04 arc seconds a second, 0.237 px/s. A star needs 4.2 s to trail over one pixel, but the IMX258 driver
 * stops at 65515 lines of 10.94 us, 0.717 s: the sensor, not the sky, limits a frame, and a frame trails by 0.17 px at
 * most. So: the longest exposure, frames back to back (1.39 a second), 84 frames a minute. Over four minutes the sky
 * moves up to 57 px, which is why it must be followed. Gain 2 in PppShot units: by the measured noise
 * (variance .172*g*s + .04 + .105*g*g in 8-bit units, so 5.8/g electrons a unit) the read noise is 5.0 electrons at gain
 * .25, 2.2 at 1, 1.97 at 2 and 1.9 from 4 up, while the brightest star that still fits halves with every doubling: gain 2
 * has all but 3 % of the depth and 740 electrons of room. Read noise of 2 electrons a frame stands against a sky of 0.1
 * to 2, so every frame is read-noise limited and depth grows with the square root of the frame count.
 *
 * The method. Nothing is kept but running sums (13 bytes a pixel, 171 MB for 13 MP, however long the capture; about
 * 200 MB while finishing, besides the picture itself):
 *   ground  every frame added on the sensor grid: whatever stands still stays sharp
 *   sky     every frame added where the sky was in the first frame. Green on the full grid, from the green sites around
 *           the true position; red and blue on a grid of half the size, from the nearest site of their colour. No
 *           demosaicing: the drift of the sky itself fills in every colour at every place.
 * The sky is followed by its stars. The first frame gives the reference stars; in every later frame each of them is
 * looked for near the place the last motion predicts, and a rotation of the camera against the sky (three numbers, the
 * exact model for a lens without distortion, plus one distortion coefficient fitted along the way) is fitted to all of
 * them, robustly. A rotation needs two stars, where a general homography would need many and swing in between.
 * Sky and ground are told apart on the ground sum in cells of 16 px: the sky is what can be reached from tracked stars
 * through smooth cells of slowly changing level; a silhouette, a lit wall or any standing texture ends it. Ground cells
 * give nothing to the sky sum, so trees do not smear into the sky as it turns behind them.
 * Hot pixels: those of the dark calibration, and those that stand alone in the ground sum (a star always lights its
 * neighbours through the lens, a hot pixel never does), are replaced in every frame before it is added. Lights are not
 * hot pixels: nothing at or beside a saturated sample is marked, nor anything that adds less than 30 % to a lit place.
 * Satellites and planes: a sample far above what its place has shown so far is left out of the sky sum.
 * At the end the sky gets a smooth cubic surface fitted to its background and most of the gradient taken out, keeping the
 * general level, the two are joined along the fine outline of the ground, and one tone curve is applied to both.
 */
#define _GNU_SOURCE
#include "astro.h"
#include "calib.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define CELL 16                 /* sky/ground cells and the step of the warp grid, pixels */
#define MAX_STARS 400
#define HOLE -1e30f
#define SIDEREAL 7.2921e-5      /* rad/s */

typedef struct {
	double ray[3];              /* direction in the camera frame of the first frame */
	double acc[3];              /* sum of the measured directions turned back: the ray improves with every frame */
	float flux, snr;            /* snr of the last measurement */
	float x0, y0;               /* where it was on the sensor in the first frame */
	int seen, lost;             /* frames matched, frames in a row not matched */
	float mx, my; int ok;       /* last measurement on the sensor */
} Star;

struct Astro {
	int w, h, hw, hh;
	AstroOptions o;
	float na, nb;               /* noise of the current frames: variance = na * signal + nb */
	float *gsum;                /* ground: sum of the frames, w*h */
	float *sg, *sr, *sb;        /* sky sums: green w*h, red and blue hw*hh */
	uint16_t *cg, *cr, *cb;     /* samples in them */
	int n, aligned, coast;
	double R[9], Rvel[9];       /* first frame to this frame; the step of the last frame */
	float k1; double k1cost[9]; int k1n;
	Star *st; int nst;
	float lights[64][2]; int nlights;   /* lamps on the ground that were first taken for stars */
	int gw, gh; float *gx, *gy; /* where the nodes of the reference grid fall in the current frame */
	int mw, mh; uint8_t *ground; float *cellv; uint8_t *cellt; int have_mask;
	unsigned *bad; int nbad, capbad, nlist; uint8_t *badbit;
	long rejected; int hot;
	float rms; int matched; double drift;
	double ms_last, ms_sum;
	double seconds, eg;         /* time on the sky since the first frame; sum of exposure * gain */
	float *glow;
	float matrix[9], lens[3][289];
	float sky_part;
	int finished;
};

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

/* ---- rows in parallel ---- */
typedef struct { void (*fn)(void *, int, int); void *ctx; int y0, y1; } Band;
static void *band_run(void *p) { Band *b = p; b->fn(b->ctx, b->y0, b->y1); return NULL; }
static void rows(const Astro *a, int n, int step, void (*fn)(void *, int, int), void *ctx)
{ /* bands start on multiples of step */
	int t = CLAMP(a->o.threads, 1, 16); pthread_t th[16]; Band b[16]; int per = ((n + t - 1) / t + step - 1) / step * step, k = 0;
	for (int y = 0; y < n; y += per, k++) { b[k] = (Band) { fn, ctx, y, MIN(y + per, n) }; if (y + per < n) pthread_create(&th[k], NULL, band_run, &b[k]); else band_run(&b[k]); }
	for (int i = 0; i < k - 1; i++) pthread_join(th[i], NULL);
}

/* ---- the plan ---- */
AstroPlan astro_plan(double seconds, double line_us, int max_lines)
{
	AstroPlan p; const double px_per_s = SIDEREAL * 3.64e-3 / 1.12e-6;   /* at the celestial equator, picture centre */
	if (line_us <= 0) line_us = 10.94; if (max_lines <= 0) max_lines = 65515;
	/* past one pixel of trail there is nothing to gain from a longer frame; the driver ends far earlier */
	double want = 1.0 / px_per_s * 1e6; p.exposure_us = MIN(want, max_lines * line_us);
	p.frame_s = (p.exposure_us + 10 * line_us) * 1e-6;                   /* IMX258: frame length = exposure + 10 lines */
	p.gain = 2;
	p.frames = MAX(1, (int) (seconds / p.frame_s)); p.trail_px = px_per_s * p.exposure_us * 1e-6; p.drift_px = px_per_s * p.frames * p.frame_s;
	return p;
}

/* ---- geometry ---- */
static void mat_mul(const double *a, const double *b, double *o) { double t[9]; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j]; memcpy(o, t, sizeof t); }
static void mat_t(const double *a, double *o) { double t[9]; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t[i * 3 + j] = a[j * 3 + i]; memcpy(o, t, sizeof t); }
static void mat_id(double *a) { memset(a, 0, 72); a[0] = a[4] = a[8] = 1; }
static void rodrigues(const double *w, double *o)
{
	double th = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]); mat_id(o); if (th < 1e-14) return;
	double k[3] = { w[0] / th, w[1] / th, w[2] / th }, c = cos(th), s = sin(th), v = 1 - c;
	o[0] = c + k[0] * k[0] * v; o[1] = k[0] * k[1] * v - k[2] * s; o[2] = k[0] * k[2] * v + k[1] * s;
	o[3] = k[1] * k[0] * v + k[2] * s; o[4] = c + k[1] * k[1] * v; o[5] = k[1] * k[2] * v - k[0] * s;
	o[6] = k[2] * k[0] * v - k[1] * s; o[7] = k[2] * k[1] * v + k[0] * s; o[8] = c + k[2] * k[2] * v;
}
/* pixel -> unit ray, with the distortion taken out */
static void ray_of(const Astro *a, float k1, double x, double y, double *r)
{
	double f = a->o.focal_px, dx = (x - (a->w - 1) * .5) / f, dy = (y - (a->h - 1) * .5) / f, ux = dx, uy = dy;
	for (int i = 0; i < 4; i++) { double s = 1 + k1 * (ux * ux + uy * uy); ux = dx / s; uy = dy / s; }
	double n = 1 / sqrt(ux * ux + uy * uy + 1); r[0] = ux * n; r[1] = uy * n; r[2] = n;
}
static int pixel_of(const Astro *a, float k1, const double *r, double *x, double *y)
{
	if (r[2] < .05) return 0; double f = a->o.focal_px, ux = r[0] / r[2], uy = r[1] / r[2], s = 1 + k1 * (ux * ux + uy * uy);
	*x = ux * s * f + (a->w - 1) * .5; *y = uy * s * f + (a->h - 1) * .5; return 1;
}
static void rot(const double *R, const double *v, double *o) { for (int i = 0; i < 3; i++) o[i] = R[i * 3] * v[0] + R[i * 3 + 1] * v[1] + R[i * 3 + 2] * v[2]; }
static void rot_t(const double *R, const double *v, double *o) { for (int i = 0; i < 3; i++) o[i] = R[i] * v[0] + R[3 + i] * v[1] + R[6 + i] * v[2]; }
static int solve3(double A[9], double b[3], double *x)
{
	double d = A[0] * (A[4] * A[8] - A[5] * A[7]) - A[1] * (A[3] * A[8] - A[5] * A[6]) + A[2] * (A[3] * A[7] - A[4] * A[6]); if (fabs(d) < 1e-30) return 0;
	x[0] = (b[0] * (A[4] * A[8] - A[5] * A[7]) - A[1] * (b[1] * A[8] - A[5] * b[2]) + A[2] * (b[1] * A[7] - A[4] * b[2])) / d;
	x[1] = (A[0] * (b[1] * A[8] - A[5] * b[2]) - b[0] * (A[3] * A[8] - A[5] * A[6]) + A[2] * (A[3] * b[2] - b[1] * A[6])) / d;
	x[2] = (A[0] * (A[4] * b[2] - b[1] * A[7]) - A[1] * (A[3] * b[2] - b[1] * A[6]) + b[0] * (A[3] * A[7] - A[4] * A[6])) / d; return 1;
}

/* Fit the rotation that takes the reference rays to the measured ones. R is the start and the result.
 * Returns the number of stars that agree and their rms residual in pixels. */
static int fit_rotation(const Astro *a, float k1, double *R, float *rms, int mark, const double (*refs)[3])
{
	int in = 0; double f = a->o.focal_px, ss = 0, sw = 0;
	for (int it = 0; it < 6; it++) {
		double A[9] = { 1e-12, 0, 0, 0, 1e-12, 0, 0, 0, 1e-12 }, b[3] = { 0 }; in = 0; ss = 0; sw = 0; double huber = it < 2 ? 2. : .7, cut = it < 2 ? 12. : it < 4 ? 4. : 2.5;
		for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; if (!s->ok) continue;
			double m[3], ref[3], p[3], e[3]; ray_of(a, k1, s->mx, s->my, m); ray_of(a, k1, s->x0, s->y0, ref);
			/* the improved ray is in terms of the distortion it was gathered with; the first position is always valid */
			if (refs) memcpy(ref, refs[i], sizeof ref); else if (s->seen > 4) memcpy(ref, s->ray, sizeof ref);
			rot(R, ref, p); for (int j = 0; j < 3; j++) e[j] = m[j] - p[j];
			double r = sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]) * f / (p[2] * p[2] + 1e-9) * p[2];   /* about pixels */
			if (r > cut) { if (mark && it == 5) s->ok = 0; continue; }
			double w = MIN(s->snr * s->snr, 2500.) * (r < huber ? 1 : huber / r);   /* a centroid is as good as its signal to noise */ in++; ss += r * r * w; sw += w;
			for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) A[j * 3 + k] += w * ((j == k) - p[j] * p[k]);
			b[0] += w * (p[1] * e[2] - p[2] * e[1]); b[1] += w * (p[2] * e[0] - p[0] * e[2]); b[2] += w * (p[0] * e[1] - p[1] * e[0]);
		}
		double om[3], d[9]; if (in < 1 || !solve3(A, b, om)) break; rodrigues(om, d); mat_mul(d, R, R);
	}
	if (mark && getenv("ASTRO_TRACE") && a->n % 40 == 0) for (int i = 0; i < a->nst; i++) { const Star *s = &a->st[i]; double ref[3], p[3], x = 0, y = 0; ray_of(a, k1, s->x0, s->y0, ref); if (s->seen > 4) memcpy(ref, s->ray, sizeof ref); rot(R, ref, p); pixel_of(a, k1, p, &x, &y); fprintf(stderr, "  star %2d flux %7.0f at %6.0f %6.0f ok %d seen %3d res %+.2f %+.2f\n", i, s->flux, s->mx, s->my, s->ok, s->seen, s->mx - x, s->my - y); }
	*rms = in ? sqrt(ss / sw) : 0; return in;
}

/* where the reference grid falls in the frame turned by R */
static void build_grid(Astro *a)
{
	for (int j = 0; j < a->gh; j++) for (int i = 0; i < a->gw; i++) {
		double r[3], q[3], x = -1e6, y = -1e6; ray_of(a, a->k1, i * CELL, j * CELL, r); rot(a->R, r, q); pixel_of(a, a->k1, q, &x, &y);
		a->gx[j * a->gw + i] = x; a->gy[j * a->gw + i] = y;
	}
}

/* ---- defects ---- */
static void bad_add(Astro *a, unsigned k)
{
	if (a->badbit[k >> 3] & 1 << (k & 7)) return; a->badbit[k >> 3] |= 1 << (k & 7);
	if (a->nbad == a->capbad) { a->capbad = a->capbad * 2 + 1024; a->bad = realloc(a->bad, a->capbad * sizeof *a->bad); }
	a->bad[a->nbad++] = k;
}
/* middle two of the four nearest samples of the same colour */
#define RING16(p, w) ({ int a_ = (p)[-2], b_ = (p)[2], c_ = (p)[-2 * (w)], d_ = (p)[2 * (w)]; (a_ + b_ + c_ + d_ - MIN(MIN(a_, b_), MIN(c_, d_)) - MAX(MAX(a_, b_), MAX(c_, d_))) / 2; })
#define RINGF(p, w) ({ float a_ = (p)[-2], b_ = (p)[2], c_ = (p)[-2 * (w)], d_ = (p)[2 * (w)]; (a_ + b_ + c_ + d_ - MIN(MIN(a_, b_), MIN(c_, d_)) - MAX(MAX(a_, b_), MAX(c_, d_))) * .5f; })
static const uint8_t PD[8][2] = { { 0, 9 }, { 0, 25 }, { 13, 2 }, { 13, 18 }, { 16, 1 }, { 16, 17 }, { 29, 10 }, { 29, 26 } };
static void repair_list(const Astro *a, uint16_t *raw, int from)
{
	const int w = a->w, h = a->h;
	for (int i = from; i < a->nbad; i++) { int y = a->bad[i] / w, x = a->bad[i] % w; if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) continue; uint16_t *p = raw + (size_t) y * w + x; *p = RING16(p, w); }
}
static void repair_phase(void *ctx, int y0, int y1)
{ /* a phase pixel sees half the lens: take the four greens at its corners instead */
	void **c = ctx; const Astro *a = c[0]; uint16_t *raw = c[1]; const int w = a->w, h = a->h;
	for (int cy = y0; cy < y1; cy += 32) for (int k = 0; k < 8; k++) {
		int y = cy + PD[k][0]; if (y >= h) continue; uint16_t *r = raw + (size_t) y * w;
		for (int x = PD[k][1]; x < w - 1; x += 32) { int s = 0, n = 0; if (y > 0) { s += r[x - w - 1] + r[x - w + 1]; n += 2; } if (y < h - 1) { s += r[x + w - 1] + r[x + w + 1]; n += 2; } r[x] = (s + n / 2) / n; }
	}
}

/* Hot pixels in the ground sum of n frames: far above the samples of its colour around it, while the four touching
 * samples show nothing. A star cannot do that, the lens spreads it. A wrong mark costs one interpolated sample. */
typedef struct { Astro *a; unsigned *found; int nfound, cap; pthread_mutex_t lock; } HotJob;
static void hot_rows(void *ctx, int y0, int y1)
{
	HotJob *j = ctx; Astro *a = j->a; const int w = a->w, h = a->h; const float n = a->n, bl = a->o.black * n, k2 = 30, sat = .8f * (1023 - a->o.black) * n;
	for (int y = MAX(y0, 3); y < MIN(y1, h - 3); y++) { const float *r = a->gsum + (size_t) y * w;
		for (int x = 3; x < w - 3; x++) {
			float p = r[x], m4 = MAX(MAX(r[x - 2], r[x + 2]), MAX(r[x - 2 * w], r[x + 2 * w])); if (p <= m4) continue;
			float bg = RINGF(r + x, w), ex = p - bg, var = (a->nb * n + a->na * MAX(bg - bl, 0.f)); if (ex * ex < k2 * var) continue;   /* sums: variance grows with n */
			/* On a lit wall the sum of many frames is so clean that fine detail, the edge of a window, a glint would all pass
			 * the noise test. A hot pixel adds its own charge whatever the light: where that is under 30 % of the light it is
			 * not worth a mark. And nothing is judged next to saturated samples or in bright surroundings. */
			if (ex < .3f * (bg - bl)) continue;
			if (MAX(MAX(r[x - 1], r[x + 1]), MAX(r[x - w], r[x + w])) - bl > sat || bg - bl > .5f * sat) continue;   /* the pixel itself may well be full: the worst hot pixels are */
			float lim = .15f * ex + 2.5f * sqrtf(var), mx = -1e30f; const int o[4] = { -1, 1, -w, w };
			for (int q = 0; q < 4; q++) { const float *t = r + x + o[q]; mx = MAX(mx, *t - RINGF(t, w)); }
			if (mx > lim) continue;
			pthread_mutex_lock(&j->lock); if (j->nfound == j->cap) { j->cap = j->cap * 2 + 256; j->found = realloc(j->found, j->cap * sizeof *j->found); } j->found[j->nfound++] = (unsigned) y * w + x; pthread_mutex_unlock(&j->lock);
		}
	}
}
static int hot_scan(Astro *a)
{
	HotJob j = { a, NULL, 0, 0, PTHREAD_MUTEX_INITIALIZER }; rows(a, a->h, 1, hot_rows, &j); int was = a->nbad;
	for (int i = 0; i < j.nfound; i++) bad_add(a, j.found[i]); free(j.found); a->hot += a->nbad - was; return was;
}

/* ---- stars ---- */
static inline float quad(const uint16_t *raw, int w, int qx, int qy) { const uint16_t *p = raw + (size_t) (2 * qy) * w + 2 * qx; return p[0] + p[1] + p[w] + p[w + 1]; }
/* Centre of the star nearest to quad (qx,qy), looked for within `reach` quads. Returns its signal to noise, 0: none. */
static float centroid(const Astro *a, const uint16_t *raw, int qx, int qy, int reach, float *ox, float *oy, float *oflux)
{
	enum { RAD = 6, N = 2 * RAD + 1 }; float q[N][N]; const int w = a->w; reach = MIN(reach, RAD - 3);
	if (qx < RAD || qy < RAD || qx >= a->hw - RAD || qy >= a->hh - RAD) return 0;
	for (int j = 0; j < N; j++) for (int i = 0; i < N; i++) q[j][i] = quad(raw, w, qx - RAD + i, qy - RAD + j);
	/* background: the border without its brightest samples */
	float b[4 * N], top[4] = { 0 }; int nb = 0; double s = 0; for (int i = 0; i < N; i++) { b[nb++] = q[0][i]; b[nb++] = q[N - 1][i]; } for (int i = 1; i < N - 1; i++) { b[nb++] = q[i][0]; b[nb++] = q[i][N - 1]; }
	for (int i = 0; i < nb; i++) { s += b[i]; float v = b[i]; for (int k = 0; k < 4; k++) if (v > top[k]) { float t = top[k]; top[k] = v; v = t; } }
	float bg = (s - top[0] - top[1] - top[2] - top[3]) / (nb - 4), var = 4 * (a->nb + a->na * MAX(bg * .25f - a->o.black, 0.f));
	float best = -1e30f; int bi = RAD, bj = RAD;
	for (int j = RAD - reach; j <= RAD + reach; j++) for (int i = RAD - reach; i <= RAD + reach; i++) { float v = 0; for (int dj = -1; dj <= 1; dj++) for (int di = -1; di <= 1; di++) v += q[j + dj][i + di]; if (v > best) { best = v; bi = i; bj = j; } }
	float snr = (best - 9 * bg) / sqrtf(9 * var + a->na * MAX(best - 9 * bg, 0.f)); if (snr < 4) return 0;
	double sx = 0, sy = 0, sw = 0; float cx = bi, cy = bj;
	for (int it = 0; it < 2; it++) { /* a soft window that follows the star: no pull towards the window's own centre */
		sx = sy = sw = 0; for (int j = bj - 2; j <= bj + 2; j++) for (int i = bi - 2; i <= bi + 2; i++) { float dx = i - cx, dy = j - cy, v = (q[j][i] - bg) * expf(-(dx * dx + dy * dy) / 4.5f); sx += v * i; sy += v * j; sw += v; }
		if (sw <= 0) return 0; float nx = sx / sw, ny = sy / sw; cx += 2 * (nx - cx) * (it ? .5f : .5f); cy += 2 * (ny - cy) * .5f; cx = CLAMP(cx, bi - 1.5f, bi + 1.5f); cy = CLAMP(cy, bj - 1.5f, bj + 1.5f);
	}
	*ox = 2 * (qx - RAD + cx) + .5f; *oy = 2 * (qy - RAD + cy) + .5f; *oflux = best - 9 * bg; return snr;
}

typedef struct { float x, y, flux, snr; } Found;
static int by_flux(const void *a, const void *b) { float d = ((const Found *) b)->flux - ((const Found *) a)->flux; return d > 0 ? 1 : d < 0 ? -1 : 0; }
/* every star of the frame that stands clearly above the noise, brightest first */
static int detect(const Astro *a, const uint16_t *raw, Found *out, int max)
{
	const int hw = a->hw, hh = a->hh, w = a->w, B = 32, bw = (hw + B - 1) / B, bh = (hh + B - 1) / B;
	float *L = malloc((size_t) hw * hh * sizeof *L), *thr = malloc((size_t) bw * bh * sizeof *thr); if (!L || !thr) { free(L); free(thr); return 0; }
	/* quads summed over 3 columns, the rows are added when looking */
	for (int y = 0; y < hh; y++) { float *l = L + (size_t) y * hw; const uint16_t *p = raw + (size_t) 2 * y * w; float q0 = 0, q1 = p[0] + p[1] + p[w] + p[w + 1], q2;
		for (int x = 0; x < hw - 1; x++) { q2 = p[2 * x + 2] + p[2 * x + 3] + p[2 * x + 2 + w] + p[2 * x + 3 + w]; l[x] = q0 + q1 + q2; q0 = q1; q1 = q2; } l[hw - 1] = l[0] = 0; }
	for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) { /* level and spread of each block, stars clipped off */
		double m = 0, v = 0; int n = 0; float lo = -1e30f, hi = 1e30f;
		for (int it = 0; it < 3; it++) { double s = 0, s2 = 0; n = 0; for (int y = by * B + 1; y < MIN((by + 1) * B, hh - 1); y += 3) { const float *l = L + (size_t) y * hw; for (int x = bx * B + 1; x < MIN((bx + 1) * B, hw - 1); x += 3) { float t = l[x - hw] + l[x] + l[x + hw]; if (t > lo && t < hi) { s += t; s2 += (double) t * t; n++; } } }
			if (n < 8) break; m = s / n; v = MAX(s2 / n - m * m, 1e-6); lo = m - 3 * sqrt(v); hi = m + 2.5 * sqrt(v); }
		thr[by * bw + bx] = n < 8 ? 1e30f : m + 5 * sqrt(v);
	}
	int n = 0, cap = max * 4; Found *f = malloc(cap * sizeof *f);
	for (int y = 8; y < hh - 8; y++) { const float *l = L + (size_t) y * hw; const float *t = thr + (y / B) * bw;
		for (int x = 8; x < hw - 8; x++) { float v = l[x - hw] + l[x] + l[x + hw]; if (v <= t[x / B]) continue;
			int top = 1; for (int dy = -1; dy <= 1 && top; dy++) for (int dx = -1; dx <= 1; dx++) if (dx | dy) { const float *k = l + dy * hw + dx; float u = k[-hw] + k[0] + k[hw]; if (u > v || (u == v && (dy < 0 || (!dy && dx < 0)))) { top = 0; break; } }
			if (!top) continue; if (a->have_mask && a->ground[(2 * y / CELL) * a->mw + 2 * x / CELL]) continue;
			Found s; s.snr = centroid(a, raw, x, y, 1, &s.x, &s.y, &s.flux); if (s.snr < 5.5f) continue;
			if (n == cap) { /* keep the brighter half */ qsort(f, n, sizeof *f, by_flux); n = cap / 2; } f[n++] = s;
		}
	}
	qsort(f, n, sizeof *f, by_flux); int k = 0;
	for (int i = 0; i < n && k < max; i++) { int dup = 0; for (int j = 0; j < k && !dup; j++) dup = fabsf(out[j].x - f[i].x) < 8 && fabsf(out[j].y - f[i].y) < 8; if (!dup) out[k++] = f[i]; }
	free(f); free(L); free(thr); return k;
}

static void stars_from(Astro *a, const Found *f, int n)
{
	a->nst = 0; for (int i = 0; i < n && a->nst < MAX_STARS; i++) { Star *s = &a->st[a->nst++]; memset(s, 0, sizeof *s); s->x0 = s->mx = f[i].x; s->y0 = s->my = f[i].y; s->flux = f[i].flux; s->snr = f[i].snr; s->ok = 1; ray_of(a, a->k1, s->x0, s->y0, s->ray); }
}

/* how far the sky has carried a point of the first frame by now, pixels */
static float moved(const Astro *a, float x0, float y0)
{
	double r[3], p[3], x, y; ray_of(a, a->k1, x0, y0, r); rot(a->R, r, p); return pixel_of(a, a->k1, p, &x, &y) ? hypot(x - x0, y - y0) : 1e9f;
}
/* a light on the ground taken for a star: the sky has moved on and it has not */
static int stands_still(const Astro *a, const Star *s) { float d = moved(a, s->x0, s->y0); return d > 1.5f && hypotf(s->mx - s->x0, s->my - s->y0) < .4f * d; }

/* Find the reference stars in this frame, near where R says they are. */
static int track(Astro *a, const uint16_t *raw, const double *R, int reach)
{
	int n = 0;
	for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; double ref[3], p[3], x, y; s->ok = 0; ray_of(a, a->k1, s->x0, s->y0, ref); if (s->seen > 4) memcpy(ref, s->ray, sizeof ref);
		rot(R, ref, p); if (!pixel_of(a, a->k1, p, &x, &y)) continue; float fx, fy, fl;
		float snr = centroid(a, raw, (int) floor(x / 2), (int) floor(y / 2), reach, &fx, &fy, &fl); if (snr <= 0) continue; s->snr = snr;
		if (fabs(fx - x) > 2 * reach + 2 || fabs(fy - y) > 2 * reach + 2) continue;
		s->mx = fx; s->my = fy; s->ok = 1; n++;
	}
	return n;
}

/* The tripod was knocked or the sky was lost: find the shift between the stars of this frame and the reference ones by
 * letting every pair vote, then turn the start rotation by it. */
static int reacquire(Astro *a, const uint16_t *raw, double *R)
{
	Found *f = malloc(200 * sizeof *f); int n = detect(a, raw, f, 200), ok = 0; enum { RNG = 160, BIN = 4, NB = 2 * RNG / BIN }; int *votes = calloc(NB * NB, sizeof *votes);
	double *px = malloc(a->nst * 2 * sizeof *px);
	for (int i = 0; i < a->nst; i++) { double p[3]; rot(R, a->st[i].ray, p); if (!pixel_of(a, a->k1, p, &px[2 * i], &px[2 * i + 1])) px[2 * i] = -1e9; }
	for (int i = 0; i < MIN(a->nst, 150); i++) for (int j = 0; j < n; j++) { double dx = f[j].x - px[2 * i], dy = f[j].y - px[2 * i + 1]; if (fabs(dx) < RNG - BIN && fabs(dy) < RNG - BIN) votes[(int) ((dy + RNG) / BIN) * NB + (int) ((dx + RNG) / BIN)]++; }
	int best = 0, bi = 0; for (int i = NB + 1; i < NB * NB - NB - 1; i++) { int v = votes[i] * 2 + votes[i - 1] + votes[i + 1] + votes[i - NB] + votes[i + NB]; if (v > best) { best = v; bi = i; } }
	if (best >= 12) { /* a shift of the picture is a small turn about the axes across the lens */
		double dx = (bi % NB + .5) * BIN - RNG, dy = (bi / NB + .5) * BIN - RNG, om[3] = { -dy / a->o.focal_px, dx / a->o.focal_px, 0 }, d[9]; rodrigues(om, d); mat_mul(d, R, R); ok = 1;
	}
	free(px); free(votes); free(f); return ok;
}

/* ---- sky and ground ---- */
static int cmp_f(const void *a, const void *b) { float d = *(const float *) a - *(const float *) b; return d > 0 ? 1 : d < 0 ? -1 : 0; }
static float lens_at(const float *t, float x, float y, int w, int h)
{
	if (!t) return 1; float gx = x * 16.f / (w - 1), gy = y * 16.f / (h - 1); int xi = CLAMP((int) gx, 0, 15), yi = CLAMP((int) gy, 0, 15); gx -= xi; gy -= yi; const float *q = t + yi * 17 + xi;
	return (q[0] * (1 - gx) + q[1] * gx) * (1 - gy) + (q[17] * (1 - gx) + q[18] * gx) * gy;
}
static void cell_rows(void *ctx, int y0, int y1)
{ /* level of each cell (the middle half of its sixteen 4x4 blocks: stars and their trails drop out) and whether it has texture */
	Astro *a = ctx; const int w = a->w, n = a->n;
	for (int cy = y0; cy < y1; cy++) for (int cx = 0; cx < a->mw; cx++) {
		float m[16]; for (int k = 0; k < 16; k++) { const float *p = a->gsum + (size_t) (cy * CELL + (k >> 2) * 4) * w + cx * CELL + (k & 3) * 4; float s = 0; for (int j = 0; j < 4; j++, p += w) s += p[0] + p[1] + p[2] + p[3]; m[k] = s / (16 * n) - a->o.black; }
		qsort(m, 16, sizeof *m, cmp_f); float v = 0; for (int k = 4; k < 12; k++) v += m[k]; v /= 8;
		float sd = sqrtf((a->nb + a->na * MAX(v, 0.f)) / (16 * n)); 
		/* An outline through the cell splits its blocks in two groups: their spread exceeds what noise gives. The three
		 * brightest blocks are left out, so that a star or its trail does not count; of pure noise the other thirteen keep
		 * .55 of the variance. */
		float mt = 0, vt = 0; for (int k = 0; k < 13; k++) mt += m[k]; mt /= 13; for (int k = 0; k < 13; k++) vt += (m[k] - mt) * (m[k] - mt); vt /= 12;
		a->cellt[cy * a->mw + cx] = vt > 1.5f * sd * sd;
		a->cellv[cy * a->mw + cx] = v * lens_at(a->o.lens[1], cx * CELL + CELL / 2, cy * CELL + CELL / 2, w, a->h);
	}
}
static void update_mask(Astro *a)
{
	const int mw = a->mw, mh = a->mh, n = a->n, N = mw * mh; if (a->o.flags & (ASTRO_ALL_SKY | ASTRO_PLAIN)) return;
	rows(a, mh, 1, cell_rows, a);
	uint8_t *sky = calloc(N, 1), *seen = calloc(N, 1); int *stack = malloc(N * sizeof *stack), seeds = 0;
	if (a->drift < 1.5) return;   /* nothing has moved yet: nothing can be told apart, and nothing can smear */
	for (int i = 0; i < a->nst; i++) { const Star *s = &a->st[i]; if (!s->ok || s->seen < 3 || stands_still(a, s)) continue;
		int cx = (int) s->mx / CELL, cy = (int) s->my / CELL; if (cx < 0 || cy < 0 || cx >= mw || cy >= mh) continue; sky[cy * mw + cx] = 2; seeds++; }
	if (seeds < 3) { free(sky); free(seen); free(stack); return; }   /* no sky to speak of: keep what we had */
	/* grow from the stars through smooth cells whose level is close to the sky already found around them */
	for (int sweep = 0, changed = 1; sweep < 200 && changed; sweep++) { changed = 0;
		for (int k = 0; k < N; k++) { int i = sweep & 1 ? N - 1 - k : k; if (sky[i] || a->cellt[i]) continue; int cx = i % mw, cy = i / mw;
			/* three of the eight around must be sky already, or one of them a star: the front does not squeeze through a gap of
			 * one or two cells in an outline */
			int near = 0, seed = 0; for (int y = MAX(cy - 1, 0); y <= MIN(cy + 1, mh - 1); y++) for (int x = MAX(cx - 1, 0); x <= MIN(cx + 1, mw - 1); x++) { near += sky[y * mw + x] != 0; seed |= sky[y * mw + x] == 2; }
			if (near < 3 && !seed) continue;
			/* the sky on this side of the front against what lies beyond it, both averaged over what a 5x5 block holds of them:
			 * a faint step shows in the means long before it shows in one cell
			 * (beyond the front only cells that could be of the candidate's kind: an outline two cells further on is not its business) */
			float s = 0, t = 0, v = a->cellv[i], one = 3 * sqrtf((a->nb + a->na * MAX(v, 0.f)) / (128 * n) * 2) * 1.3f + .12f * fabsf(v); int c = 0, d = 0;
			for (int y = MAX(cy - 2, 0); y <= MIN(cy + 2, mh - 1); y++) for (int x = MAX(cx - 2, 0); x <= MIN(cx + 2, mw - 1); x++) { int k = y * mw + x; if (sky[k] == 1) { s += a->cellv[k]; c++; } else if (!sky[k] && !a->cellt[k] && fabsf(a->cellv[k] - v) < one) { t += a->cellv[k]; d++; } }
			if (c) { float loc = s / c, far = t / d, sd = sqrtf((a->nb + a->na * MAX(loc, 0.f)) / (128 * n) * (1.f / c + 1.f / d)) * 1.3f; if (fabsf(far - loc) > 4 * sd + .12f * fabsf(loc)) continue; }
			sky[i] = 1; changed = 1;
		}
	}
	/* small islands inside the sky are bright stars, planets, their trails: sky as well */
	for (int i = 0; i < N; i++) { if (sky[i] || seen[i]) continue; int top = 0, size = 0, edge = 0; stack[top++] = i; seen[i] = 1; int first = top - 1; (void) first;
		int *members = malloc(64 * sizeof *members);
		while (top) { int k = stack[--top], cx = k % mw, cy = k / mw; if (size < 64) members[size] = k; size++; if (cx == 0 || cy == 0 || cx == mw - 1 || cy == mh - 1) edge = 1;
			const int nb[4] = { k - 1, k + 1, k - mw, k + mw }, okk[4] = { cx > 0, cx < mw - 1, cy > 0, cy < mh - 1 }; for (int q = 0; q < 4; q++) if (okk[q] && !sky[nb[q]] && !seen[nb[q]]) { seen[nb[q]] = 1; stack[top++] = nb[q]; } }
		if (size <= 64 && !edge) for (int k = 0; k < size; k++) sky[members[k]] = 1; free(members);
	}
	if (getenv("ASTRO_TRACE")) { int t = 0, k1 = 0, k2 = 0; for (int i = 0; i < N; i++) { t += a->cellt[i]; k1 += sky[i] == 1; k2 += sky[i] == 2; } fprintf(stderr, "mask n %d: seeds %d textured %d grown %d seedcells %d\n", n, seeds, t, k1, k2); }
	/* a lamp is no planet: where a light stood still, the ground stays ground whatever surrounds it */
	for (int i = 0; i < a->nlights; i++) { int cx = (int) a->lights[i][0] / CELL, cy = (int) a->lights[i][1] / CELL; for (int y = MAX(cy - 2, 0); y <= MIN(cy + 2, mh - 1); y++) for (int x = MAX(cx - 2, 0); x <= MIN(cx + 2, mw - 1); x++) sky[y * mw + x] = 0; }
	int g = 0; for (int i = 0; i < N; i++) { a->ground[i] = !sky[i]; g += !sky[i]; } a->have_mask = 1; a->sky_part = 1 - (float) g / N;
	if (getenv("ASTRO_TRACE")) { char nm[256]; snprintf(nm, sizeof nm, "%s-%d.pgm", getenv("ASTRO_TRACE"), n); FILE *d = fopen(nm, "wb"); if (d) { fprintf(d, "P5 %d %d 3\n", mw, mh); for (int i = 0; i < N; i++) fputc(a->ground[i] + 2 * a->cellt[i], d); fclose(d); } }
	free(sky); free(seen); free(stack);
}

/* ---- adding a frame ---- */
typedef struct { Astro *a; const uint16_t *raw; long rejected; pthread_mutex_t lock; } AddJob;
static void ground_rows(void *ctx, int y0, int y1)
{
	AddJob *job = ctx; Astro *a = job->a; const int w = a->w;
	for (int y = y0; y < y1; y++) { float *g = a->gsum + (size_t) y * w; const uint16_t *r = job->raw + (size_t) y * w; for (int x = 0; x < w; x++) g[x] += r[x]; }
}
static void sky_rows(void *ctx, int y0, int y1)
{
	AddJob *job = ctx; Astro *a = job->a; const uint16_t *raw = job->raw; const int w = a->w, h = a->h, gw = a->gw, mw = a->mw; const float black = a->o.black;
	const float na = a->na, nb = a->nb, k2 = 30; const int nearest = a->o.flags & ASTRO_G_NEAREST, norej = a->o.flags & ASTRO_NO_REJECT; long rej = 0;
	for (int y = y0; y < y1; y++) {
		int cy = y / CELL; float fy = (y - cy * CELL) / (float) CELL; const float *x0 = a->gx + cy * gw, *x1 = x0 + gw, *yy0 = a->gy + cy * gw, *yy1 = yy0 + gw;
		float *sg = a->sg + (size_t) y * w; uint16_t *cg = a->cg + (size_t) y * w;
		for (int cx = 0; cx * CELL < w; cx++) {
			float ax = x0[cx] + (x1[cx] - x0[cx]) * fy, ay = yy0[cx] + (yy1[cx] - yy0[cx]) * fy, bx = x0[cx + 1] + (x1[cx + 1] - x0[cx + 1]) * fy, by = yy0[cx + 1] + (yy1[cx + 1] - yy0[cx + 1]) * fy;
			if (!(MIN(ax, bx) >= 4 && MAX(ax, bx) < w - 5 && MIN(ay, by) >= 4 && MAX(ay, by) < h - 5)) continue;
			if (a->ground[((int) ((ay + by) * .5f) / CELL) * mw + (int) ((ax + bx) * .5f) / CELL]) continue;
			float dx = (bx - ax) / CELL, dy = (by - ay) / CELL; int xe = MIN(CELL, w - cx * CELL); float *s = sg + cx * CELL; uint16_t *c = cg + cx * CELL;
			for (int k = 0; k < xe; k++) {
				float sx = ax + k * dx, sy = ay + k * dy, u = (sx + sy) * .5f - .5f, v = (sx - sy) * .5f - .5f, val;
				if (nearest) { int iu = (int) (u + .5f), iv = (int) floorf(v + .5f); val = raw[(size_t) (iu - iv) * w + iu + iv + 1]; }
				else { int iu = (int) u, iv = (int) floorf(v); float fu = u - iu, fv = v - iv; const uint16_t *p = raw + (size_t) (iu - iv) * w + iu + iv + 1;
					val = (p[0] * (1 - fu) + p[w + 1] * fu) * (1 - fv) + (p[1 - w] * (1 - fu) + p[2] * fu) * fv; }
				val -= black; float m = s[k], n = c[k];
				if (n >= 3 && !norej) { float e = val * n - m - MAX(m, 0.f); if (e > 0 && e * e > k2 * (n + 1) * (na * MAX(m, 0.f) + nb * n)) { rej++; continue; } }
				s[k] = m + val; c[k] = n + 1;
			}
		}
	}
	/* red and blue: half the grid, nearest site of the colour */
	const int hw = a->hw;
	for (int j = y0 / 2; j < y1 / 2; j++) {
		float yc = 2 * j + .5f; int cy = (int) yc / CELL; float fy = (yc - cy * CELL) / CELL; const float *x0 = a->gx + cy * gw, *x1 = x0 + gw, *yy0 = a->gy + cy * gw, *yy1 = yy0 + gw;
		float *sr = a->sr + (size_t) j * hw, *sb = a->sb + (size_t) j * hw; uint16_t *cr = a->cr + (size_t) j * hw, *cb = a->cb + (size_t) j * hw;
		for (int cx = 0; cx * CELL < w; cx++) {
			float ax = x0[cx] + (x1[cx] - x0[cx]) * fy, ay = yy0[cx] + (yy1[cx] - yy0[cx]) * fy, bx = x0[cx + 1] + (x1[cx + 1] - x0[cx + 1]) * fy, by = yy0[cx + 1] + (yy1[cx + 1] - yy0[cx + 1]) * fy;
			if (!(MIN(ax, bx) >= 4 && MAX(ax, bx) < w - 5 && MIN(ay, by) >= 4 && MAX(ay, by) < h - 5)) continue;
			if (a->ground[((int) ((ay + by) * .5f) / CELL) * mw + (int) ((ax + bx) * .5f) / CELL]) continue;
			float dx = (bx - ax) / CELL, dy = (by - ay) / CELL; int i0 = cx * CELL / 2, ie = MIN(CELL / 2, hw - i0);
			for (int k = 0; k < ie; k++) {
				float sx = ax + (2 * k + .5f) * dx, sy = ay + (2 * k + .5f) * dy; int rx = (int) (sx * .5f + .5f) * 2, ry = (int) (sy * .5f + .5f) * 2, qx = (int) (sx * .5f) * 2 + 1, qy = (int) (sy * .5f) * 2 + 1;
				float val = raw[(size_t) ry * w + rx] - black, m = sr[i0 + k], n = cr[i0 + k], e;
				if (n >= 3 && !norej && (e = val * n - m - MAX(m, 0.f)) > 0 && e * e > k2 * (n + 1) * (na * MAX(m, 0.f) + nb * n)) rej++; else { sr[i0 + k] = m + val; cr[i0 + k] = n + 1; }
				val = raw[(size_t) qy * w + qx] - black; m = sb[i0 + k]; n = cb[i0 + k];
				if (n >= 3 && !norej && (e = val * n - m - MAX(m, 0.f)) > 0 && e * e > k2 * (n + 1) * (na * MAX(m, 0.f) + nb * n)) rej++; else { sb[i0 + k] = m + val; cb[i0 + k] = n + 1; }
			}
		}
	}
	pthread_mutex_lock(&job->lock); job->rejected += rej; pthread_mutex_unlock(&job->lock);
}

/* Refine the distortion. With a wrong k1 the stars near the corners run ahead of or behind the fitted rotation, more so
 * the further the sky has turned. Nine values around the one in use are tried on every frame against the gathered star
 * positions, their misfit is summed over twelve frames, and k1 moves most of the way to the best. */
#define K1_STEP .01f
static void refine_k1(Astro *a)
{
	if (a->o.fit_k1 < 0 || a->drift < 8 || a->matched < 8) return;
	double (*refs)[3] = malloc(a->nst * sizeof *refs), (*pix)[2] = malloc(a->nst * sizeof *pix); int ok0[MAX_STARS];
	for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; ok0[i] = s->ok; pix[i][0] = s->x0; pix[i][1] = s->y0; if (s->seen > 4) pixel_of(a, a->k1, s->ray, &pix[i][0], &pix[i][1]); }   /* where it was in the first frame: a measurement, whatever k1 is */
	for (int c = 0; c < 9; c++) { float k = a->k1 + (c - 4) * K1_STEP, rms; double R[9]; memcpy(R, a->R, sizeof R);
		for (int i = 0; i < a->nst; i++) { ray_of(a, k, pix[i][0], pix[i][1], refs[i]); a->st[i].ok = ok0[i]; }
		int in = fit_rotation(a, k, R, &rms, 0, refs); a->k1cost[c] += in >= a->matched * 3 / 4 ? rms * rms : 9; }
	for (int i = 0; i < a->nst; i++) a->st[i].ok = ok0[i];
	if (++a->k1n >= 12) {
		int b = 4; for (int c = 0; c < 9; c++) if (a->k1cost[c] < a->k1cost[b] * .995) b = c;
		float off = b - 4; if (b > 0 && b < 8) { double l = a->k1cost[b - 1], m = a->k1cost[b], r = a->k1cost[b + 1], d = l - 2 * m + r; if (d > 1e-12) off += .5 * (l - r) / d; }
		float k = CLAMP(a->k1 + .8f * off * K1_STEP, -.15f, .15f); memset(a->k1cost, 0, sizeof a->k1cost); a->k1n = 0;
		if (fabsf(k - a->k1) > 2e-4f) { /* the same star positions in the new terms */
			for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; ray_of(a, k, pix[i][0], pix[i][1], s->ray); for (int j = 0; j < 3; j++) s->acc[j] = s->ray[j] * s->seen; }
			a->k1 = k; float rms; fit_rotation(a, a->k1, a->R, &rms, 0, NULL); }
	}
	free(refs); free(pix);
}

int astro_add(Astro *a, uint16_t *raw, double exposure, double gain)
{
	if (a->finished) return -1; double t0 = now_ms(); const int plain = a->o.flags & ASTRO_PLAIN; if (a->n) a->seconds += exposure; a->eg += exposure * gain;
	a->na = a->o.noise_a * gain; a->nb = a->o.noise_b + a->o.noise_c * gain * gain;
	if (a->o.phase_pixels) { void *c[2] = { a, raw }; rows(a, a->h, 32, repair_phase, c); }
	repair_list(a, raw, 0);
	/* ground first: its sum also shows the hot pixels, which must be out before the stars are measured and the sky gets this frame */
	AddJob job = { a, raw, 0, PTHREAD_MUTEX_INITIALIZER }; a->n++; rows(a, a->h, 1, ground_rows, &job);
	if (!(a->o.flags & ASTRO_NO_HOT) && (a->n & (a->n - 1)) == 0) { int from = hot_scan(a); repair_list(a, raw, from); }
	int sky = 0;
	if (!plain) {
		if (a->n == 1) { Found *f = malloc(MAX_STARS * sizeof *f); int n = detect(a, raw, f, MAX_STARS); stars_from(a, f, n); free(f); mat_id(a->R); mat_id(a->Rvel); sky = 1; a->matched = n; a->rms = 0; }
		else {
			double R[9]; mat_mul(a->Rvel, a->R, R); int n = track(a, raw, R, 2), in = n ? fit_rotation(a, a->k1, R, &a->rms, 1, NULL) : 0;
			if (in < MAX(3, a->nst / 8) && a->nst >= 3) { /* lost: look wider, from where we last knew */
				memcpy(R, a->R, sizeof R); if (reacquire(a, raw, R)) { n = track(a, raw, R, 3); in = n ? fit_rotation(a, a->k1, R, &a->rms, 1, NULL) : 0; }
			}
			if (in >= 3 || (in >= 2 && a->nst < 6)) {
				double Rt[9], d[9]; mat_t(a->R, Rt); mat_mul(R, Rt, d);
				/* the step from frame to frame is the same all night: average it, so that the noise of one fit does not throw the next search */
				if (a->aligned > 2 && !a->coast) { for (int i = 0; i < 9; i++) a->Rvel[i] = .8 * a->Rvel[i] + .2 * d[i]; double om[3] = { (a->Rvel[7] - a->Rvel[5]) / 2, (a->Rvel[2] - a->Rvel[6]) / 2, (a->Rvel[3] - a->Rvel[1]) / 2 }; rodrigues(om, a->Rvel); } else if (!a->coast) memcpy(a->Rvel, d, sizeof d);
				memcpy(a->R, R, sizeof R); a->matched = in; a->coast = 0; sky = 1;
				for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; if (!s->ok) { s->lost++; continue; } double m[3], b[3]; ray_of(a, a->k1, s->mx, s->my, m); rot_t(R, m, b); for (int j = 0; j < 3; j++) s->acc[j] += b[j]; s->seen++; s->lost = 0;
					double l = sqrt(s->acc[0] * s->acc[0] + s->acc[1] * s->acc[1] + s->acc[2] * s->acc[2]); if (s->seen > 4) for (int j = 0; j < 3; j++) s->ray[j] = s->acc[j] / l; }
			} else if (a->aligned > 3 && a->coast < 30) { /* a cloud: the sky goes on turning as it did */
				mat_mul(a->Rvel, a->R, a->R); a->coast++; a->matched = 0; sky = 1;
			} else a->matched = 0;
			if (sky) { /* the largest movement anywhere in the picture: about the pole the centre may stand still */
				float d = 0; for (int j = 0; j < 9; j++) { float m = moved(a, (j % 3) * (a->w - 1) * .5f, (j / 3) * (a->h - 1) * .5f); if (m < 1e8f) d = MAX(d, m); } a->drift = d;
				if (a->drift > 3) for (int i = 0; i < a->nst; i++) { Star *s = &a->st[i]; int still = s->lost && stands_still(a, s); if (still && a->nlights < 64) { a->lights[a->nlights][0] = s->x0; a->lights[a->nlights++][1] = s->y0; }
					if (s->lost > 20 || (s->lost > 6 && s->seen < 3) || still) { *s = a->st[--a->nst]; i--; } } }
		}
	}
	if (sky) {
		if (a->n >= 4 && (a->n & (a->n - 1)) == 0) update_mask(a);
		refine_k1(a);
		build_grid(a); rows(a, a->h, CELL, sky_rows, &job); a->rejected += job.rejected; a->aligned++;
	}
	a->ms_last = now_ms() - t0; a->ms_sum += a->ms_last; return 0;
}

/* ---- life ---- */
Astro *astro_new(int w, int h, const AstroOptions *opt)
{
	Astro *a = calloc(1, sizeof *a); if (!a) return NULL; if (opt) a->o = *opt; a->w = w; a->h = h; a->hw = w / 2; a->hh = h / 2;
	AstroOptions *o = &a->o; if (o->black <= 0) o->black = 64.4f; if (o->focal_px <= 0) o->focal_px = 3250; if (o->threads <= 0) o->threads = 4; if (o->gradient == 0) o->gradient = .85f; if (o->gradient < 0) o->gradient = 0;
	if (o->noise_a <= 0) { o->noise_a = .688f; o->noise_b = .64f; o->noise_c = 1.68f; }
	if (!o->lens[0] && !o->lens[1] && !o->lens[2] && w == 4208 && h == 3120 && !(o->flags & ASTRO_NO_LENS)) for (int c = 0; c < 3; c++) o->lens[c] = CAL_LSC_DAY[c];   /* the rear camera under a daylight-like sky */
	if (o->wb_r <= 0) o->wb_r = 1 / CAL_WHITE_DAY[0]; if (o->wb_b <= 0) o->wb_b = 1 / CAL_WHITE_DAY[1]; if (!o->matrix) o->matrix = CAL_DAY;
	memcpy(a->matrix, o->matrix, sizeof a->matrix); o->matrix = a->matrix; for (int c = 0; c < 3; c++) if (o->lens[c]) { memcpy(a->lens[c], o->lens[c], sizeof a->lens[c]); o->lens[c] = a->lens[c]; }   /* the caller's tables may change with the next photo */
	a->k1 = o->k1; a->mw = (w + CELL - 1) / CELL; a->mh = (h + CELL - 1) / CELL; a->gw = a->mw + 1; a->gh = a->mh + 1;
	size_t n = (size_t) w * h, q = (size_t) a->hw * a->hh; const int plain = o->flags & ASTRO_PLAIN;
	/* w and h must be multiples of 16 for the cells: the sums are padded instead of every loop being guarded */
	size_t pad = (size_t) a->mw * CELL * (a->mh * CELL + 1);
	a->gsum = calloc(MAX(n, pad), sizeof(float)); a->st = calloc(MAX_STARS, sizeof(Star)); a->badbit = calloc(n / 8 + 1, 1);
	a->ground = calloc((size_t) a->mw * a->mh, 1); a->cellv = calloc((size_t) a->mw * a->mh, sizeof(float)); a->cellt = calloc((size_t) a->mw * a->mh, 1);
	a->gx = calloc((size_t) a->gw * a->gh, sizeof(float)); a->gy = calloc((size_t) a->gw * a->gh, sizeof(float));
	int ok = a->gsum && a->st && a->badbit && a->ground && a->cellv && a->cellt && a->gx && a->gy;
	if (!plain) { a->sg = calloc(n, sizeof(float)); a->cg = calloc(n, 2); a->sr = calloc(q, sizeof(float)); a->sb = calloc(q, sizeof(float)); a->cr = calloc(q, 2); a->cb = calloc(q, 2); ok = ok && a->sg && a->cg && a->sr && a->sb && a->cr && a->cb; }
	if (!ok) { astro_free(a); return NULL; }
	for (int i = 0; i < o->ndefects; i++) if (o->defects[i] < n) bad_add(a, o->defects[i]); a->nlist = a->nbad; o->defects = NULL;
	if (o->glow && o->glow_w > 0 && o->glow_h > 0) { a->glow = malloc((size_t) o->glow_w * o->glow_h * sizeof(float)); if (a->glow) memcpy(a->glow, o->glow, (size_t) o->glow_w * o->glow_h * sizeof(float)); } o->glow = NULL;
	mat_id(a->R); mat_id(a->Rvel); a->sky_part = 0; return a;
}
void astro_free(Astro *a)
{
	if (!a) return; free(a->gsum); free(a->sg); free(a->sr); free(a->sb); free(a->cg); free(a->cr); free(a->cb); free(a->st); free(a->badbit); free(a->bad);
	free(a->ground); free(a->cellv); free(a->cellt); free(a->gx); free(a->gy); free(a->glow); free(a);
}
void astro_status(const Astro *a, AstroStatus *s)
{
	double ang = acos(CLAMP((a->R[0] + a->R[4] + a->R[8] - 1) / 2, -1., 1.));
	*s = (AstroStatus) { a->n, a->aligned, a->nst, a->matched, a->rms, a->drift, a->seconds > 0 ? ang / a->seconds / SIDEREAL : 0, a->k1, a->sky_part, a->hot, a->rejected, a->ms_last, a->n ? a->ms_sum / a->n : 0 };
}

static uint8_t g_gamma[4097];
static void gamma_init(void) { if (g_gamma[4096]) return; for (int i = 0; i <= 4096; i++) { float v = i / 4096.f; v *= v; v = v <= .0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - .055f; g_gamma[i] = (uint8_t) lrintf(CLAMP(v, 0.f, 1.f) * 255); } }
static inline uint8_t to8(float v) { return g_gamma[(int) (sqrtf(CLAMP(v, 0.f, 1.f)) * 4096.f)]; }

void astro_preview(Astro *a, uint8_t *rgb, int pw, int ph)
{ /* means of sparse samples; the sky sum where it has data, else the ground sum */
	const int w = a->w, h = a->h, n = MAX(a->n, 1); float *v = malloc((size_t) pw * ph * 3 * sizeof *v), *lum = malloc((size_t) pw * ph * sizeof *lum); gamma_init();
	const float wr = a->o.wb_r, wb = a->o.wb_b;
	for (int py = 0; py < ph; py++) for (int px = 0; px < pw; px++) {
		int x0 = (int) ((long) px * w / pw) & ~1, x1 = (int) ((long) (px + 1) * w / pw) & ~1, y0 = (int) ((long) py * h / ph) & ~1, y1 = (int) ((long) (py + 1) * h / ph) & ~1, sx = MAX(2, (x1 - x0) / 8 & ~1), sy = MAX(2, (y1 - y0) / 8 & ~1);
		double s[3] = { 0 }, c[3] = { 0 }, f[3] = { 0 }; int fc = 0;
		for (int y = y0; y < y1 - 1; y += sy) for (int x = x0; x < x1 - 1; x += sx) {
			const float *g = a->gsum + (size_t) y * w + x; f[0] += g[0]; f[1] += (g[1] + g[w]) * .5f; f[2] += g[w + 1]; fc++;
			if (a->sg) { size_t k = (size_t) y * w + x, q = (size_t) (y / 2) * a->hw + x / 2; s[1] += a->sg[k]; c[1] += a->cg[k]; s[0] += a->sr[q]; c[0] += a->cr[q]; s[2] += a->sb[q]; c[2] += a->cb[q]; }
		}
		float *o = v + ((size_t) py * pw + px) * 3; int sky = a->sg && c[0] > 0 && c[1] > 0 && c[2] > 0 && (!a->have_mask || !a->ground[(MIN((y0 + y1) / 2, h - 1) / CELL) * a->mw + MIN((x0 + x1) / 2, w - 1) / CELL]);
		for (int k = 0; k < 3; k++) o[k] = sky ? s[k] / c[k] : fc ? f[k] / fc / n - a->o.black : 0;
		o[0] *= wr * lens_at(a->o.lens[0], (x0 + x1) / 2, (y0 + y1) / 2, w, h); o[1] *= lens_at(a->o.lens[1], (x0 + x1) / 2, (y0 + y1) / 2, w, h); o[2] *= wb * lens_at(a->o.lens[2], (x0 + x1) / 2, (y0 + y1) / 2, w, h);
		lum[(size_t) py * pw + px] = o[0] + 2 * o[1] + o[2];
	}
	size_t np = (size_t) pw * ph; float *t = malloc(np * sizeof *t); memcpy(t, lum, np * sizeof *t); qsort(t, np, sizeof *t, cmp_f);
	/* the darkest tenth just above black, the middle of the picture a dim grey, the brightest places short of white */
	float lo = t[np / 10], med = t[np / 2], hi = t[np - 1 - np / 400], black = lo - (hi - lo) * .01f, k = MIN(.05f / MAX(med - black, 1e-4f), .9f / MAX(hi - black, 1e-4f)); free(t);
	for (size_t i = 0; i < np; i++) for (int c = 0; c < 3; c++) rgb[i * 3 + c] = to8((v[i * 3 + c] * 4 - black) * k);
	free(v); free(lum);
}

/* ---- finishing ---- */
/* cubic surface: 1 x y xx xy yy xxx xxy xyy yyy on -1..1 */
static void basis(float x, float y, double *b) { b[0] = 1; b[1] = x; b[2] = y; b[3] = x * x; b[4] = x * y; b[5] = y * y; b[6] = x * x * x; b[7] = x * x * y; b[8] = x * y * y; b[9] = y * y * y; }
static int fit_surface(const float *x, const float *y, const float *v, uint8_t *use, int n, double *c)
{
	for (int pass = 0; pass < 3; pass++) {
		double A[10][11]; memset(A, 0, sizeof A); int m = 0;
		for (int i = 0; i < n; i++) if (use[i]) { double b[10]; basis(x[i], y[i], b); for (int j = 0; j < 10; j++) { for (int k = 0; k < 10; k++) A[j][k] += b[j] * b[k]; A[j][10] += b[j] * v[i]; } m++; }
		if (m < 30) { memset(c, 0, 80); double s = 0; int q = 0; for (int i = 0; i < n; i++) if (use[i]) { s += v[i]; q++; } c[0] = q ? s / q : 0; return q; }
		for (int j = 0; j < 10; j++) A[j][j] += 1e-9 * m;
		for (int j = 0; j < 10; j++) { int p = j; for (int k = j + 1; k < 10; k++) if (fabs(A[k][j]) > fabs(A[p][j])) p = k; for (int k = 0; k < 11; k++) { double t = A[j][k]; A[j][k] = A[p][k]; A[p][k] = t; }
			for (int k = j + 1; k < 10; k++) { double f = A[k][j] / A[j][j]; for (int q = j; q < 11; q++) A[k][q] -= f * A[j][q]; } }
		for (int j = 9; j >= 0; j--) { double s = A[j][10]; for (int k = j + 1; k < 10; k++) s -= A[j][k] * c[k]; c[j] = s / A[j][j]; }
		if (pass == 2) return m;
		double ss = 0; for (int i = 0; i < n; i++) if (use[i]) { double b[10], p = 0; basis(x[i], y[i], b); for (int j = 0; j < 10; j++) p += c[j] * b[j]; ss += (v[i] - p) * (v[i] - p); }
		double lim = 2.5 * sqrt(ss / m); for (int i = 0; i < n; i++) if (use[i]) { double b[10], p = 0; basis(x[i], y[i], b); for (int j = 0; j < 10; j++) p += c[j] * b[j]; if (fabs(v[i] - p) > lim) use[i] = 0; }
	}
	return 0;
}
static float surface(const double *c, float x, float y) { double b[10], p = 0; basis(x, y, b); for (int j = 0; j < 10; j++) p += c[j] * b[j]; return p; }

typedef struct {
	Astro *a; uint8_t *rgb; float *linear; float *gg;          /* green of the ground at every pixel */
	uint8_t *fb; float *fs, *fg;                                           /* per cell: sky and ground level where the outline runs, else HOLE */
	double poly[3][10]; float bg0[3], ped[3], gain, clip; int have_sky;
	float *sure;                                                           /* without sky, per cell: how far the light there is beyond doubt, 0 to 1 */
} Fin;

static void norm_rows(void *ctx, int y0, int y1)
{
	Astro *a = ctx; const int w = a->w, hw = a->hw; const float inv = 1.f / a->n, bl = a->o.black;
	/* where the sky sum has a quarter of the frames or fewer (beside the ground, at the edges it left) the plain sum is the
	 * better picture: a little trail against a lot of noise */
	const int few = a->aligned / 4;
	float *dk = a->glow ? malloc(w * sizeof *dk) : NULL; const float eg = a->eg / a->n;
	for (int y = y0; y < y1; y++) { float *g = a->gsum + (size_t) y * w; for (int x = 0; x < w; x++) g[x] = g[x] * inv - bl;
		if (dk) { /* the dark signal of this row, between the centres of the cells */
			const int gw = a->o.glow_w, gh = a->o.glow_h; float fy = (y - 31.5f) / 64; int iy = CLAMP((int) floorf(fy), 0, gh - 2); fy = CLAMP(fy - iy, 0.f, 1.f); if (gh < 2) { iy = 0; fy = 0; }
			for (int x = 0; x < w; x++) { float fx = (x - 31.5f) / 64; int ix = CLAMP((int) floorf(fx), 0, gw - 2); fx = CLAMP(fx - ix, 0.f, 1.f); const float *q = a->glow + iy * gw + ix; const float *q2 = gh < 2 ? q : q + gw; dk[x] = ((q[0] * (1 - fx) + q[1] * fx) * (1 - fy) + (q2[0] * (1 - fx) + q2[1] * fx) * fy) * eg; g[x] -= dk[x]; } }
		if (!a->sg) continue; float *s = a->sg + (size_t) y * w; const uint16_t *c = a->cg + (size_t) y * w; for (int x = 0; x < w; x++) s[x] = c[x] > few ? s[x] / c[x] - (dk ? dk[x] : 0) : HOLE;
		if (y & 1) continue; float *r = a->sr + (size_t) (y / 2) * hw, *b = a->sb + (size_t) (y / 2) * hw; const uint16_t *cr = a->cr + (size_t) (y / 2) * hw, *cb = a->cb + (size_t) (y / 2) * hw;
		for (int x = 0; x < hw; x++) { float k = dk ? dk[2 * x] : 0; r[x] = cr[x] > few ? r[x] / cr[x] - k : HOLE; b[x] = cb[x] > few ? b[x] / cb[x] - k : HOLE; } }
	free(dk);
}
static void green_rows(void *ctx, int y0, int y1)
{ /* green of the ground at red and blue sites: along the direction in which it changes less */
	Fin *f = ctx; Astro *a = f->a; const int w = a->w, h = a->h;
	for (int y = y0; y < y1; y++) { const float *m = a->gsum + (size_t) y * w; float *g = f->gg + (size_t) y * w;
		for (int x = 0; x < w; x++) { if ((x ^ y) & 1) { g[x] = m[x]; continue; } if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) { g[x] = m[x ? x - 1 : 1]; continue; }
			float l = m[x - 1], r = m[x + 1], u = m[x - w], d = m[x + w], dh = fabsf(l - r) + fabsf(2 * m[x] - m[x - 2] - m[x + 2]) * .5f, dv = fabsf(u - d) + fabsf(2 * m[x] - m[x - 2 * w] - m[x + 2 * w]) * .5f;
			float gh = (l + r) * .5f + (2 * m[x] - m[x - 2] - m[x + 2]) * .25f, gv = (u + d) * .5f + (2 * m[x] - m[x - 2 * w] - m[x + 2 * w]) * .25f, wv = dh + 1e-3f, wh = dv + 1e-3f;
			g[x] = (gh * wh * wh + gv * wv * wv) / (wh * wh + wv * wv); }
	}
}
static void chroma_rows(void *ctx, int y0, int y1)
{ /* red and blue of the sky as differences from green, after lens and white balance */
	Astro *a = ctx; const int w = a->w, hw = a->hw;
	for (int j = y0; j < y1; j++) for (int i = 0; i < hw; i++) {
		const float *g = a->sg + (size_t) 2 * j * w + 2 * i; float s = 0; int c = 0; if (g[0] > HOLE / 2) { s += g[0]; c++; } if (g[1] > HOLE / 2) { s += g[1]; c++; } if (g[w] > HOLE / 2) { s += g[w]; c++; } if (g[w + 1] > HOLE / 2) { s += g[w + 1]; c++; }
		float *r = a->sr + (size_t) j * hw + i, *b = a->sb + (size_t) j * hw + i; if (!c || *r < HOLE / 2 || *b < HOLE / 2) { *r = *b = HOLE; continue; }
		float x = 2 * i + .5f, y = 2 * j + .5f, gl = s / c * lens_at(a->o.lens[1], x, y, w, a->h);
		*r = *r * a->o.wb_r * lens_at(a->o.lens[0], x, y, w, a->h) - gl; *b = *b * a->o.wb_b * lens_at(a->o.lens[2], x, y, w, a->h) - gl;
	}
}
static void smooth_plane(float *p, int w, int h, float *tmp)
{ /* 1 2 1 both ways, holes left out */
	memcpy(tmp, p, (size_t) w * h * sizeof *p);
	for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) { const float *t = tmp + (size_t) y * w + x; if (*t < HOLE / 2) continue; float s = 0, c = 0;
		for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) { float v = t[dy * w + dx], k = (2 - abs(dx)) * (2 - abs(dy)); if (v > HOLE / 2) { s += v * k; c += k; } } p[(size_t) y * w + x] = s / c; }
}

/* ground colour at a pixel: red and blue follow green */
static inline void ground_rgb(const Astro *a, const float *gg, int x, int y, float *o)
{
	const int w = a->w; x = x < 2 ? x + 2 : x > w - 3 ? x - 2 : x; y = y < 2 ? y + 2 : y > a->h - 3 ? y - 2 : y;
	const float *m = a->gsum + (size_t) y * w + x, *g = gg + (size_t) y * w + x; float G = g[0], h = ((m[-1] - g[-1]) + (m[1] - g[1])) * .5f, v = ((m[-w] - g[-w]) + (m[w] - g[w])) * .5f, d = ((m[-w - 1] - g[-w - 1]) + (m[-w + 1] - g[-w + 1]) + (m[w - 1] - g[w - 1]) + (m[w + 1] - g[w + 1])) * .25f;
	o[1] = G; if (!(y & 1)) { if (!(x & 1)) { o[0] = m[0]; o[2] = G + d; } else { o[0] = G + h; o[2] = G + v; } } else { if (x & 1) { o[2] = m[0]; o[0] = G + d; } else { o[2] = G + h; o[0] = G + v; } }
}
static void out_rows(void *ctx, int y0, int y1)
{
	Fin *f = ctx; Astro *a = f->a; const int w = a->w, h = a->h, hw = a->hw, hh = a->hh, crop = a->o.crop, ow = w - 2 * crop, mw = a->mw; const float *M = a->o.matrix, grad = a->o.gradient;
	float *lens = malloc(3 * w * sizeof *lens);
	for (int y = y0 + crop; y < y1 + crop; y++) {
		for (int c = 0; c < 3; c++) for (int x = 0; x < w; x++) lens[c * w + x] = a->o.lens[c] ? lens_at(a->o.lens[c], x, y, w, h) : 1;
		float Y = 2.f * y / (h - 1) - 1; double pc[3][4];   /* the surface along this row: a cubic in x */
		for (int c = 0; c < 3; c++) { const double *p = f->poly[c]; pc[c][0] = p[0] + p[2] * Y + p[5] * Y * Y + p[9] * Y * Y * Y; pc[c][1] = p[1] + p[4] * Y + p[8] * Y * Y; pc[c][2] = p[3] + p[7] * Y; pc[c][3] = p[6]; }
		uint8_t *o = f->rgb + (size_t) (y - crop) * ow * 3; float *lin = f->linear ? f->linear + (size_t) (y - crop) * ow * 3 : NULL;
		for (int x = crop; x < w - crop; x++, o += 3) {
			int cell = (y / CELL) * mw + x / CELL, ground = a->ground[cell]; float v[3];
			if (f->fs && f->fs[cell] > HOLE / 2) { /* the outline runs through this cell: decide by the pixel's own level */
				int bx = f->fb[cell], xc = CLAMP(x, bx / 2, w - bx / 2), yc = CLAMP(y, bx / 2, h - bx / 2); const float *m = a->gsum + (size_t) (yc - bx / 2) * w + xc - bx / 2; float s = 0; for (int j = 0; j < bx; j++, m += w) for (int i = 0; i < bx; i++) s += m[i];
				float p = s / (bx * bx) * lens[w + x], ls = f->fs[cell], lg = f->fg[cell]; ground = (p - ls) * (lg > ls ? 1 : -1) > .4f * fabsf(lg - ls);
			}
			int sky = !ground && f->have_sky, from_sum = sky && a->sg && a->sg[(size_t) y * w + x] > HOLE / 2;
			if (from_sum) {
				float g = a->sg[(size_t) y * w + x] * lens[w + x], hx = (x - .5f) * .5f, hy = (y - .5f) * .5f; int ix = CLAMP((int) hx, 0, hw - 2), iy = CLAMP((int) hy, 0, hh - 2); float fx = CLAMP(hx - ix, 0.f, 1.f), fy = CLAMP(hy - iy, 0.f, 1.f);
				const float *r = a->sr + (size_t) iy * hw + ix, *b = a->sb + (size_t) iy * hw + ix; float wt[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy }, sr = 0, sb = 0, sw = 0; const int of[4] = { 0, 1, hw, hw + 1 };
				for (int k = 0; k < 4; k++) if (r[of[k]] > HOLE / 2) { sr += r[of[k]] * wt[k]; sb += b[of[k]] * wt[k]; sw += wt[k]; }
				if (sw > 0) { v[0] = g + sr / sw; v[1] = g; v[2] = g + sb / sw; } else from_sum = 0;
			}
			if (!from_sum) { ground_rgb(a, f->gg, x, y, v); v[0] *= lens[x] * a->o.wb_r; v[1] *= lens[w + x]; v[2] *= lens[2 * w + x] * a->o.wb_b; }
			{ /* A saturated sample knows only that there was more light than it holds. After white balance and lens gains the
			   * clipped channels stand apart, red and blue above green: magenta. So, by the mean of the frames at each colour
			   * site: where green comes near the clip level it is lifted to the lesser of red and blue at least (it cannot
			   * have been less than neutral); where two of the three do, the pixel goes over to white. One channel alone at the
			   * limit, a red neon tube, keeps its colour. */
				const float clip = f->clip, r0 = v[0] / (lens[x] * a->o.wb_r), g0 = v[1] / lens[w + x], b0 = v[2] / (lens[2 * w + x] * a->o.wb_b), hi = MAX(r0, MAX(g0, b0)), lo = MIN(r0, MIN(g0, b0)), mid = r0 + g0 + b0 - hi - lo;
				if (hi > .75f * clip) {
					float tg = CLAMP((g0 - .75f * clip) / (.2f * clip), 0.f, 1.f), t = CLAMP((mid - .75f * clip) / (.2f * clip), 0.f, 1.f); tg = tg * tg * (3 - 2 * tg); t = t * t * (3 - 2 * t);
					v[1] += (MAX(v[1], MIN(v[0], v[2])) - v[1]) * tg;
					float top = MAX(v[0], MAX(v[1], v[2])); top += (MAX(top, 4 / f->gain) - top) * t; for (int c = 0; c < 3; c++) v[c] += (top - v[c]) * t; }
			}
			if (sky) { float X = 2.f * x / (w - 1) - 1; for (int c = 0; c < 3; c++) { float bg = ((pc[c][3] * X + pc[c][2]) * X + pc[c][1]) * X + pc[c][0]; v[c] += f->ped[c] - grad * bg - (1 - grad) * f->bg0[c]; } }
			/* the ground moves with the general level of the sky, so that the two keep their relation; only the gradient is the sky's own */
			else if (f->have_sky) for (int c = 0; c < 3; c++) v[c] += f->ped[c] - f->bg0[c];
			if (lin) { lin[0] = v[0]; lin[1] = v[1]; lin[2] = v[2]; lin += 3; }
			if (f->sure) { /* light no stronger than the doubt about the black level has no colour: white balance made it purple */
				float cx = CLAMP((x + .5f) / CELL - .5f, 0.f, mw - 1.001f), cy = CLAMP((y + .5f) / CELL - .5f, 0.f, a->mh - 1.001f); int ix = cx, iy = cy; cx -= ix; cy -= iy; const float *q = f->sure + (size_t) iy * mw + ix;
				float t = (q[0] * (1 - cx) + q[1] * cx) * (1 - cy) + (q[mw] * (1 - cx) + q[mw + 1] * cx) * cy, l = .25f * v[0] + .5f * v[1] + .25f * v[2]; t = MAX(t, l * l / (l * l + 70)); /* a lamp in the dark keeps its own */ for (int c = 0; c < 3; c++) v[c] = l + (v[c] - l) * t;
			}
			float r = v[0] * f->gain, g = v[1] * f->gain, b = v[2] * f->gain, L = MAX(r, MAX(g, b));
			if (L > .4f) { float k = (.4f + .6f * (1 - expf(-(L - .4f) / .6f))) / L; r *= k; g *= k; b *= k; }   /* bright stars roll off with their colour */
			o[0] = to8(M[0] * r + M[1] * g + M[2] * b); o[1] = to8(M[3] * r + M[4] * g + M[5] * b); o[2] = to8(M[6] * r + M[7] * g + M[8] * b);
		}
	}
	free(lens);
}

int astro_finish(Astro *a, uint8_t *rgb, float *linear)
{
	if (a->finished || !a->n) return -1; a->finished = 1; gamma_init();
	const int w = a->w, h = a->h, hw = a->hw, hh = a->hh, mw = a->mw, mh = a->mh, N = mw * mh; Fin f = { a, rgb, linear }; int ret = -1;
	/* last look for hot pixels and for the outline of the ground, while the sums are still sums */
	if (!(a->o.flags & ASTRO_NO_HOT)) hot_scan(a);
	if (a->aligned && a->drift >= 1.5) update_mask(a); if (!(a->o.flags & ASTRO_ALL_SKY) && (!a->aligned || !a->have_mask)) memset(a->ground, 1, N);   /* the sky did not move or was not followed: the plain sum is the picture */
	if (getenv("ASTRO_DEBUG")) { FILE *d = fopen(getenv("ASTRO_DEBUG"), "wb"); if (d) { fprintf(d, "P5 %d %d 1\n", mw, mh); fwrite(a->ground, 1, N, d); fclose(d); } }
	if (!a->have_mask) rows(a, mh, 1, cell_rows, a);
	rows(a, h, 2, norm_rows, a); free(a->cg); free(a->cr); free(a->cb); a->cg = a->cr = a->cb = NULL;
	for (int i = 0; i < a->nbad; i++) { int y = a->bad[i] / w, x = a->bad[i] % w; if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) continue; float *p = a->gsum + (size_t) y * w + x; *p = RINGF(p, w); }
	f.gg = malloc((size_t) w * h * sizeof(float)); if (!f.gg) return -1; rows(a, h, 1, green_rows, &f);

	int nsky = 0; for (int i = 0; i < N; i++) nsky += !a->ground[i]; f.have_sky = a->sg && a->aligned && nsky > N / 50;
	float sigma = 1, glevel = 0; f.gain = 0;
	if (f.have_sky) {
		rows(a, hh, 1, chroma_rows, a); float *tmp = malloc((size_t) hw * hh * sizeof *tmp); if (!tmp) goto out; smooth_plane(a->sr, hw, hh, tmp); smooth_plane(a->sb, hw, hh, tmp); free(tmp);
		/* background of the sky in 64 px cells that are sky all through: clipped mean of green, and of the colour differences */
		const int B = 64, bw = w / B, bh = h / B, nb = bw * bh; float *bx = malloc(nb * 4), *by = malloc(nb * 4), *bv[3] = { malloc(nb * 4), malloc(nb * 4), malloc(nb * 4) }, *sd = malloc(nb * 4); uint8_t *use = calloc(nb, 1), *u2 = malloc(nb); int m = 0, nsd = 0;
		for (int j = 0; j < bh; j++) for (int i = 0; i < bw; i++) { int k = j * bw + i, all = 1; for (int cy = j * 4; cy < j * 4 + 4 && all; cy++) for (int cx = i * 4; cx < i * 4 + 4; cx++) if (a->ground[cy * mw + cx]) { all = 0; break; }
			bx[k] = 2.f * (i * B + B / 2) / (w - 1) - 1; by[k] = 2.f * (j * B + B / 2) / (h - 1) - 1; if (!all) continue;
			float lo = -1e30f, hi = 1e30f; double mean = 0, var = 0; int c = 0;
			for (int it = 0; it < 4; it++) { double s = 0, s2 = 0; c = 0; for (int y = j * B; y < j * B + B; y += 2) { const float *p = a->sg + (size_t) y * w + i * B; for (int x = 0; x < B; x += 2) { float v = p[x]; if (v > lo && v < hi) { s += v; s2 += (double) v * v; c++; } } } if (c < 200) break; mean = s / c; var = MAX(s2 / c - mean * mean, 1e-9); lo = MAX(mean - 3 * sqrt(var), HOLE / 2); hi = mean + 2 * sqrt(var); }
			if (c < 200) continue; float lg = lens_at(a->o.lens[1], i * B + B / 2, j * B + B / 2, w, h); bv[1][k] = mean * lg * 1.02f;   /* the clip at +2 and -3 sigma sits 2 % of sigma low; nothing against the rest */
			double cs[2] = { 0 }; int cc = 0; for (int y = j * B / 2; y < (j + 1) * B / 2; y++) for (int x = i * B / 2; x < (i + 1) * B / 2; x++) { float r = a->sr[(size_t) y * hw + x]; if (r > HOLE / 2) { cs[0] += r; cs[1] += a->sb[(size_t) y * hw + x]; cc++; } }
			if (cc < 100) continue; bv[0][k] = bv[1][k] + cs[0] / cc; bv[2][k] = bv[1][k] + cs[1] / cc; use[k] = 1; sd[nsd++] = sqrt(var) * lg; m++;
		}
		if (m < 8) f.have_sky = 0;
		else {
			for (int c = 0; c < 3; c++) { memcpy(u2, use, nb); fit_surface(bx, by, bv[c], u2, nb, f.poly[c]); float *t = malloc(nb * 4); int q = 0; for (int k = 0; k < nb; k++) if (use[k]) t[q++] = surface(f.poly[c], bx[k], by[k]); qsort(t, q, 4, cmp_f); f.bg0[c] = t[q / 4]; free(t); }
			qsort(sd, nsd, 4, cmp_f); sigma = MAX(sd[nsd / 2], 1e-3f); glevel = f.bg0[1];
		}
		free(bx); free(by); free(bv[0]); free(bv[1]); free(bv[2]); free(sd); free(use); free(u2);
	}
	/* where the outline runs: cells next to the other kind, with the level of the sky and of the ground around them */
	if (f.have_sky) {
		f.fs = malloc(N * sizeof(float)); f.fg = malloc(N * sizeof(float)); f.fb = calloc(N, 1); const float sdc = sqrtf(a->nb / (256.f * a->n));
		for (int i = 0; i < N; i++) { int cx = i % mw, cy = i / mw, edge = 0; f.fs[i] = f.fg[i] = HOLE;
			for (int y = MAX(cy - 3, 0); y <= MIN(cy + 3, mh - 1); y++) for (int x = MAX(cx - 3, 0); x <= MIN(cx + 3, mw - 1); x++) if (a->ground[y * mw + x] != a->ground[i]) edge = MAX(edge, abs(y - cy) <= 1 && abs(x - cx) <= 1 ? 2 : 1);
			/* next to the other kind: always. Ground a little further in: only smooth cells (a band of sky that the growing front
			 * left behind, a pocket between trees), never a textured wall, whose dark parts would pass for sky */
			if (!edge || (edge == 1 && (!a->ground[i] || a->cellt[i]))) continue; double s[2] = { 0 }; int c[2] = { 0 };
			for (int y = MAX(cy - 7, 0); y <= MIN(cy + 7, mh - 1); y++) for (int x = MAX(cx - 7, 0); x <= MIN(cx + 7, mw - 1); x++) { int k = y * mw + x, g = a->ground[k]; if (a->cellt[k]) continue;
				/* cells well inside their kind only */
				int inner = 1; for (int q = 0; q < 4 && inner; q++) { const int ox[4] = { -1, 1, 0, 0 }, oy[4] = { 0, 0, -1, 1 }; int xx = x + ox[q], yy = y + oy[q]; if (xx >= 0 && yy >= 0 && xx < mw && yy < mh && a->ground[yy * mw + xx] != g) inner = 0; }
				if (inner) { s[g] += a->cellv[k]; c[g]++; } }
			if (c[0] < 2 || c[1] < 2) continue; float ls = s[0] / c[0], lg = s[1] / c[1]; /* the mean around a pixel must tell them apart by six sigma: over 4x4 samples if it can, else over 8x8 */
			if (fabsf(ls - lg) < 12 * sdc + .1f * fabsf(ls)) continue; f.fs[i] = ls; f.fg[i] = lg; f.fb[i] = fabsf(ls - lg) < 24 * sdc + .1f * fabsf(ls) ? 8 : 4;
			if (edge == 1 && fabsf(a->cellv[i] - lg) < fabsf(a->cellv[i] - ls)) f.fs[i] = f.fg[i] = HOLE;
		}
	}
	/* exposure: sky noise to a level that just does not show, the sky itself a little above black */
	if (f.have_sky) {
		f.gain = .0030f / sigma; float ped = CLAMP(glevel * f.gain, .008f, .03f) / f.gain;
		/* the pedestal keeps half of the colour of the sky glow */
		for (int c = 0; c < 3; c++) f.ped[c] = ped * (.5f + .5f * CLAMP(f.bg0[c] / MAX(f.bg0[1], 1e-6f), .5f, 2.f));
	}
	{ /* the ground must not burn out, nor, alone, stay black */
		float *t = malloc(N * sizeof *t); int q = 0; for (int i = 0; i < N; i++) if (a->ground[i] || !f.have_sky) t[q++] = a->cellv[i]; float p90 = 0;
		if (q > N / 50) { qsort(t, q, sizeof *t, cmp_f); p90 = t[q * 9 / 10]; } free(t);
		if (!f.have_sky) {
			/* As bright as the noise lets it be, and no brighter than what is sure: the black level is known to some 1.4 steps. */
			const float doubt = 1.4f; f.gain = MIN(.5f / hypotf(MAX(p90, 0.f), 15 * doubt), .012f / sqrtf((a->nb + a->na * MAX(p90, 0.f)) / a->n));
			if ((f.sure = malloc(N * sizeof *f.sure))) for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
				float s = 0; int c = 0; for (int v = MAX(y - 3, 0); v <= MIN(y + 3, mh - 1); v++) for (int u = MAX(x - 3, 0); u <= MIN(x + 3, mw - 1); u++, c++) s += a->cellv[v * mw + u];
				s = MAX(s / c, 0.f); s *= s; f.sure[y * mw + x] = s / (s + 4 * doubt * doubt);
			}
			if (getenv("ASTRO_TRACE")) fprintf(stderr, "no sky: p90 %.2f steps, gain %.4f\n", p90, f.gain);
		}
		else if (p90 > 0) f.gain = MIN(f.gain, MAX(3.f / p90, .0030f / sigma / 8));
	}
	f.clip = 1023 - a->o.black; rows(a, h - 2 * a->o.crop, 1, out_rows, &f); ret = 0;
out:
	free(f.gg); free(f.fs); free(f.fg); free(f.fb); free(f.sure); return ret;
}
