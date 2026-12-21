/* Burst merge and development.
 *
 * 1. align:  global offset, then 64 px tiles down to sub-pixel, fitted to an
 *            affine motion plus a smooth local rest
 * 2. merge:  every frame is white balanced and its green plane completed; the
 *            samples are then gathered around their true position in the
 *            reference view. Hand shake turns into extra colour samples.
 * 3. finish: matrix, noise, sharpening, local tone mapping, sRGB
 */
#define _GNU_SOURCE
#include "process.h"
#include "calib.h"
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

/* sensor specific constants; process-front.c includes this file with PPP_FRONT set */
#ifdef PPP_FRONT
#define W 3232
#define H 2432
#define PPP_CROP 16
#define BLACK 4.f
#define NOISE_A .045f           /* shot noise: var = A*gain*signal + B(gain), in DN */
#define SHADE CAL_FRONT_SHADE
/* The fit behind CAL_FRONT_SHADE (tools/fit-front.py) had samples only where the reference photo overlaps the wide front
 * view. Its dip of 3 % in the red at mid radius is real (a grey wall shows the ring without it), but past r2 = .52 the
 * fourth-order term runs away with no data to hold it: 1.28 times the red in the corners, Lab a +16..+20 on a grey wall in lamp
 * light. Past this radius the correction keeps its last value (1.01): corners +0..+4, the whole wall 0.9 rms instead of 3.6.
 * Daylight never used this term (lens_for fades it out with the light colour). */
#define SHADE_R2 .55f
#define MATRIX CAL_FRONT_M
#define MATRIX_DAY CAL_FRONT_M
/* colour response against the rear sensor: light estimates are kept in rear terms */
#define SEE_R 1.13f
#define SEE_B 1.14f
#define GAIN_R 1.168f
#define GAIN_B 1.005f
#define LSC_WARM CAL_FRONT_WARM
#define LSC_DAY CAL_FRONT_DAY
#else
#define W 4208
#define H 3120
#define PPP_CROP 48
#define BLACK 15.7f
#define NOISE_A .185f
#define SHADE CAL_SHADE
#define SHADE_R2 1.f
#define MATRIX CAL_M
#define MATRIX_DAY CAL_DAY
#define SEE_R 1.f
#define SEE_B 1.f
#define GAIN_R 1.f
#define GAIN_B 1.f
#define LSC_WARM CAL_LSC_WARM
#define LSC_DAY CAL_LSC_DAY
#endif
#define PPP_OUT_W (W - 2 * PPP_CROP)
#define PPP_OUT_H (H - 2 * PPP_CROP)
#define GW (W / 2)
#define GH (H / 2)
#define SCALE 64.f              /* DN -> working units */
#define WHITE (239.f * SCALE)
#define TILE 32                 /* alignment tile on the half-size plane */
#define TX (GW / TILE + 1)
#define TY (GH / TILE + 1)
#define BLK 16                  /* merge block in sensor pixels */
#define BX ((W + BLK - 1) / BLK)
#define BY (H / BLK)
#define MAXN 32
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, l, h) MIN(MAX(x, l), h)

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

/* ---- parallel loop ---- */
#ifdef __linux__
/* the viewfinder comes first: develop only with cycles nobody else wants */
static void background(void) { struct sched_param p = { 0 }; pthread_setschedparam(pthread_self(), SCHED_IDLE, &p); }
#else
static void background(void) {}
#endif
typedef void (*Body)(int i, void *ctx);
typedef struct { atomic_int next; int n; Body fn; void *ctx; } Loop;
static void *loop_run(void *p) { Loop *l = p; int i; background(); while ((i = atomic_fetch_add(&l->next, 1)) < l->n) l->fn(i, l->ctx); return NULL; }
static void par(int n, Body fn, void *ctx)
{
	Loop l = { .n = n, .fn = fn, .ctx = ctx }; pthread_t t[15];
	int k = CLAMP((int) sysconf(_SC_NPROCESSORS_ONLN), 1, 16) - 1, m = 0;
	k = MIN(k, n - 1);
	for (; m < k; m++) if (pthread_create(&t[m], NULL, loop_run, &l)) break;
	loop_run(&l);
	for (int i = 0; i < m; i++) pthread_join(t[i], NULL);
}

/* ---- fast log2/exp2, both vectorise ---- */
static inline float flog2(float x)
{
	union { float f; uint32_t i; } u = { x }; float e = (float) (int) (u.i >> 23) - 127.f;
	u.i = (u.i & 0x7fffff) | 0x3f800000; float m = u.f;
	return e + (-3.4436006f + m * (6.9270216f + m * (-6.2170067f + m * (4.0110940f + m * (-1.5160300f + m * .2385218f))))) + .0000003f;
}
static inline float fexp2(float x)
{
	x = CLAMP(x, -40.f, 40.f); float fl = floorf(x), f = x - fl;
	union { uint32_t i; float f; } u; u.i = (uint32_t) ((int) fl + 127) << 23;
	return u.f * (1.f + f * (.6931472f + f * (.2402265f + f * (.0555041f + f * (.0096181f + f * .0013334f)))));
}

/* ---- box filter on float images, O(1) per pixel, edges shrink ---- */
static void box_large(const float *in, float *out, int w, int h, int r, float *tmp)
{
	for (int y = 0; y < h; y++) {
		const float *s = in + (size_t) y * w; float *d = tmp + (size_t) y * w; float a = 0; int n = 0;
		for (int x = 0; x < MIN(r, w); x++) { a += s[x]; n++; }
		for (int x = 0; x < w; x++) {
			if (x + r < w) { a += s[x + r]; n++; }
			if (x - r - 1 >= 0) { a -= s[x - r - 1]; n--; }
			d[x] = a / n;
		}
	}
	float *acc = calloc(w, sizeof *acc); int n = 0;
	for (int y = 0; y < MIN(r, h); y++) { for (int x = 0; x < w; x++) acc[x] += tmp[(size_t) y * w + x]; n++; }
	for (int y = 0; y < h; y++) {
		if (y + r < h) { const float *p = tmp + (size_t) (y + r) * w; for (int x = 0; x < w; x++) acc[x] += p[x]; n++; }
		if (y - r - 1 >= 0) { const float *p = tmp + (size_t) (y - r - 1) * w; for (int x = 0; x < w; x++) acc[x] -= p[x]; n--; }
		float k = 1.f / n, *o = out + (size_t) y * w; for (int x = 0; x < w; x++) o[x] = acc[x] * k;
	}
	free(acc);
}
/* small windows, written so that the compiler vectorises them; edges repeat */
static void box_small(const float *restrict in, float *restrict out, int w, int h, int r, float *restrict t)
{
	float k = 1.f / (2 * r + 1);
	for (int y = 0; y < h; y++) {
		const float *restrict s = in + (size_t) y * w; float *restrict d = t + (size_t) y * w;
		if (r == 2) for (int x = 2; x < w - 2; x++) d[x] = (s[x-2] + s[x-1] + s[x] + s[x+1] + s[x+2]) * k;
		else for (int x = 3; x < w - 3; x++) d[x] = (s[x-3] + s[x-2] + s[x-1] + s[x] + s[x+1] + s[x+2] + s[x+3]) * k;
		for (int e = 0; e < r; e++) { float a = 0, b = 0; for (int i = -r; i <= r; i++) { a += s[MAX(e + i, 0)]; b += s[MIN(w - 1 - e + i, w - 1)]; } d[e] = a * k; d[w - 1 - e] = b * k; }
	}
	for (int y = 0; y < h; y++) {
		const float *q[7]; for (int i = -3; i <= 3; i++) q[i + 3] = t + (size_t) CLAMP(y + i, 0, h - 1) * w; float *restrict o = out + (size_t) y * w;
		if (r == 2) for (int x = 0; x < w; x++) o[x] = (q[1][x] + q[2][x] + q[3][x] + q[4][x] + q[5][x]) * k;
		else for (int x = 0; x < w; x++) o[x] = (q[0][x] + q[1][x] + q[2][x] + q[3][x] + q[4][x] + q[5][x] + q[6][x]) * k;
	}
}
/* smooth I by itself; result in o. t: 4 planes of scratch */
static void self_guide(const float *restrict I, float *restrict o, int w, int h, int r, float eps, float *restrict t)
{
	size_t n = (size_t) w * h; float *restrict m = t, *restrict v = t + n, *restrict q = t + 2 * n, *restrict s = t + 3 * n;
	box_small(I, m, w, h, r, s); for (size_t i = 0; i < n; i++) q[i] = I[i] * I[i]; box_small(q, v, w, h, r, s);
	for (size_t i = 0; i < n; i++) { float x = v[i] - m[i] * m[i]; x = x > 0 ? x : 0; float a = x / (x + eps); q[i] = a; m[i] = m[i] * (1 - a); }
	box_small(q, v, w, h, r, s); box_small(m, q, w, h, r, s);
	for (size_t i = 0; i < n; i++) o[i] = v[i] * I[i] + q[i];
}
/* guided filter coefficients: out = a*I + b */
static void guide(const float *I, const float *p, int w, int h, int r, float eps, float *a, float *b)
{
	size_t n = (size_t) w * h; float *m = malloc(6 * n * sizeof *m), *mI = m, *mp = m + n, *c = m + 2 * n, *v = m + 3 * n, *t = m + 4 * n, *q = m + 5 * n;
	void (*box)(const float *, float *, int, int, int, float *) = r <= 3 ? box_small : box_large;
	box(I, mI, w, h, r, t); box(p, mp, w, h, r, t);
	for (size_t i = 0; i < n; i++) q[i] = I[i] * p[i];
	box(q, c, w, h, r, t);
	for (size_t i = 0; i < n; i++) q[i] = I[i] * I[i];
	box(q, v, w, h, r, t);
	for (size_t i = 0; i < n; i++) { float k = (c[i] - mI[i] * mp[i]) / (v[i] - mI[i] * mI[i] + eps); q[i] = k; c[i] = mp[i] - k * mI[i]; }
	box(q, a, w, h, r, t); box(c, b, w, h, r, t); free(m);
}

/* ---- calibration ---- */
static float g_lsc[3][289];
static void lens_for(float rg)
{ /* blend the two libcamera tables by light colour */
	float k = CLAMP((CAL_LAMP[0] - rg) / .25f, 0.f, 1.f);
	for (int c = 0; c < 3; c++) for (int i = 0; i < 289; i++) {
		float v = LSC_WARM[c][i] * (1 - k) + LSC_DAY[c][i] * k;
		if (c != 1) { float x = (i % 17 - 8) / 8.f, y = (i / 17 - 8) / 8.f, r2 = MIN((x * x * W * W + y * y * H * H) / (float) (W * W + H * H), SHADE_R2); const float *s = SHADE + (c ? 2 : 0); v *= expf((1 - k) * (s[0] * r2 + s[1] * r2 * r2)); }
		g_lsc[c][i] = v;
	}
}
static const float *lens_table(int c) { if (g_lsc[1][0] == 0) lens_for(CAL_LAMP[0]); return g_lsc[c]; }

static void color(float rg, float bg, float m[9], float g[3])
{
	/* keep some of the warmth of lamp light, as the reference phone does */
	float warm = CLAMP(1 - (.80f - rg) / .2f, 0.f, 1.f);
	for (int i = 0; i < 9; i++) m[i] = MATRIX[i] * warm + MATRIX_DAY[i] * (1 - warm); g[0] = (1 + .09f * warm) / (rg * GAIN_R); g[1] = 1; g[2] = (1 - .09f * warm) / (bg * GAIN_B);
}

static void light_from_cells(const float cells[48 * 64][3], float *orr, float *obb)
{
	/* plausible lights lie on a bent line in log(r/g), log(b/g): lamp, daylight (measured), shade */
	const float P[3][2] = { { logf(.86f), logf(.35f) }, { logf(CAL_WHITE_DAY[0]), logf(CAL_WHITE_DAY[1]) }, { logf(.48f), logf(.90f) } }; float len[2], all; for (int i = 0; i < 2; i++) len[i] = hypotf(P[i+1][0] - P[i][0], P[i+1][1] - P[i][1]); all = len[0] + len[1];
	double hist[64] = { 0 }; lens_table(0);
	for (int cy = 1; cy < 48; cy++) for (int cx = 1; cx < 64; cx++) {
		float s[3]; memcpy(s, cells[cy * 64 + cx], sizeof s); int li = (cy * 16 / 48) * 17 + cx * 16 / 64;
		for (int c = 0; c < 3; c++) s[c] *= g_lsc[c][li];
		s[0] /= SEE_R; s[2] /= SEE_B; if (s[1] < 4 || s[0] < 1 || s[2] < 1) continue;
		float u = logf(s[0] / s[1]), v = logf(s[2] / s[1]), t = 0, d2 = 1e9;
		for (int i = 0; i < 2; i++) { float dx = P[i+1][0] - P[i][0], dy = P[i+1][1] - P[i][1], q = ((u - P[i][0]) * dx + (v - P[i][1]) * dy) / (len[i] * len[i]), z = CLAMP(q, 0.f, 1.f), ex = u - P[i][0] - z * dx, ey = v - P[i][1] - z * dy, e = ex * ex + ey * ey; if (e < d2) { d2 = e; t = ((i ? len[0] : 0) + z * len[i]) / all; } }
		double w = exp(-d2 / (2 * .08 * .08)) * sqrtf(MIN(s[1], 120.f));
		float p = CLAMP(t, 0.f, 1.f) * 63; int i = (int) p; hist[i] += w * (1 - (p - i)); if (i < 63) hist[i + 1] += w * (p - i);
	}
	double best = -1, sm[64]; int bi = 10;
	for (int i = 0; i < 64; i++) { sm[i] = 0; for (int j = -5; j <= 5; j++) if (i + j >= 0 && i + j < 64) sm[i] += hist[i + j] * (6 - abs(j)); if (sm[i] > best) { best = sm[i]; bi = i; } }
	double a = 0, b = 1e-6; for (int j = -7; j <= 7; j++) if (bi + j >= 0 && bi + j < 64) { a += hist[bi + j] * (bi + j); b += hist[bi + j]; }
	float t = best > 1 ? a / b / 63 : .15f;
	float at = t * all; int i = at > len[0]; if (i) at -= len[0]; at /= len[i]; *orr = expf(P[i][0] + at * (P[i+1][0] - P[i][0])); *obb = expf(P[i][1] + at * (P[i+1][1] - P[i][1]));
}
static void estimate_light(const uint8_t *raw, int stride, int bps, float *orr, float *obb)
{
	float cells[48 * 64][3]; memset(cells, 0, sizeof cells);
	for (int cy = 1; cy < 48; cy++) for (int cx = 1; cx < 64; cx++) {
		int x0 = cx * (W / 64) & ~1, y0 = cy * (H / 49) & ~1; float s[3] = { 0 }; int clip = 0; uint8_t row[2][32];
		for (int j = 0; j < 16; j += 4) {
			for (int k = 0; k < 2; k++) memcpy(row[k], raw + (size_t) (y0 + 2 + j + k) * stride + (size_t) x0 * bps, 16 * bps);
			for (int i = 0; i < 16; i += 2) { int r = row[0][i * bps], g = row[0][(i + 1) * bps] + row[1][i * bps], b = row[1][(i + 1) * bps]; s[0] += r; s[1] += g * .5f; s[2] += b; clip |= g > 480; }
		}
		if (!clip) for (int c = 0; c < 3; c++) cells[cy * 64 + cx][c] = s[c] / 32 - BLACK;
	}
	light_from_cells(cells, orr, obb);
}

/* ---- shared job ---- */
/* per CFA row: clip level, gain x lens for the 17 table rows, colour-site mask */
typedef struct { float lim[2][W], lens[2][17][W], mask[2][W]; } Rows;
typedef struct { uint8_t *l[5]; int w[5], h[5]; } Pyr;
typedef struct {
	int n, ref; uint8_t **raw; float gain; Pyr pyr[MAXN];
	float fu[MAXN][TY][TX], fv[MAXN][TY][TX];   /* flow, half-size pixels */
	float ftex[MAXN][TY][TX];
	float (*trust)[BY][BX]; float shake[MAXN], drop[MAXN], sharp[MAXN];
	float wb[3], m[9]; Rows *rows;
	uint16_t *mrg[3];
	float norm, noise, ev; int fine; float *ab[4]; int lw, lh;
	uint8_t *rgb;
} Job;

/* ---- preparation ---- */
static const unsigned *g_bad; static int g_nbad;
static void set_defects(const unsigned *l, int n) { g_nbad = 0; g_bad = l; g_nbad = n; }
static void prep(int i, void *p)
{
	Job *j = p; uint8_t *r = j->raw[i];
#ifndef PPP_FRONT
	static const uint8_t pd[8][2] = { {0,9},{0,25},{13,2},{13,18},{16,1},{16,17},{29,10},{29,26} };
	for (int k = 0; k < 8; k++) for (int y = pd[k][0]; y < H - 1; y += 32) for (int x = pd[k][1]; x < W - 1; x += 32) {
		uint8_t *q = r + (size_t) y * W + x; int a, b, c, d;
		if (y) { a = q[-W - 1]; b = q[-W + 1]; } else { a = q[W - 1]; b = q[W + 1]; }
		c = q[W - 1]; d = q[W + 1];
		int lo = MIN(MIN(a, b), MIN(c, d)), hi = MAX(MAX(a, b), MAX(c, d)); *q = (a + b + c + d - lo - hi + 1) / 2;
	}
	for (size_t k = 0; k < sizeof CAL_BAD / sizeof *CAL_BAD; k++) {
		int y = CAL_BAD[k][0], x = CAL_BAD[k][1]; if (y < 2 || x < 2 || y >= H - 2 || x >= W - 2) continue;
		uint8_t *q = r + (size_t) y * W + x; int a = q[-2], b = q[2], c = q[-2 * W], d = q[2 * W], lo = MIN(MIN(a, b), MIN(c, d)), hi = MAX(MAX(a, b), MAX(c, d)); *q = (a + b + c + d - lo - hi + 1) / 2;
	}
#endif
	for (int k = 0; k < g_nbad; k++) {
		int y = g_bad[k] / W, x = g_bad[k] % W; if (y < 2 || x < 2 || y >= H - 2 || x >= W - 2) continue;
		uint8_t *q = r + g_bad[k]; int a = q[-2], b = q[2], c = q[-2 * W], d = q[2 * W], lo = MIN(MIN(a, b), MIN(c, d)), hi = MAX(MAX(a, b), MAX(c, d)); *q = (a + b + c + d - lo - hi + 1) / 2;
	}
	/* Defects that are not on any list, or only show at high gain. The lens spreads a real
	 * point of light over its neighbours, so a lone outlier can only be the sensor. */
	int tol = CLAMP((int) (5 * sqrtf(NOISE_A * j->gain * 20 + .02f * j->gain * j->gain)), 8, 60); uint8_t *line = malloc(W);
	for (int y = 2; y < H - 2; y++) {
		uint8_t *restrict q = r + (size_t) y * W; const uint8_t *restrict a = q - 2 * W, *restrict b = q + 2 * W; memcpy(line, q, W);
		for (int x = 2; x < W - 2; x++) { int l = line[x - 2], m = line[x + 2], hi = MAX(MAX(l, m), MAX(a[x], b[x])), lo = MIN(MIN(l, m), MIN(a[x], b[x])), t = tol + (hi >> 2); q[x] = line[x] > hi + t ? hi : line[x] + t < lo ? lo : line[x]; }
	}
	free(line);
	Pyr *P = &j->pyr[i]; int w = GW, h = GH;
	for (int l = 0; l < 5; l++) { P->w[l] = w; P->h[l] = h; P->l[l] = malloc((size_t) w * h); w /= 2; h /= 2; }
	uint8_t *g = P->l[0], *t = malloc((size_t) GW * GH);
	for (int y = 0; y < GH; y++) { const uint8_t *a = r + (size_t) 2 * y * W, *b = a + W; uint8_t *o = t + (size_t) y * GW; for (int x = 0; x < GW; x++) o[x] = (a[2 * x + 1] + b[2 * x] + 1) >> 1; }
	/* 3x3 binomial: less noise, and no preference for whole-pixel shifts */
	for (int y = 0; y < GH; y++) { const uint8_t *b = t + (size_t) y * GW, *a = y ? b - GW : b, *c = y < GH - 1 ? b + GW : b; uint8_t *o = g + (size_t) y * GW; o[0] = b[0]; o[GW - 1] = b[GW - 1];
		for (int x = 1; x < GW - 1; x++) o[x] = (a[x-1] + 2*a[x] + a[x+1] + 2*b[x-1] + 4*b[x] + 2*b[x+1] + c[x-1] + 2*c[x] + c[x+1] + 8) >> 4; }
	free(t);
	for (int l = 1; l < 5; l++) { int pw = P->w[l - 1]; for (int y = 0; y < P->h[l]; y++) { const uint8_t *a = P->l[l-1] + (size_t) 2 * y * pw, *b = a + pw; uint8_t *o = P->l[l] + (size_t) y * P->w[l]; for (int x = 0; x < P->w[l]; x++) o[x] = (a[2*x] + a[2*x+1] + b[2*x] + b[2*x+1] + 2) >> 2; } }
}
/* detail energy at quarter size, where noise is low; strong edges saturate */
static double sharpness(const Pyr *p)
{
	int w = p->w[1], h = p->h[1]; uint64_t s = 0;
	for (int y = 4; y < h - 4; y += 2) { const uint8_t *a = p->l[1] + (size_t) y * w; for (int x = 4; x < w - 4; x++) { int d = 4 * a[x] - a[x - 1] - a[x + 1] - a[x - w] - a[x + w]; d = d * d; s += d > 1600 ? 1600 : d; } }
	return (double) s;
}

/* ---- alignment ---- */
static uint32_t ssd(const uint8_t *a, int aw, const uint8_t *b, int bw, int w, int h)
{
	uint32_t s = 0; for (int y = 0; y < h; y++, a += aw, b += bw) for (int x = 0; x < w; x++) { int d = a[x] - b[x]; s += (uint32_t) (d * d); } return s;
}
/* mean squared difference of a tile of the reference at (x,y) against img shifted by (u,v); huge if outside */
static double tile_cost(const Pyr *A, const Pyr *B, int l, int x, int y, int s, int u, int v)
{
	int w = A->w[l], h = A->h[l], x0 = MAX(MAX(x, -u), 0), y0 = MAX(MAX(y, -v), 0), x1 = MIN(MIN(x + s, w), w - u), y1 = MIN(MIN(y + s, h), h - v);
	if (x1 - x0 < s / 2 || y1 - y0 < s / 2) return 1e9;
	return ssd(A->l[l] + (size_t) y0 * w + x0, w, B->l[l] + (size_t) (y0 + v) * w + x0 + u, w, x1 - x0, y1 - y0) / (double) ((x1 - x0) * (y1 - y0));
}
static float para(double a, double b, double c) { double d = a - 2 * b + c; return d > 1e-9 ? CLAMP(.5 * (a - c) / d, -.5, .5) : 0; }

static void align(int i, void *p)
{
	Job *j = p; if (i == j->ref) { memset(j->fu[i], 0, sizeof j->fu[i]); memset(j->fv[i], 0, sizeof j->fv[i]); return; }
	const Pyr *A = &j->pyr[j->ref], *B = &j->pyr[i]; int gu = 0, gv = 0; double best = 1e18;
	for (int v = -10; v <= 10; v++) for (int u = -10; u <= 10; u++) { /* +-320 sensor px */
		int w = A->w[4], h = A->h[4], x0 = MAX(0, -u), y0 = MAX(0, -v), x1 = MIN(w, w - u), y1 = MIN(h, h - v);
		double c = ssd(A->l[4] + y0 * w + x0, w, B->l[4] + (y0 + v) * w + x0 + u, w, x1 - x0, y1 - y0) / (double) ((x1 - x0) * (y1 - y0)) + .002 * (u * u + v * v);
		if (c < best) { best = c; gu = u; gv = v; } }
	/* refine per tile; tiles start from the median motion of the level above */
	static const int S[4] = { 32, 32, 32, 32 }; float mu = gu * 2, mv = gv * 2; float cu[7] = { mu, 0, 0, mv, 0, 0 };
	for (int l = 3; l >= 0; l--) {
		int s = S[l], nx = (A->w[l] + s - 1) / s, ny = (A->h[l] + s - 1) / s, rad = l == 0 ? 2 : 3; double *R = malloc(nx * ny * 6 * sizeof *R); int k = 0;
		for (int ty = 0; ty < ny; ty++) for (int tx = 0; tx < nx; tx++) {
			int x = tx * s, y = ty * s; float X = (x + s * .5f) / A->w[l] - .5f, Y = (y + s * .5f) / A->h[l] - .5f;
			int u0 = lrintf(cu[0] + cu[1] * X + cu[2] * Y), v0 = lrintf(cu[3] + cu[4] * X + cu[5] * Y), bu = 0, bv = 0; double c[9][9], lo = 1e18, sum = 0; int n = 0;
			for (int v = -rad - 1; v <= rad + 1; v++) for (int u = -rad - 1; u <= rad + 1; u++) { double q = tile_cost(A, B, l, x, y, s, u0 + u, v0 + v); c[v + 4][u + 4] = q; if (q < 1e8) { sum += q; n++; } if (abs(u) <= rad && abs(v) <= rad && q < lo) { lo = q; bu = u; bv = v; } }
			double w = 0, uu = u0, vv = v0;
			if (n > 9 && lo < 1e8) {
				double *q = &c[bv + 4][bu + 4]; double a = q[-1], b = q[1], t = q[-9], d = q[9];
				if (a < 1e8 && b < 1e8 && t < 1e8 && d < 1e8) {
					uu = u0 + bu + para(a, lo, b); vv = v0 + bv + para(t, lo, d);
					/* curvature against the noise floor: both directions must be textured */
					double cx = (a + b - 2 * lo) / (lo + 1), cy = (t + d - 2 * lo) / (lo + 1); w = MIN(cx, cy); w = w > .02 ? MIN(w, 2.) : 0;
				}
			}
			double *r = R + 6 * k++; r[0] = X; r[1] = Y; r[2] = uu; r[3] = vv; r[4] = w; r[5] = lo;
		}
		/* robust affine fit */
		double e2 = l == 0 ? .25 : 1; float nc[6]; memcpy(nc, cu, sizeof nc);
		for (int it = 0; it < 8; it++) {
			double M[3][3] = { {0} }, bu[3] = { 0 }, bv[3] = { 0 }, sw = 0;
			for (int q = 0; q < k; q++) { double *r = R + 6 * q; if (r[4] <= 0) continue; double du = r[2] - (nc[0] + nc[1] * r[0] + nc[2] * r[1]), dv = r[3] - (nc[3] + nc[4] * r[0] + nc[5] * r[1]), w = r[4] / (1 + (du * du + dv * dv) / e2); if (!it) w = r[4]; double f[3] = { 1, r[0], r[1] }; sw += w; for (int a = 0; a < 3; a++) { bu[a] += w * f[a] * r[2]; bv[a] += w * f[a] * r[3]; for (int b = 0; b < 3; b++) M[a][b] += w * f[a] * f[b]; } }
			if (sw < .5) break;
			/* pull the slopes towards zero: few tiles must not invent a rotation */
			M[1][1] += .02 * sw; M[2][2] += .02 * sw;
			double det = M[0][0]*(M[1][1]*M[2][2]-M[1][2]*M[2][1]) - M[0][1]*(M[1][0]*M[2][2]-M[1][2]*M[2][0]) + M[0][2]*(M[1][0]*M[2][1]-M[1][1]*M[2][0]); if (fabs(det) < 1e-12) break;
			double I[3][3] = { { M[1][1]*M[2][2]-M[1][2]*M[2][1], M[0][2]*M[2][1]-M[0][1]*M[2][2], M[0][1]*M[1][2]-M[0][2]*M[1][1] }, { M[1][2]*M[2][0]-M[1][0]*M[2][2], M[0][0]*M[2][2]-M[0][2]*M[2][0], M[0][2]*M[1][0]-M[0][0]*M[1][2] }, { M[1][0]*M[2][1]-M[1][1]*M[2][0], M[0][1]*M[2][0]-M[0][0]*M[2][1], M[0][0]*M[1][1]-M[0][1]*M[1][0] } };
			for (int a = 0; a < 3; a++) { nc[a] = nc[a + 3] = 0; for (int b = 0; b < 3; b++) { nc[a] += I[a][b] * bu[b] / det; nc[a + 3] += I[a][b] * bv[b] / det; } }
		}
		if (l) for (int a = 0; a < 6; a++) cu[a] = nc[a] * 2; /* same normalised coordinates, twice the pixels */
		else {
			for (int ty = 0; ty < TY; ty++) for (int tx = 0; tx < TX; tx++) { /* smooth local rest: rolling shutter, parallax */
				double su = 0, sv = 0, sw = .6; float X = (tx * s + s * .5f) / GW - .5f, Y = (ty * s + s * .5f) / GH - .5f;
				for (int b = MAX(0, ty - 3); b <= MIN(ny - 1, ty + 3); b++) for (int a = MAX(0, tx - 3); a <= MIN(nx - 1, tx + 3); a++) { double *r = R + 6 * (b * nx + a); double du = r[2] - (nc[0] + nc[1] * r[0] + nc[2] * r[1]), dv = r[3] - (nc[3] + nc[4] * r[0] + nc[5] * r[1]), d2 = du * du + dv * dv; if (r[4] <= 0 || d2 > 4) continue; double w = r[4] * exp(-((a - tx) * (a - tx) + (b - ty) * (b - ty)) / 4.5); su += w * du; sv += w * dv; sw += w; }
				j->fu[i][ty][tx] = nc[0] + nc[1] * X + nc[2] * Y + su / sw; j->fv[i][ty][tx] = nc[3] + nc[4] * X + nc[5] * Y + sv / sw;
			}
			float m = 0; for (int q = 0; q < 4; q++) { float X = q & 1 ? .5f : -.5f, Y = q & 2 ? .5f : -.5f; m = MAX(m, hypotf(nc[0] + nc[1] * X + nc[2] * Y, nc[3] + nc[4] * X + nc[5] * Y)); } j->shake[i] = 2 * m;
		}
		free(R);
	}
}
static inline void flow_at(const Job *j, int i, float x, float y, float *u, float *v)
{ /* x,y in half-size pixels */
	float a = CLAMP(x / TILE - .5f, 0.f, TX - 1.001f), b = CLAMP(y / TILE - .5f, 0.f, TY - 1.001f); int xi = a, yi = b; a -= xi; b -= yi;
#define L4(f) ((1 - b) * ((1 - a) * f[i][yi][xi] + a * f[i][yi][xi + 1]) + b * ((1 - a) * f[i][yi + 1][xi] + a * f[i][yi + 1][xi + 1]))
	*u = L4(j->fu); *v = L4(j->fv);
}

/* how far each block may be believed, against the noise model */
static void trust(int i, void *p)
{
	Job *j = p; float (*T)[BX] = j->trust[i];
	if (i == j->ref) { for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) T[b][a] = 1; return; }
	const uint8_t *A = j->pyr[j->ref].l[0], *B = j->pyr[i].l[0]; float (*t)[BX] = malloc(sizeof(float) * BX * BY); double sum = 0;
	for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) {
		float u, v; int x = a * 8, y = b * 8; flow_at(j, i, x + 4, y + 4, &u, &v); int ui = floorf(u), vi = floorf(v); int fx = (u - ui) * 16, fy = (v - vi) * 16; t[b][a] = 0;
		if (x + ui < 0 || y + vi < 0 || x + ui + 9 >= GW || y + vi + 9 >= GH || x + 8 > GW) continue;
		int sad = 0, sd = 0, sa = 0, grad = 0;
		for (int yy = 0; yy < 8; yy++) { const uint8_t *q = A + (size_t) (y + yy) * GW + x, *r = B + (size_t) (y + yy + vi) * GW + x + ui;
			for (int xx = 0; xx < 8; xx++) { int c = ((16 - fy) * ((16 - fx) * r[xx] + fx * r[xx + 1]) + fy * ((16 - fx) * r[xx + GW] + fx * r[xx + GW + 1]) + 16) >> 5, e = q[xx] * 8, d = c - e; sad += abs(d); sd += d; sa += e; grad += abs(q[xx] - r[xx]); if (xx) grad += 0; } }
		float mean = sa / 512.f, sig = sqrtf((NOISE_A * j->gain * MAX(mean - BLACK, 0.f) + .3f + .02f * j->gain * j->gain) * (.5f * .141f + .5f * .11f)); /* after averaging two greens and the binomial */
		float m1 = sad / 512.f / (1.13f * sig + .012f * mean + .25f), m2 = fabsf(sd / 512.f) / (.5f * sig + .012f * mean + .25f);
		t[b][a] = CLAMP((2.6f - MAX(m1, m2 * .75f)) / 1.f, 0.f, 1.f);
	}
	for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) { float m = 1; for (int d = -1; d <= 1; d++) for (int c = -1; c <= 1; c++) if (b + d >= 0 && b + d < BY && a + c >= 0 && a + c < BX) m = MIN(m, .25f * (abs(c) + abs(d)) + t[b + d][a + c]); T[b][a] = m; sum += m; }
	j->drop[i] = sum / (BX * BY); free(t);
}

/* ---- merge ---- */
typedef float v4 __attribute__((vector_size(16), aligned(4)));
static void rows_init(Rows *t, const float wb[3])
{
	static const int cfa[2][2] = { {0, 1}, {1, 2} };
	for (int r = 0; r < 2; r++) for (int x = 0; x < W; x++) {
		int ch = cfa[r][x & 1]; float gx = x * 16.f / (W - 1); int xi = MIN((int) gx, 15); gx -= xi;
		t->lim[r][x] = 239.f / wb[ch]; t->mask[r][x] = (x & 1) == r && x >= 2 && x < W - 2;
		for (int y = 0; y < 17; y++) { const float *q = g_lsc[ch] + y * 17 + xi; t->lens[r][y][x] = (q[0] * (1 - gx) + q[1] * gx) * wb[ch] * SCALE; }
	}
}
/* white balanced, lens corrected samples and completed green for rows [y0,y1), columns [xa,xb) */
static void complete(const Rows *t, const uint8_t *raw, int y0, int y1, int xa, int xb, int pitch, float *restrict G, float *restrict D, float *restrict tmp)
{
	int s0 = y0 - 2, n = y1 - y0 + 4, w = xb - xa, P = pitch;
	for (int k = 0; k < n; k++) {
		int y = CLAMP(s0 + k, 0, H - 1); if (((s0 + k) ^ y) & 1) y ^= 1; /* mirrored rows keep their colour */
		const uint8_t *restrict r = raw + (size_t) y * W + xa; float *restrict o = tmp + (size_t) k * P;
		float gy = y * 16.f / (H - 1); int yi = MIN((int) gy, 15); gy -= yi; const float *restrict l0 = t->lens[y & 1][yi] + xa, *restrict l1 = t->lens[y & 1][yi + 1] + xa, *restrict lim = t->lim[y & 1] + xa;
		for (int x = 0; x < w; x++) { float v = (float) r[x] - BLACK; v = v < lim[x] ? v : lim[x]; o[x] = v * (l0[x] + gy * (l1[x] - l0[x])); }
	}
	for (int y = y0; y < y1; y++) {
		const float *restrict c = tmp + (size_t) (y - s0) * P; float *restrict g = G + (size_t) (y - y0) * P, *restrict d = D + (size_t) (y - y0) * P; const float *restrict m = t->mask[y & 1] + xa;
		g[0] = c[0]; g[1] = c[1]; g[w-1] = c[w-1]; g[w-2] = c[w-2]; d[0] = d[1] = d[w-1] = d[w-2] = 0;
		for (int x = 2; x < w - 2; x++) {
			float l = c[x-1], r = c[x+1], u = c[x-P], b = c[x+P], lh = 2*c[x]-c[x-2]-c[x+2], lv = 2*c[x]-c[x-2*P]-c[x+2*P];
			float gh = fabsf(l - r) + fabsf(lh) + 40, gv = fabsf(u - b) + fabsf(lv) + 40, eh = .5f*(l+r)+.25f*lh, ev = .5f*(u+b)+.25f*lv, wh = gv*gv, wv = gh*gh;
			float e = (wh * eh + wv * ev) / (wh + wv), lo = MIN(MIN(l, r), MIN(u, b)), hi = MAX(MAX(l, r), MAX(u, b)), h = .5f * (hi - lo); lo -= h; hi += h; e = e < lo ? lo : e; e = e > hi ? hi : e;
			float q = m[x] * (c[x] - e); d[x] = q; g[x] = c[x] - q;
		}
	}
}
#define MW 32                    /* merge tile: blocks across, blocks down */
#define MH 2
#define MNX ((BX + MW - 1) / MW)
#define MNY ((BY + MH - 1) / MH)
static void merge_tile(int s, void *p)
{
	Job *j = p; int by = s / MNX * MH, bh = MIN(MH, BY - by), bx = s % MNX * MW, bw = MIN(MW, BX - bx), y0 = by * BLK, X0 = bx * BLK, tw = MIN(bw * BLK, W - X0);
	enum { TP = MW * BLK, CAPX = TP + 96, CAPY = MH * BLK + 48 };
	float *num = calloc((size_t) MH * BLK * TP * 3, 4), (*den)[MW][12] = calloc(MH, sizeof *den), *G = malloc(CAPX * CAPY * 4 * 2 + CAPX * (CAPY + 4) * 4), *D = G + CAPX * CAPY, *tmp = D + CAPX * CAPY;
	for (int i = 0; i < j->n; i++) {
		if (i != j->ref && j->drop[i] < .15f) continue;
		float U[MH][MW], V[MH][MW]; int ul = 1 << 30, uh = -ul, vl = ul, vh = -ul;
		for (int b = 0; b < bh; b++) for (int a = 0; a < bw; a++) { flow_at(j, i, (bx + a) * 8 + 4, (by + b) * 8 + 4, &U[b][a], &V[b][a]); U[b][a] *= 2; V[b][a] *= 2; if (j->trust[i][by + b][bx + a] <= 0) continue; int u = lrintf(U[b][a]), v = lrintf(V[b][a]); ul = MIN(ul, u); uh = MAX(uh, u); vl = MIN(vl, v); vh = MAX(vh, v); }
		if (vl > vh) continue;
		int a0 = y0 + vl - 1, a1 = MIN(y0 + bh * BLK + vh + 1, a0 + CAPY), c0 = MAX((X0 + ul - 4) & ~1, 0), c1 = MIN(MIN(X0 + tw + uh + 4, W), c0 + CAPX); if (c1 - c0 < 8) continue;
		complete(j->rows, j->raw[i], a0, a1, c0, c1, CAPX, G, D, tmp);
		for (int b = 0; b < bh; b++) for (int a = 0; a < bw; a++) {
			float t0 = j->trust[i][by + b][bx + a] * j->sharp[i]; if (t0 <= 0) continue;
			int iu = lrintf(U[b][a]), iv = lrintf(V[b][a]), x0 = X0 + a * BLK, x1 = MIN(x0 + BLK, W), yb = y0 + b * BLK; if (yb + iv - 1 < a0 || yb + BLK + iv + 1 > a1) continue;
			if (x0 + iu - 3 < c0 || x1 + iu + 3 > c1) { if (i != j->ref) continue; }
			float fu = U[b][a] - iu, fv = V[b][a] - iv, wg[9], wd[9];
			for (int t = 0; t < 9; t++) { float dx = t % 3 - 1 - fu, dy = t / 3 - 1 - fv, r2 = dx * dx + dy * dy; wg[t] = t0 * expf(-r2 / (2 * .42f * .42f)); wd[t] = t0 * expf(-r2 / (2 * .75f * .75f)); }
			int xa = x0, xb = x1; if (i == j->ref) { xa = MAX(x0, 4); xb = MIN(x1, W - 4); }
			for (int yy = 0; yy < BLK; yy++) {
				int sy = yb + yy + iv; const float *g = G + (size_t) (sy - a0) * CAPX + iu - c0, *d = D + (size_t) (sy - a0) * CAPX + iu - c0; float *ng = num + (size_t) (b * BLK + yy) * 3 * TP - X0, *mid = ng + (sy & 1 ? 2 : 1) * TP, *out = ng + (sy & 1 ? 1 : 2) * TP;
				/* green is measured where x+y is odd; interpolated values count little */
				v4 wv[9]; for (int t = 0; t < 9; t++) for (int k = 0; k < 4; k++) wv[t][k] = ((xa + k + iu + t % 3 - 1 + sy + t / 3 - 1) & 1) ? wg[t] : wg[t] * .18f;
#define LD(p) (*(const v4 *) (p))
#define PW CAPX
				for (int x = xa; x + 4 <= xb; x += 4) {
					const float *p = g + x, *q = d + x;
					*(v4 *) (ng + x) += wv[0] * LD(p-PW-1) + wv[1] * LD(p-PW) + wv[2] * LD(p-PW+1) + wv[3] * LD(p-1) + wv[4] * LD(p) + wv[5] * LD(p+1) + wv[6] * LD(p+PW-1) + wv[7] * LD(p+PW) + wv[8] * LD(p+PW+1);
					*(v4 *) (mid + x) += wd[3] * LD(q-1) + wd[4] * LD(q) + wd[5] * LD(q+1);
					*(v4 *) (out + x) += wd[0] * LD(q-PW-1) + wd[1] * LD(q-PW) + wd[2] * LD(q-PW+1) + wd[6] * LD(q+PW-1) + wd[7] * LD(q+PW) + wd[8] * LD(q+PW+1);
				}
				if (yy < 2) for (int k = 0; k < 2; k++) { float *q = den[b][a] + (yy * 2 + k) * 3; for (int t = 0; t < 9; t++) { int sx = x0 + k + iu + t % 3 - 1, r = sy + t / 3 - 1; q[0] += ((sx + r) & 1) ? wg[t] : wg[t] * .18f; if ((sx & 1) == (r & 1)) q[r & 1 ? 2 : 1] += wd[t]; } }
			}
		}
	}
	for (int yy = 0; yy < bh * BLK; yy++) {
		const float *restrict ng = num + (size_t) yy * 3 * TP; size_t row = (size_t) (y0 + yy) * W + X0; uint16_t *restrict R = j->mrg[0] + row, *restrict Gr = j->mrg[1] + row, *restrict B = j->mrg[2] + row;
		for (int a = 0; a < bw; a++) {
			float k[2][3]; for (int c = 0; c < 2; c++) for (int q = 0; q < 3; q++) k[c][q] = 1 / MAX(den[yy / BLK][a][((yy & 1) * 2 + c) * 3 + q], 1e-9f);
			for (int x = a * BLK; x + 1 < MIN((a + 1) * BLK, tw); x += 2) for (int c = 0; c < 2; c++) { float g = ng[x + c] * k[c][0], r = g + ng[x + c + TP] * k[c][1], l = g + ng[x + c + 2 * TP] * k[c][2]; R[x + c] = CLAMP(r + 512, 0.f, 65535.f); Gr[x + c] = CLAMP(g + 512, 0.f, 65535.f); B[x + c] = CLAMP(l + 512, 0.f, 65535.f); }
		}
	}
	free(num); free(den); free(G);
}

/* Super-resolution: the middle half of the frame on a grid twice as fine. Its pixels fall
 * into four interleaved copies of the sensor grid, a quarter pixel off in x and y; for each
 * copy the gathering is the same as above. The shake of the hand supplies the samples in between. */
#define RX0 ((W / 4 + 8) / 16 * 16)
#define RY0 ((H / 4 + 8) / 16 * 16)
#define SBX (W / 2 / BLK)        /* blocks of the sensor that are covered */
#define SBY ((H / 2 + BLK - 1) / BLK)
#define SW 16                    /* tile: blocks across */
#define SNX ((SBX + SW) / SW)
static void merge_fine(int s, void *p)
{
	Job *j = p; const int rb = s / SNX, by = RY0 / BLK + rb, bx = RX0 / BLK + s % SNX * SW, y0 = by * BLK, X0 = bx * BLK; enum { TP = SW * BLK, CAPX = TP + 96, CAPY = BLK + 32 };
	float *num = calloc((size_t) 4 * BLK * TP * 3, 4), (*den)[4][12] = calloc(SW, sizeof *den), *G = malloc(CAPX * CAPY * 4 * 2 + CAPX * (CAPY + 4) * 4), *D = G + CAPX * CAPY, *tmp = D + CAPX * CAPY;
	for (int i = 0; i < j->n; i++) {
		if (i != j->ref && j->drop[i] < .15f) continue;
		float U[SW], V[SW]; int ul = 1 << 30, uh = -ul, vl = ul, vh = -ul;
		for (int a = 0; a < SW; a++) { flow_at(j, i, (bx + a) * 8 + 4, by * 8 + 4, &U[a], &V[a]); U[a] *= 2; V[a] *= 2; if (j->trust[i][by][bx + a] <= 0) continue; int u = floorf(U[a]), v = floorf(V[a]); ul = MIN(ul, u - 1); uh = MAX(uh, u + 2); vl = MIN(vl, v - 1); vh = MAX(vh, v + 2); }
		if (vl > vh) continue;
		int a0 = y0 + vl - 1, a1 = MIN(y0 + BLK + vh + 1, a0 + CAPY), c0 = MAX((X0 + ul - 4) & ~1, 0), c1 = MIN(MIN(X0 + TP + uh + 4, W), c0 + CAPX); if (c1 - c0 < 8) continue;
		complete(j->rows, j->raw[i], a0, a1, c0, c1, CAPX, G, D, tmp);
		for (int a = 0; a < SW; a++) {
			float t0 = j->trust[i][by][bx + a] * j->sharp[i]; if (t0 <= 0) continue;
			for (int f = 0; f < 4; f++) {
				float uu = U[a] + (f & 1 ? .25f : -.25f), vv = V[a] + (f & 2 ? .25f : -.25f); int iu = lrintf(uu), iv = lrintf(vv), x0 = X0 + a * BLK; if (y0 + iv - 1 < a0 || y0 + BLK + iv + 1 > a1 || x0 + iu - 3 < c0 || x0 + BLK + iu + 3 > c1) continue;
				float fu = uu - iu, fv = vv - iv, wg[9], wd[9]; const float lerp = .03f; /* measured green rules; interpolated only fills holes */
				for (int t = 0; t < 9; t++) { float dx = t % 3 - 1 - fu, dy = t / 3 - 1 - fv, r2 = dx * dx + dy * dy; wg[t] = t0 * (expf(-r2 / (2 * .30f * .30f)) + 1e-4f); wd[t] = t0 * expf(-r2 / (2 * .65f * .65f)); }
				for (int yy = 0; yy < BLK; yy++) {
					int sy = y0 + yy + iv; const float *g = G + (size_t) (sy - a0) * CAPX + iu - c0, *d = D + (size_t) (sy - a0) * CAPX + iu - c0; float *ng = num + (size_t) (f * BLK + yy) * 3 * TP - X0, *mid = ng + (sy & 1 ? 2 : 1) * TP, *out = ng + (sy & 1 ? 1 : 2) * TP;
					v4 wv[9]; for (int t = 0; t < 9; t++) for (int k = 0; k < 4; k++) wv[t][k] = ((x0 + k + iu + t % 3 - 1 + sy + t / 3 - 1) & 1) ? wg[t] : wg[t] * lerp;
					for (int x = x0; x < x0 + BLK; x += 4) {
						const float *p = g + x, *q = d + x;
						*(v4 *) (ng + x) += wv[0] * LD(p-PW-1) + wv[1] * LD(p-PW) + wv[2] * LD(p-PW+1) + wv[3] * LD(p-1) + wv[4] * LD(p) + wv[5] * LD(p+1) + wv[6] * LD(p+PW-1) + wv[7] * LD(p+PW) + wv[8] * LD(p+PW+1);
						*(v4 *) (mid + x) += wd[3] * LD(q-1) + wd[4] * LD(q) + wd[5] * LD(q+1);
						*(v4 *) (out + x) += wd[0] * LD(q-PW-1) + wd[1] * LD(q-PW) + wd[2] * LD(q-PW+1) + wd[6] * LD(q+PW-1) + wd[7] * LD(q+PW) + wd[8] * LD(q+PW+1);
					}
					if (yy < 2) for (int k = 0; k < 2; k++) { float *q = den[a][f] + (yy * 2 + k) * 3; for (int t = 0; t < 9; t++) { int sx = x0 + k + iu + t % 3 - 1, r = sy + t / 3 - 1; q[0] += ((sx + r) & 1) ? wg[t] : wg[t] * lerp; if ((sx & 1) == (r & 1)) q[r & 1 ? 2 : 1] += wd[t]; } }
				}
			}
		}
	}
	for (int f = 0; f < 4; f++) for (int yy = 0; yy < BLK; yy++) {
		int Y = 2 * (y0 - RY0 + yy) + (f >> 1); if (Y >= H) break; const float *ng = num + (size_t) (f * BLK + yy) * 3 * TP; size_t row = (size_t) Y * W;
		for (int x = 0; x < TP; x++) { int X = 2 * (X0 - RX0 + x) + (f & 1); if (X >= W) break; const float *q = den[x / BLK][f] + ((yy & 1) * 2 + (x & 1)) * 3; float g = ng[x] / MAX(q[0], 1e-9f), r = g + ng[x + TP] / MAX(q[1], 1e-9f), l = g + ng[x + 2 * TP] / MAX(q[2], 1e-9f); j->mrg[0][row + X] = CLAMP(r + 512, 0.f, 65535.f); j->mrg[1][row + X] = CLAMP(g + 512, 0.f, 65535.f); j->mrg[2][row + X] = CLAMP(l + 512, 0.f, 65535.f); }
	}
	free(num); free(den); free(G);
}

/* ---- finish ---- */
static inline void colour(const Job *j, size_t i, float *o)
{
	float r = j->mrg[0][i] - 512.f, g = j->mrg[1][i] - 512.f, b = j->mrg[2][i] - 512.f; const float *m = j->m;
	o[0] = (m[0] * r + m[1] * g + m[2] * b) * j->norm; o[1] = (m[3] * r + m[4] * g + m[5] * b) * j->norm; o[2] = (m[6] * r + m[7] * g + m[8] * b) * j->norm;
}
#define LUMA(o) (.2126f * (o)[0] + .7152f * (o)[1] + .0722f * (o)[2])
static int cmpf(const void *a, const void *b) { float x = *(const float *) a, y = *(const float *) b; return (x > y) - (x < y); }

#define DS 8
static void analyse(Job *j)
{
	j->norm = 1 / WHITE; int w = j->lw = W / DS, h = j->lh = H / DS; size_t n = (size_t) w * h; float *Y = malloc(n * 4), *s = malloc(n * 4), *L = malloc(n * 4);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float a = 0; for (int k = 0; k < 4; k++) { float o[3]; colour(j, (size_t) (y * DS + 1 + (k >> 1) * 4) * W + x * DS + 1 + (k & 1) * 4, o); a += LUMA(o); } Y[y * w + x] = MAX(a / 4, 1e-5f); }
	memcpy(s, Y, n * 4); qsort(s, n, 4, cmpf); float p97 = MAX(s[(size_t) (n * .97)], .02f); j->norm *= j->ev / p97;
	for (size_t i = 0; i < n; i++) L[i] = flog2(MAX(Y[i] * j->ev / p97, 1e-4f));
	for (int k = 0; k < 4; k++) j->ab[k] = malloc(n * 4);
	guide(L, L, w, h, 90 / DS, .35f, j->ab[0], j->ab[1]); guide(L, L, w, h, 24 / DS, .08f, j->ab[2], j->ab[3]);
	/* noise of the merged image: 15th percentile of the local high-pass energy, var = noise^2 * Y */
	int c = 0; for (int y = 64; y < H - 80; y += 48) for (int x = 64; x < W - 80 && c < (int) n; x += 48) { float q[12][12], m = 0, v = 0; for (int a = 0; a < 12; a++) for (int b = 0; b < 12; b++) { float o[3]; colour(j, (size_t) (y + a) * W + x + b, o); q[a][b] = LUMA(o); m += q[a][b]; } m /= 144; for (int a = 1; a < 11; a++) for (int b = 1; b < 11; b++) { float d = q[a][b] - (q[a-1][b-1] + q[a-1][b] + q[a-1][b+1] + q[a][b-1] + q[a][b] + q[a][b+1] + q[a+1][b-1] + q[a+1][b] + q[a+1][b+1]) / 9; v += d * d; } if (m > .02f && m < .9f) s[c++] = v / 100 / m; }
	qsort(s, c, 4, cmpf); j->noise = c > 10 ? sqrtf(s[c * 15 / 100] * 1.15f) : .02f;
	free(Y); free(s); free(L);
}
static uint8_t g_srgb[4097];
static void blur1(const float *in, float *out, int w, int h, const float *k, float *t)
{ /* separable 7-tap, symmetric; borders clamp */
	for (int y = 0; y < h; y++) { const float *s = in + (size_t) y * w; float *d = t + (size_t) y * w; for (int x = 3; x < w - 3; x++) d[x] = k[0] * s[x] + k[1] * (s[x-1] + s[x+1]) + k[2] * (s[x-2] + s[x+2]) + k[3] * (s[x-3] + s[x+3]); for (int x = 0; x < 3; x++) { d[x] = s[x]; d[w - 1 - x] = s[w - 1 - x]; } }
	for (int y = 0; y < h; y++) { const float *r[7]; for (int i = -3; i <= 3; i++) r[i + 3] = t + (size_t) CLAMP(y + i, 0, h - 1) * w; float *d = out + (size_t) y * w; for (int x = 0; x < w; x++) d[x] = k[0] * r[3][x] + k[1] * (r[2][x] + r[4][x]) + k[2] * (r[1][x] + r[5][x]) + k[3] * (r[0][x] + r[6][x]); }
}
#define FS 64                    /* output tile height, width */
#define FW 256
#define FNX ((PPP_OUT_W + FW - 1) / FW)
#ifdef PROF
static _Atomic long prof[8];
#define MARK(k) do { double t_ = now_ms(); prof[k] += (long) ((t_ - tp) * 1000); tp = t_; } while (0)
#else
#define MARK(k)
#endif
static void finish_strip(int s, void *p)
{
#ifdef PROF
	double tp = now_ms();
#endif
	Job *j = p; const int FM = j->fine ? MIN(28, PPP_CROP) : 12; /* margin */ int y0 = PPP_CROP + s / FNX * FS, y1 = MIN(y0 + FS, H - PPP_CROP), a0 = y0 - FM, h = (y1 - y0 + 2 * FM + 1) & ~1;
	int x0 = PPP_CROP + s % FNX * FW, x1 = MIN(x0 + FW, W - PPP_CROP), b0 = x0 - FM, w = (x1 - x0 + 2 * FM + 1) & ~1; size_t n = (size_t) w * h;
	float *buf = malloc(n * 4 * 12), *C[3], *Y = buf + 3 * n, *S = buf + 4 * n, *A = buf + 5 * n, *B = buf + 6 * n, *T = buf + 7 * n, *X = buf + 8 * n, *E = buf + 9 * n, *Q = buf + 10 * n, *Z = buf + 11 * n;
	for (int c = 0; c < 3; c++) C[c] = buf + c * n;
	for (int y = 0; y < h; y++) { size_t src = (size_t) (a0 + y) * W + b0, d = (size_t) y * w; for (int x = 0; x < w; x++) { float o[3]; colour(j, src + x, o); float l = MAX(LUMA(o), 1e-4f); Y[d + x] = l; C[0][d + x] = o[0] - l; C[1][d + x] = o[1] - l; C[2][d + x] = o[2] - l; } }
	MARK(0);
	/* lone pixels outside the range of all eight neighbours are defects, not detail */
	memcpy(X, Y, n * 4);
	for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) { const float *q = X + (size_t) y * w + x; float lo = MIN(MIN(MIN(q[-1], q[1]), MIN(q[-w], q[w])), MIN(MIN(q[-w-1], q[-w+1]), MIN(q[w-1], q[w+1]))), hi = MAX(MAX(MAX(q[-1], q[1]), MAX(q[-w], q[w])), MAX(MAX(q[-w-1], q[-w+1]), MAX(q[w-1], q[w+1]))); Y[(size_t) y * w + x] = CLAMP(q[0], lo * .97f, hi * 1.03f); }
	for (size_t i = 0; i < n; i++) S[i] = sqrtf(Y[i]);
	MARK(1);
	/* chroma at half size, guided by luma */
	int hw = w / 2, hh = h / 2; size_t hn = (size_t) hw * hh; float *g = malloc(hn * 4 * 4), *cc = g + hn, *ca = cc + hn, *cb = ca + hn, eps = 6.25f * j->noise * j->noise;
	for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) { const float *q = S + (size_t) 2 * y * w + 2 * x; g[(size_t) y * hw + x] = .25f * (q[0] + q[1] + q[w] + q[w + 1]); }
	for (int c = 0; c < 3; c += 2) {
		for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) { const float *q = C[c] + (size_t) 2 * y * w + 2 * x; cc[(size_t) y * hw + x] = .25f * (q[0] + q[1] + q[w] + q[w + 1]); }
		guide(g, cc, hw, hh, 3, eps, ca, cb);
		/* a sample of noise spreads over several fine pixels: smooth again, twice as wide */
		if (j->fine) { for (size_t i = 0; i < hn; i++) cc[i] = ca[i] * g[i] + cb[i]; guide(g, cc, hw, hh, 7, 4 * eps, ca, cb); }
		for (int y = 0; y < h; y++) { float fy = CLAMP((y - .5f) * .5f, 0.f, hh - 1.001f); int yi = fy; fy -= yi; const float *a = ca + (size_t) yi * hw, *b = cb + (size_t) yi * hw; float *o = C[c] + (size_t) y * w; const float *q = S + (size_t) y * w;
			for (int x = 0; x < w; x++) { int xi = (x - 1) >> 1; float fx = (x & 1) ? .25f : .75f; if (x & 1) xi = x >> 1; xi = CLAMP(xi, 0, hw - 2); if (!x) fx = 0; float aa = (1-fy)*((1-fx)*a[xi]+fx*a[xi+1])+fy*((1-fx)*a[xi+hw]+fx*a[xi+hw+1]), bb = (1-fy)*((1-fx)*b[xi]+fx*b[xi+1])+fy*((1-fx)*b[xi+hw]+fx*b[xi+hw+1]); o[x] = aa * q[x] + bb; } }
	}
	free(g);
	for (size_t i = 0; i < n; i++) C[1][i] = -(.2126f * C[0][i] + .0722f * C[2][i]) / .7152f; /* luma of the chroma part is zero */
	MARK(2);
	self_guide(S, A, w, h, j->fine ? 3 : 2, (j->fine ? 5.f : 2.4f) * j->noise * j->noise, B); /* scratch: B T X E */
	for (size_t i = 0; i < n; i++) { float v = MAX(A[i], .01f); X[i] = v * v; }
	MARK(3);
	/* sharpen: three damped Richardson-Lucy steps, only where the signal beats the noise */
	static const float k1[4] = { .3196f, .2320f, .0888f, .0194f } /* sigma 1.25 */, k3[4] = { .1752f, .1657f, .1403f, .1064f } /* wide */;
	static const float kf[4] = { .2161f, .1907f, .1311f, .0702f } /* sigma 2 */; const float *ks = j->fine ? kf : k1;
	memcpy(E, X, n * 4);
	for (int it = 0; it < (j->fine ? 5 : 3); it++) { blur1(E, Q, w, h, ks, T); for (size_t i = 0; i < n; i++) Q[i] = X[i] / MAX(Q[i], 1e-5f); blur1(Q, Z, w, h, ks, T); for (size_t i = 0; i < n; i++) { float r = Z[i]; E[i] *= r * r; } } /* squared: over-relaxed, worth about twice the steps */
	blur1(X, Q, w, h, k3, T); for (size_t i = 0; i < n; i++) { float d = X[i] - Q[i]; A[i] = d * d; } blur1(A, Z, w, h, k3, T);
	float n2 = j->noise * j->noise;
	for (int y = 2; y < h - 2; y++) for (int x = 2; x < w - 2; x++) { size_t i = (size_t) y * w + x; float v = n2 * MAX(Q[i], 1e-3f), m = CLAMP((Z[i] - 1.2f * v) / (5 * v), 0.f, 1.f); const float *q = X + i; float lo = q[0], hi = q[0]; if (m <= 0) { B[i] = q[0]; continue; }
#define MM(o) { float t = q[o]; lo = MIN(lo, t); hi = MAX(hi, t); }
		MM(-1) MM(1) MM(-w) MM(w) MM(-w-1) MM(-w+1) MM(w-1) MM(w+1) MM(-2) MM(2) MM(-2*w) MM(2*w)
		float mg = .15f * (hi - lo); B[i] = q[0] + m * (CLAMP(E[i], MAX(lo - mg, .6f * lo), hi + mg) - q[0]); }
	MARK(4);
	/* tone */
	for (int y = FM; y < FM + y1 - y0; y++) {
		uint8_t *o = j->rgb + ((size_t) (a0 + y - PPP_CROP) * PPP_OUT_W + x0 - PPP_CROP) * 3; size_t d = (size_t) y * w; float fy = CLAMP((a0 + y + .5f) / DS - .5f, 0.f, j->lh - 1.001f); int yi = fy; fy -= yi; float V[4][W / DS + 1];
		for (int k = 0; k < 4; k++) { const float *q = j->ab[k] + (size_t) yi * j->lw; for (int x = b0 / DS - 1; x <= MIN((b0 + w) / DS + 1, j->lw - 1); x++) V[k][x] = (1 - fy) * q[x] + fy * q[x + j->lw]; if ((b0 + w) / DS + 1 >= j->lw - 1) V[k][j->lw] = V[k][j->lw - 1]; }
		int m = x1 - x0; float Lx[FW], ba[FW], nl[FW], rr[FW], gg[FW], bb[FW]; const float *restrict e = B + d + FM, *restrict xx = X + d + FM;
		for (int x = 0; x < m; x++) Lx[x] = flog2(e[x] > 1e-4f ? e[x] : 1e-4f);
		for (int x = 0; x < m; x++) {
			float fx = (x0 + x + .5f) / DS - .5f; int xi = fx; fx -= xi;
#define AT(k) (V[k][xi] + fx * (V[k][xi + 1] - V[k][xi]))
			float base = AT(0) * Lx[x] + AT(1), mid = AT(2) * Lx[x] + AT(3), t = CLAMP((base + 12) * 10, 0.f, 159.9f); int ti = t; t -= ti;
			ba[x] = CAL_TONE[ti] + t * (CAL_TONE[ti + 1] - CAL_TONE[ti]) + CAL_MID * (mid - base) + CAL_DETAIL * (Lx[x] - mid);
		}
		for (int x = 0; x < m; x++) nl[x] = fexp2(ba[x]);
		const float *restrict c0 = C[0] + d + FM, *restrict c1 = C[1] + d + FM, *restrict c2 = C[2] + d + FM;
		for (int x = 0; x < m; x++) {
			float v = xx[x], k = nl[x] / v, r = v + c0[x], g = v + c1[x], b = v + c2[x]; r = (r > 0 ? r : 0) * k; g = (g > 0 ? g : 0) * k; b = (b > 0 ? b : 0) * k;
			/* roll clipped colours towards white; rational curves stand in for 1-exp */
			float mx = r > g ? r : g; mx = mx > b ? mx : b; float ov = mx - .75f; ov = ov > 0 ? ov : 0; float tg = .75f + .25f * ov / (ov + .25f) + 0, q = ov > 0 ? tg / (mx + 1e-6f) : 1.f, wh = ov * ov / (ov * ov + 2.2f); tg = ov > 0 ? tg : 0;
			rr[x] = r * q * (1 - wh) + tg * wh; gg[x] = g * q * (1 - wh) + tg * wh; bb[x] = b * q * (1 - wh) + tg * wh;
		}
		for (int x = 0; x < m; x++) { rr[x] = sqrtf(rr[x]) * 4095.f + .5f; gg[x] = sqrtf(gg[x]) * 4095.f + .5f; bb[x] = sqrtf(bb[x]) * 4095.f + .5f; } /* index by square root: fine steps in the shadows */
		for (int x = 0; x < m; x++, o += 3) { o[0] = g_srgb[(int) rr[x]]; o[1] = g_srgb[(int) gg[x]]; o[2] = g_srgb[(int) bb[x]]; }
	}
	MARK(5);
	free(buf);
}

static int develop(uint8_t **frames, int n, const PppShot *shot, uint8_t *rgb, PppReport *rep)
{
	if (n < 1 || n > MAXN) return -1;
#ifdef __GLIBC__
	/* tiles allocate the same scratch over and over: do not hand it back in between */
	mallopt(M_MMAP_THRESHOLD, 16 << 20); mallopt(M_TRIM_THRESHOLD, 64 << 20);
#endif
	double t0 = now_ms(), t1, t2, t3; Job *j = calloc(1, sizeof *j); j->n = n; j->raw = frames; j->gain = shot->gain; j->ev = exp2f(shot->ev); j->fine = shot->superres == 2; j->rgb = rgb; j->trust = malloc(sizeof(float) * BX * BY * n);
	for (int i = 0; i <= 4096; i++) { float v = i / 4095.f; v = MIN(v * v, 1.f); g_srgb[i] = (v <= .0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - .055f) * 255 + .5f; }
	par(n, prep, j);
	double best = -1; for (int i = 0; i < n; i++) { double s = sharpness(&j->pyr[i]); j->sharp[i] = s; if (s > best) { best = s; j->ref = i; } }
	float rg = shot->wb_r, bg = shot->wb_b; if (rg <= 0 || bg <= 0) estimate_light(frames[j->ref], W, 1, &rg, &bg);
	lens_for(rg); color(rg, bg, j->m, j->wb);
	/* frames smeared by hand shake count less, the sharpest one leads */
	for (int i = 0; i < n; i++) { float q = j->sharp[i] / MAX(best, 1); j->sharp[i] = i == j->ref ? 1 : MAX(q * q * q, .02f); }
	par(n, align, j); par(n, trust, j); t1 = now_ms();
	for (int c = 0; c < 3; c++) j->mrg[c] = malloc((size_t) W * H * 2);
	j->rows = malloc(sizeof *j->rows); rows_init(j->rows, j->wb);
	if (j->fine) par(SNX * SBY, merge_fine, j); else par(MNX * MNY, merge_tile, j); free(j->rows); t2 = now_ms();
	for (int i = 0; i < n; i++) for (int l = 0; l < 5; l++) free(j->pyr[i].l[l]);
	analyse(j); par((PPP_OUT_H + FS - 1) / FS * FNX, finish_strip, j); t3 = now_ms();
#ifdef PROF
	static const char *nm[] = { "load", "despeckle", "chroma", "luma", "sharpen", "tone" }; for (int i = 0; i < 6; i++) fprintf(stderr, "%s %.0f  ", nm[i], prof[i] / 1e3); fputc('\n', stderr);
#endif
	if (rep) { memset(rep, 0, sizeof *rep); rep->reference = j->ref; for (int i = 0; i < n; i++) { rep->used += i == j->ref || j->drop[i] >= .15f; rep->shake = MAX(rep->shake, j->shake[i]); } rep->ms_align = t1 - t0; rep->ms_merge = t2 - t1; rep->ms_finish = t3 - t2; rep->ms_total = t3 - t0; rep->wb_r = rg; rep->wb_b = bg; }
	for (int c = 0; c < 3; c++) free(j->mrg[c]); for (int k = 0; k < 4; k++) free(j->ab[k]); free(j->trust); free(j);
#ifdef __GLIBC__
	malloc_trim(0);
#endif
	return 0;
}

#ifdef PPP_FRONT
const PppEngine ppp_front
#else
const PppEngine ppp_rear
#endif
	= { W, H, PPP_OUT_W, PPP_OUT_H, develop, estimate_light, light_from_cells, color, lens_table, { .734f, .411f }, set_defects, BLACK, NOISE_A };
