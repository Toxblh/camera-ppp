/* Burst merge and development.
 *
 * 1. align:  global offset, then 64 px tiles down to sub-pixel, fitted to an
 *            affine and slightly bent motion plus a smooth local rest
 * 2. merge:  gather actual CFA samples around their subpixel positions,
 *            then reconstruct shared detail and recover clipped green.
 *            At 2x sample four interleaved grids in the centre crop.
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
#if defined(__ARM_NEON) && !defined(PPP_SCALAR)
#include <arm_neon.h>
#define SIMD 1
#else
#define SIMD 0
#endif
#ifdef __GLIBC__
#include <malloc.h>
#endif

/* sensor specific constants; process-front.c includes this file with PPP_FRONT set */
#ifdef PPP_FRONT
#define W 3232
#define H 2432
#define PPP_CROP 16
#define BLACK 4.f
#define BLACK10 16.f
/* Single-sample variance in legacy DN, before shading and white balance.
 * The public coefficient is the one for current native captures. */
#define NOISE_A .045f
static int g_plain;   /* the sensor's pixel filter is off (driver/): twice the noise, but white, and no tint in the dark */
static void set_plain(int on) { g_plain = on; }
static inline void noise_params(float gain, int wide, int plain, float *shot, float *read)
{
	(void)wide;
	if (plain) { *shot = .0875f*gain; *read = .04f + .024f*gain*gain; }
	else { *shot = NOISE_A*gain; *read = .3f + .015f*gain*gain; }
}
/* The sensor's own pixel filter (register 0x5000, on in the driver) smears noise along the rows: neighbours of a colour agree by
 * .2, so averaging a few of them helps less than for white noise, and in the dark nearly all of it is read noise. */
#define READ_SEEN 1.f
#define LENS_NOISE .5f   /* the filters were set by eye on corners lifted already: more would take the weave of cloth */
#define LUMA_N .2f
#define MATRIX CAL_FRONT_M       /* fitted in lamp light (tools/fit-front.py), its neutral point is that lamp */
#define MATRIX_DAY CAL_FRONT_M_DAY   /* the factory's, neutral is neutral */
/* colour response against the rear sensor: light estimates are kept in rear terms, and white is what was seen as the light. The lamp's matrix used
 * to have a white of its own, 1.168 and 1.005: with what the estimate says of the same lamp that made whites violet. */
#define SEE_R 1.13f
#define SEE_B 1.14f
#define WARM_B .05f   /* the blue taken away under lamps: with the .09 of the rear camera the same wall, cloth, fur and cardboard came out 5 yellower (Lab b) than there */
/* Plausible lights, in rear terms: warm lamp, D50, blue sky. The factory's whites (HZ, A, TL84, D50, D65), brought to this module by the white in its
 * memory, lie within 4 % of this line; from the rear camera's line they were 9 to 20 % off, which passed for a green tint. */
#define LIGHTS { { logf(.86f), logf(.35f) }, { logf(.51f), logf(.538f) }, { logf(.39f), logf(.74f) } }
#define FOCAL 2625.    /* pixels: 2.94 mm */
#define LENS_SPAN .12f   /* the sides have the red of daylight from D50 on */
#define LSC_WARM CAL_FRONT_WARM
#define LSC_DAY CAL_FRONT_DAY
#else
#define W 4208
#define H 3120
#define PPP_CROP 48
#define BLACK 15.7f
/* The phase vs ordinary green fit crosses unity at 64.39. The old
 * byte stream lost ~1.5 codes to truncation before black subtraction. */
#define BLACK10 64.4f
#define NOISE_A .172f
static void set_plain(int on) { (void) on; }
static inline void noise_params(float gain, int wide, int plain, float *shot, float *read)
{
	(void) plain;
	/* The older, digitally amplified byte recordings have a higher floor. */
	*shot = (wide ? NOISE_A : .170f)*gain;
	*read = wide ? .04f + .105f*gain*gain : .2f*gain*gain;
}
/* how much of the sensor's noise is left in the luma: photon part, and the share of the read part */
#define READ_SEEN .45f
#define LENS_NOISE 1.f   /* how much of what the lens correction adds to the noise the filters hear of */
#define LUMA_N .2f
#define MATRIX CAL_M
#define MATRIX_DAY CAL_DAY
#define SEE_R 1.f
#define SEE_B 1.f
#define WARM_B .09f
#define LSC_WARM CAL_LSC_WARM
#define LSC_DAY CAL_LSC_DAY
#define LIGHTS { { logf(.86f), logf(.35f) }, { logf(CAL_WHITE_DAY[0]), logf(CAL_WHITE_DAY[1]) }, { logf(.48f), logf(.90f) } }
#define FOCAL 3400.    /* pixels, as shaken bursts have it, 170 px off */
#define LENS_SPAN .25f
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
_Static_assert(!(W%BLK) && !(H%BLK), "CFA and motion grids require complete blocks");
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
	float acc[W/8] = {0}; int n = 0;
	for (int y = 0; y < MIN(r, h); y++) { for (int x = 0; x < w; x++) acc[x] += tmp[(size_t) y * w + x]; n++; }
	for (int y = 0; y < h; y++) {
		if (y + r < h) { const float *p = tmp + (size_t) (y + r) * w; for (int x = 0; x < w; x++) acc[x] += p[x]; n++; }
		if (y - r - 1 >= 0) { const float *p = tmp + (size_t) (y - r - 1) * w; for (int x = 0; x < w; x++) acc[x] -= p[x]; n--; }
		float k = 1.f / n, *o = out + (size_t) y * w; for (int x = 0; x < w; x++) o[x] = acc[x] * k;
	}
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
/* Self-guided tone base. The guide and input are both log luminance. */
static void tone_guide(const float *I, int w, int h, int r, float eps, float *a, float *b, float *scratch)
{
	size_t n = (size_t)w*h;
	float *mean = scratch, *square = mean+n, *var = square+n, *tmp = var+n;
	void (*box)(const float *, float *, int, int, int, float *) = r <= 3 ? box_small : box_large;
	box(I,mean,w,h,r,tmp);
	for (size_t i = 0; i < n; i++) square[i] = I[i]*I[i];
	box(square,var,w,h,r,tmp);
	for (size_t i = 0; i < n; i++) {
		float v = MAX(var[i]-mean[i]*mean[i],0.f);
		square[i] = v/(v+eps);
		mean[i] *= 1-square[i];
	}
	box(square,a,w,h,r,tmp); box(mean,b,w,h,r,tmp);
}

/* ---- calibration ---- */
static float g_lsc[3][289];
static void lens_for(float rg)
{ /* blend the two libcamera tables by light colour */
	float k = CLAMP((CAL_LAMP[0] - rg) / LENS_SPAN, 0.f, 1.f);
	for (int c = 0; c < 3; c++) for (int i = 0; i < 289; i++) {
		float v = LSC_WARM[c][i] * (1 - k) + LSC_DAY[c][i] * k;
#ifndef PPP_FRONT
		if (c != 1) { float x = (i % 17 - 8) / 8.f, y = (i / 17 - 8) / 8.f, r2 = MIN((x * x * W * W + y * y * H * H) / (float) (W * W + H * H), 1.f); const float *s = CAL_SHADE + (c ? 2 : 0); v *= expf((1 - k) * (s[0] * r2 + s[1] * r2 * r2)); }
#endif
		g_lsc[c][i] = v;
	}
}
static const float *lens_table(int c) { if (g_lsc[1][0] == 0) lens_for(CAL_LAMP[0]); return g_lsc[c]; }

/* How warm a light is, told by its red against its blue and given as the r/g of a light on the lamp-daylight line. A green tint
 * (LED and fluorescent street lights) changes both alike and must not pass for coolness. */
static float warmth(float rg, float bg) { return expf((logf(rg / bg) - 1.328f) / 2.84f); }
/* What the camera thread knows of the scene: gain and light (time x gain, us). */
static __thread float g_gain = 1, g_dim;   /* the photo thread asks as well */
static void scene(float gain, float ev) { g_gain = gain; float t = CLAMP(logf(MAX(ev, 1.f) / 12000) / logf(8.f), 0.f, 1.f); g_dim = t * t * (3 - 2 * t); }
/* What the black level of each colour site has over BLACK10, 10-bit units, order R G / G B. It grows with the gain, unlike
 * for unlike sites, and left the dark parts green (tools/black.c, the level after it has settled for three seconds). */
static void black_sites(float gain, float o[4])
{
#ifdef PPP_FRONT
	/* falls instead, green most; there at once after a change of gain */
	static const float filtered[4][5] = { { 1, .1f, .2f, .2f, .3f }, { 4, -.3f, -.15f, -.15f, -.28f }, { 8, -1.43f, -2.15f, -1.87f, -.95f }, { 16, -2.4f, -4.1f, -3.7f, -1.5f } };
	static const float open[4][5] = { { 1, .13f, .24f, -.07f, -.02f }, { 4, -.24f, -.28f, -.72f, -.84f }, { 8, -1.05f, -1.66f, -2.84f, -1.21f }, { 16, -1.67f, -2.94f, -5.31f, -2.13f } }; const float (*at)[5] = g_plain ? open : filtered;
	int k = 0; while (k < 2 && gain > at[k+1][0]) k++; const float t = CLAMP((gain - at[k][0]) / (at[k+1][0] - at[k][0]), 0.f, 1.f); for (int i = 0; i < 4; i++) o[i] = at[k][i+1] + t * (at[k+1][i+1] - at[k][i+1]);
#else
	static const float at[5][2] = { { 1, .27f }, { 4, 1.3f }, { 8, 1.5f }, { 14, .5f }, { 16, .5f } }; float b = at[0][1];
	for (int i = 0; i < 4; i++) if (gain > at[i][0]) b = at[i][1] + (at[i+1][1] - at[i][1]) * MIN((gain - at[i][0]) / (at[i+1][0] - at[i][0]), 1.f);
	o[0] = b; o[1] = b + .15f * gain; o[2] = b + .01f * gain; o[3] = b + .09f * gain;
#endif
}
static void color(float rg, float bg, float m[9], float g[3])
{
	/* keep some of the warmth of lamp light, as the reference phone does */
	float warm = CLAMP(1 - (.80f - warmth(rg, bg)) / .2f, 0.f, 1.f);
	for (int i = 0; i < 9; i++) m[i] = MATRIX[i] * warm + MATRIX_DAY[i] * (1 - warm); g[0] = (1 + .09f * warm) / (rg * SEE_R); g[1] = 1; g[2] = (1 - WARM_B * warm) / (bg * SEE_B);
}

static void light_from_cells(const float cells[48 * 64][3], float *orr, float *obb)
{
	/* plausible lights lie on a bent line in log(r/g), log(b/g): lamp, daylight (measured), shade */
	const float P[3][2] = LIGHTS; float len[2], all; for (int i = 0; i < 2; i++) len[i] = hypotf(P[i+1][0] - P[i][0], P[i+1][1] - P[i][1]); all = len[0] + len[1];
	/* Second axis: green tint, a factor on both ratios. Hardly any by day, when grass and trees would pass for it; up to a third
	 * in the dark, where the light is made by lamps. The greatest agreement of cells wins, weighed by how likely such a light is. */
	enum { NT = 48, NG = 24 }; const float G0 = -.06f, DG = .017f, wide = .035f + .13f * g_dim; float hist[NT][NG], sm[NT][NG]; memset(hist, 0, sizeof hist); lens_table(0);
	for (int cy = 1; cy < 48; cy++) for (int cx = 1; cx < 64; cx++) {
		float s[3]; memcpy(s, cells[cy * 64 + cx], sizeof s); int li = (cy * 16 / 48) * 17 + cx * 16 / 64;
		for (int c = 0; c < 3; c++) s[c] *= g_lsc[c][li];
		s[0] /= SEE_R; s[2] /= SEE_B; if (s[1] < 4 || s[0] < 1 || s[2] < 1) continue;
		/* along u - v the tint cancels: that gives the place on the line, what is left is the tint */
		float u = logf(s[0] / s[1]), v = logf(s[2] / s[1]), d = u - v, t, at; int k = d < P[1][0] - P[1][1]; float a0 = P[k][0] - P[k][1], a1 = P[k+1][0] - P[k+1][1]; at = (d - a0) / (a1 - a0);
		if (at < -.15f || at > 1.15f) continue; at = CLAMP(at, 0.f, 1.f); float tint = P[k][0] + at * (P[k+1][0] - P[k][0]) - u; t = (k * len[0] + at * len[k]) / all * (NT - 1); float g = (tint - G0) / DG;
		if (g < 0 || g >= NG - 1) continue; int i = (int) t, j = (int) g; float w = sqrtf(MIN(s[1], 120.f)), ft = t - i, fg = g - j;
		hist[i][j] += w * (1 - ft) * (1 - fg); hist[i][j+1] += w * (1 - ft) * fg; if (i < NT - 1) { hist[i+1][j] += w * ft * (1 - fg); hist[i+1][j+1] += w * ft * fg; }
	}
	float best = -1; int bt = 8, bg_ = 4;
	for (int i = 0; i < NT; i++) for (int j = 0; j < NG; j++) {
		float q = 0; for (int y = -4; y <= 4; y++) for (int x = -3; x <= 3; x++) if (i + y >= 0 && i + y < NT && j + x >= 0 && j + x < NG) q += hist[i+y][j+x] * (5 - abs(y)) * (4 - abs(x));
		float tint = G0 + j * DG; sm[i][j] = q * expf(-tint * tint / (2 * wide * wide)); if (sm[i][j] > best) { best = sm[i][j]; bt = i; bg_ = j; }
	}
	/* Things are rarely bluer than their light, but wood, skin and brown are redder: a wooden floor used to pass for the lamp and turned
	 * white things violet. Under lamps the coolest peak wins that stands clear of the others and has four tenths of the greatest. */
	if (g_dim > 0) {
		const float need = best * (1 - .6f * g_dim); float peak[NT], low = best; int at[NT], from = bt;
		for (int i = 0; i < NT; i++) { peak[i] = 0; at[i] = 0; for (int j = 0; j < NG; j++) if (sm[i][j] > peak[i]) { peak[i] = sm[i][j]; at[i] = j; } }
		for (int i = from + 1; i < NT - 1; i++) { low = MIN(low, peak[i]); if (peak[i] >= need && peak[i] >= peak[i-1] && peak[i] > peak[i+1] && low < .75f * peak[i]) { bt = i; bg_ = at[i]; low = peak[i]; } }
	}
	double a = 0, c = 0, b = 1e-6; for (int y = -5; y <= 5; y++) for (int x = -4; x <= 4; x++) if (bt + y >= 0 && bt + y < NT && bg_ + x >= 0 && bg_ + x < NG) { float h = hist[bt+y][bg_+x]; a += h * (bt + y); c += h * (bg_ + x); b += h; }
	float t = best > 1 ? a / b / (NT - 1) : .15f, tint = best > 1 ? G0 + c / b * DG : 0;
	float at = t * all; int i = at > len[0]; if (i) at -= len[0]; at /= len[i]; *orr = expf(P[i][0] + at * (P[i+1][0] - P[i][0]) - tint); *obb = expf(P[i][1] + at * (P[i+1][1] - P[i][1]) - tint);
}
/* Both input formats share the noise model and the calibration in 8-bit DN. */
static inline unsigned sample(const uint8_t *p, size_t x, int wide)
{
	unsigned v = wide ? ((const uint16_t *)p)[x] : p[x]; return wide == 2 ? (v & 255) << 2 | v >> 14 : v;
}
static inline void put_sample(uint8_t *p, size_t x, int wide, unsigned v)
{
	if (wide) ((uint16_t *)p)[x] = v; else p[x] = v;
}
static void estimate_light(const uint8_t *raw, int stride, int bps, float *orr, float *obb)
{
	float cells[48 * 64][3], off[4] = { 0 }; memset(cells, 0, sizeof cells); if (bps == PPP_LIVE) black_sites(g_gain, off); const float lift[3] = { off[0] * .25f, (off[1] + off[2]) * .125f, off[3] * .25f };
	for (int cy = 1; cy < 48; cy++) for (int cx = 1; cx < 64; cx++) {
		int x0 = cx * (W / 64) & ~1, y0 = cy * (H / 49) & ~1; float s[3] = { 0 }; int clip = 0; int wide = bps == PPP_LIVE ? 2 : bps == 2;
		for (int j = 0; j < 16; j += 4) {
			const uint8_t *a = raw + (size_t)(y0 + 2 + j) * stride + x0 * (wide ? 2 : 1), *b = a + stride;
			float k = wide ? .25f : 1.f; /* wide 2: as the camera driver leaves the samples */
			for (int i = 0; i < 16; i += 2) {
				float g = (sample(a,i+1,wide) + sample(b,i,wide)) * k;
				s[0] += sample(a,i,wide) * k; s[1] += g * .5f; s[2] += sample(b,i+1,wide) * k; clip |= g > 480;
			}
		}
		if (!clip) for (int c = 0; c < 3; c++) cells[cy * 64 + cx][c] = s[c] / 32 - (wide ? BLACK10*.25f + lift[c] : BLACK);
	}
	light_from_cells(cells, orr, obb);
}

/* ---- shared job ---- */
/* Horizontal interpolation of the 17 lens rows. */
typedef struct { float lens[3][17][W]; } Rows;
typedef struct { uint16_t *l[5]; int w[5], h[5]; } Pyr;
typedef struct Job {
	atomic_int failed, nspecks; uint8_t *mark;
	int n, ref, wide, deep; uint8_t **raw; float shot, read, black; Pyr pyr[MAXN];
	float fu[MAXN][TY][TX], fv[MAXN][TY][TX];   /* flow, half-size pixels */
	float (*trust)[BY][BX]; float shake[MAXN], drop[MAXN], sharp[MAXN];
	float wb[3], m[9]; Rows *rows;
	uint16_t *mrg[3], *clean[3]; float power[BY][BX], crisp[BY][BX], width[BY][BX], means[BY][BX][4];
	float tone[161], head;      /* tone curve of this photo; how far its lights reach over white, stops */
	uint8_t *gain; float gain_max;
	float norm, spread, ev; int fine; float *ab[4], *hue; int lw, lh;
	uint8_t *rgb;
	struct Job *shorts; float less, burnt; uint8_t *hot, *lift; uint8_t (*need)[BX];   /* bracketing, see lights() */
} Job;

/* ---- preparation ---- */
static const unsigned *g_bad; static int g_nbad;
static void set_defects(const unsigned *l, int n) { g_nbad = 0; g_bad = l; g_nbad = n; }
static inline void repair(uint8_t *r, int k, int wide, int dx, int dy)
{
	int a = sample(r,k-dx,wide), b = sample(r,k+dx,wide);
	int c = sample(r,k-dy,wide), d = sample(r,k+dy,wide);
	int lo = MIN(MIN(a,b),MIN(c,d)), hi = MAX(MAX(a,b),MAX(c,d));
	put_sample(r,k,wide,(a+b+c+d-lo-hi+1)/2);
}

/* Specialise the hot loops for the two sample widths. Keep the alignment
 * pyramid in quarter DN too, including in the dark parts of a 10-bit shot. */
static inline void prepare_raw(uint8_t *r, int wide, int tol, uint16_t *g)
{
	int bytes = wide + 1;
	uint16_t line[W];
	for (int y = 2; y < H-2; y++) {
		uint8_t *restrict q = r + (size_t)y * W * bytes;
		const uint8_t *a = q - 2*W*bytes, *b = q + 2*W*bytes;
		memcpy(line,q,W*bytes);
		for (int x = 2; x < W-2; x++) {
			int l = sample((uint8_t *)line,x-2,wide), m = sample((uint8_t *)line,x+2,wide);
			int u = sample(a,x,wide), v = sample(b,x,wide), c = sample((uint8_t *)line,x,wide);
			int hi = MAX(MAX(l,m),MAX(u,v)), lo = MIN(MIN(l,m),MIN(u,v)), d = tol + (hi>>2);
			put_sample(q,x,wide,c > hi+d ? hi : c+d < lo ? lo : c);
		}
	}
	/* Three half-width lines keep the 3x3 binomial in cache. */
	uint16_t t[3][GW];
	for (int y = 0; y <= GH; y++) {
		const uint8_t *a = r + (size_t)2*MIN(y,GH-1)*W*bytes, *b = a + W*bytes;
		uint16_t *next = t[y%3];
		for (int x = 0; x < GW; x++) {
			unsigned v = sample(a,2*x,wide)+sample(a,2*x+1,wide)+sample(b,2*x,wide)+sample(b,2*x+1,wide);
			next[x] = wide ? (v+2)>>2 : v;
		}
		if (!y) continue;
		const uint16_t *mid = t[(y+2)%3], *prev = y == 1 ? mid : t[(y+1)%3];
		uint16_t *o = g+(y-1)*GW;
		o[0] = mid[0]; o[GW-1] = mid[GW-1];
		for (int x = 1; x < GW-1; x++) {
			int l = prev[x-1]+2*mid[x-1]+next[x-1];
			int m = prev[x]+2*mid[x]+next[x];
			int h = prev[x+1]+2*mid[x+1]+next[x+1];
			o[x] = (l+2*m+h+8)>>4;
		}
	}
}
static void prep(int i, void *p)
{
	Job *j = p; uint8_t *r = j->raw[i]; int wide = j->wide;
#ifndef PPP_FRONT
	/* Phase sites repeat every 16 columns. Walk each affected line once. */
	static const uint8_t pd[4][2] = { {0,9},{13,2},{16,1},{29,10} };
	for (int k = 0; k < 4; k++) for (int y = pd[k][0]; y < H-1; y += 32)
		for (int x = pd[k][1]; x < W-1; x += 16) {
			if (y) repair(r,y*W+x,wide,W-1,W+1);
			else put_sample(r,x,wide,(sample(r,W+x-1,wide)+sample(r,W+x+1,wide)+1)/2);
		}
	for (size_t k = 0; k < sizeof CAL_BAD / sizeof *CAL_BAD; k++) {
		int y = CAL_BAD[k][0], x = CAL_BAD[k][1];
		if (y >= 2 && x >= 2 && y < H-2 && x < W-2) repair(r,y*W+x,wide,2,2*W);
	}
#endif
	for (int k = 0; k < g_nbad; k++) {
		int y = g_bad[k]/W, x = g_bad[k]%W;
		if (y >= 2 && x >= 2 && y < H-2 && x < W-2) repair(r,g_bad[k],wide,2,2*W);
	}
	Pyr *P = &j->pyr[i]; int w = GW, h = GH;
	for (int l = 0; l < 5; l++) {
		P->w[l] = w; P->h[l] = h; P->l[l] = malloc((size_t)w*h*2);
		if (!P->l[l]) { j->failed = 1; return; }
		w /= 2; h /= 2;
	}
	int tol = CLAMP((int)(3.20f*sqrtf(j->shot*20+j->read)),8,60);
	if (wide) prepare_raw(r,1,tol*4,P->l[0]); else prepare_raw(r,0,tol,P->l[0]);
	for (int l = 1; l < 5; l++) { int pw = P->w[l - 1]; for (int y = 0; y < P->h[l]; y++) { const uint16_t *a = P->l[l-1] + (size_t) 2 * y * pw, *b = a + pw; uint16_t *o = P->l[l] + (size_t) y * P->w[l]; for (int x = 0; x < P->w[l]; x++) o[x] = (a[2*x] + a[2*x+1] + b[2*x] + b[2*x+1] + 2) >> 2; } }
}
/* Detail energy at quarter size; strong edges saturate. *noise: what the sensor's noise adds to it. In the dark that is most
 * of it, and smeared frames used to pass for sharp ones. NOISE_LAP was measured on
 * featureless noisy frames, gains 1 to 16. */
#define NOISE_LAP 4.4f
static double sharpness(const Job *j, const Pyr *p, double *noise)
{
	int w = p->w[1], h = p->h[1]; uint64_t s = 0, m = 0; size_t k = 0;
	for (int y = 4; y < h - 4; y += 2) { const uint16_t *a = p->l[1] + (size_t) y * w; for (int x = 4; x < w - 4; x++) { int d = 4 * a[x] - a[x - 1] - a[x + 1] - a[x - w] - a[x + w]; d = d * d; s += d > 25600 ? 25600 : d; m += a[x]; } k += w - 8; }
	*noise = NOISE_LAP * k * (j->shot * MAX(m * .25 / k - j->black, 0) + j->read);
	return (double) s;
}

/* ---- alignment ---- */
static uint64_t ssd(const uint16_t *a, int aw, const uint16_t *b, int bw, int w, int h)
{
	uint64_t s = 0;
	for (int y = 0; y < h; y++, a += aw, b += bw) {
		int x = 0;
#if SIMD && defined(__aarch64__)
		/* Each lane sums at most 34 squared 10-bit differences. */
		uint32x4_t acc = vdupq_n_u32(0);
		for (; x+8 <= w; x += 8) {
			uint16x8_t d = vabdq_u16(vld1q_u16(a+x),vld1q_u16(b+x));
			acc = vmlal_u16(acc,vget_low_u16(d),vget_low_u16(d));
			acc = vmlal_high_u16(acc,d,d);
		}
		s += vaddlvq_u32(acc);
#endif
		for (; x < w; x++) { int d = a[x]-b[x]; s += d*d; }
	}
	return s;
}
/* mean squared difference of a tile of the reference at (x,y) against img shifted by (u,v); huge if outside */
static double tile_cost(const Pyr *A, const Pyr *B, int l, int x, int y, int s, int u, int v)
{
	int w = A->w[l], h = A->h[l], x0 = MAX(MAX(x, -u), 0), y0 = MAX(MAX(y, -v), 0), x1 = MIN(MIN(x + s, w), w - u), y1 = MIN(MIN(y + s, h), h - v);
	if (x1 - x0 < s / 2 || y1 - y0 < s / 2) return 1e9;
	return ssd(A->l[l] + (size_t) y0 * w + x0, w, B->l[l] + (size_t) (y0 + v) * w + x0 + u, w, x1 - x0, y1 - y0) / 16. / (double) ((x1 - x0) * (y1 - y0));
}
static float para(double a, double b, double c) { double d = a - 2 * b + c; return d > 1e-9 ? CLAMP(.5 * (a - c) / d, -.5, .5) : 0; }

/* The quarter-size fit has already removed large motion. Solve both
 * components together at the finest level. Symmetric derivatives keep
 * sensor noise in the reference from pulling the solution towards zero. */
static void refine(const Pyr *A, const Pyr *B, int x, int y, int u, int v, double *r)
{
	r[2] = u; r[3] = v; r[4] = 0;
	if (x < 1 || y < 1 || x+TILE >= GW || y+TILE >= GH ||
	    x+u < 1 || y+v < 1 || x+u+TILE >= GW || y+v+TILE >= GH) return;
	int xx=0, yy=0, xy=0, xt=0, yt=0, tt=0;
	for (int k = 0; k < TILE; k += 2) {
		const uint16_t *a = A->l[0]+(y+k)*GW+x, *b = B->l[0]+(y+k+v)*GW+x+u;
		for (int j = 0; j < TILE; j++) {
			int gx = (a[j+1]-a[j-1]+b[j+1]-b[j-1])/2;
			int gy = (a[j+GW]-a[j-GW]+b[j+GW]-b[j-GW])/2;
			int dt = a[j]-b[j];
			xx += gx*gx; yy += gy*gy; xy += gx*gy;
			xt += gx*dt; yt += gy*dt; tt += dt*dt;
		}
	}
	double det = (double)xx*yy-(double)xy*xy, tr = xx+yy;
	if (det <= 0) return;
	double du = 2*((double)xt*yy-(double)yt*xy)/det;
	double dv = 2*((double)yt*xx-(double)xt*xy)/det;
	if (du*du + dv*dv > 4) return;
	double contrast = det / (tr*(tt + 1024.));
	r[2] += du; r[3] += dv; r[4] = MIN(2.,MAX(0.,contrast-.15));
}

/* Where the hand has moved the picture: affine, and bent, because a camera that turns moves the sides of the picture more than its
 * middle (a shift of 170 px is 48 px more in the corners), and because its rows are read one after another. X,Y -.5 to .5. */
#define BEND 6
static inline double bend(const double *c, double X, double Y) { return c[0]+c[1]*X+c[2]*Y+c[3]*X*X+c[4]*X*Y+c[5]*Y*Y; }

static void align(int i, void *p)
{
	Job *j = p; if (i == j->ref) { memset(j->fu[i], 0, sizeof j->fu[i]); memset(j->fv[i], 0, sizeof j->fv[i]); return; }
	const Pyr *A = &j->pyr[j->ref], *B = &j->pyr[i]; int gu = 0, gv = 0; double best = 1e18;
	for (int v = -16; v <= 16; v++) for (int u = -16; u <= 16; u++) { /* +-512 sensor px */
		int w = A->w[4], h = A->h[4], x0 = MAX(0, -u), y0 = MAX(0, -v), x1 = MIN(w, w - u), y1 = MIN(h, h - v);
		double c = ssd(A->l[4] + y0 * w + x0, w, B->l[4] + (y0 + v) * w + x0 + u, w, x1 - x0, y1 - y0) / 16. / (double) ((x1 - x0) * (y1 - y0)) + .002 * (u * u + v * v);
		if (c < best) { best = c; gu = u; gv = v; } }
	/* Refine the prediction from the level above. */
	double cu[2][BEND] = { { gu*2 }, { gv*2 } };
	for (int l = 3; l >= 0; l--) {
		int s = TILE, nx = (A->w[l] + s - 1) / s, ny = (A->h[l] + s - 1) / s, rad = l == 3 ? 3 : 1; double *R = malloc(nx * ny * 5 * sizeof *R); int k = 0;
		if (!R) { j->failed = 1; return; }
		for (int ty = 0; ty < ny; ty++) for (int tx = 0; tx < nx; tx++) {
			int x = tx * s, y = ty * s; float X = (x + s * .5f) / A->w[l] - .5f, Y = (y + s * .5f) / A->h[l] - .5f;
			int u0 = lrint(bend(cu[0], X, Y)), v0 = lrint(bend(cu[1], X, Y));
			double *r = R + 5*k++; r[0] = X; r[1] = Y;
			if (!l) { refine(A,B,x,y,u0,v0,r); continue; }
			int bu = u0, bv = v0;
			double lo = 1e18;
			for (int v = v0-rad; v <= v0+rad; v++) for (int u = u0-rad; u <= u0+rad; u++) {
				double q = tile_cost(A,B,l,x,y,s,u,v);
				if (q < lo) { lo = q; bu = u; bv = v; }
			}
			double a = tile_cost(A,B,l,x,y,s,bu-1,bv), b = tile_cost(A,B,l,x,y,s,bu+1,bv);
			double t = tile_cost(A,B,l,x,y,s,bu,bv-1), d = tile_cost(A,B,l,x,y,s,bu,bv+1);
			r[2] = bu + para(a,lo,b); r[3] = bv + para(t,lo,d);
			double curvature = MIN(a+b-2*lo,t+d-2*lo)/(lo+1);
			r[4] = MAX(MAX(a,b),MAX(t,d)) < 1e8 && curvature > .02 ? MIN(curvature,2.) : 0;
		}
		/* robust fit; the coarsest level has too few tiles for more than an affine one */
		const double e2 = l == 0 ? .25 : 1; const int m = l == 3 ? 3 : BEND; double nc[2][BEND]; memcpy(nc, cu, sizeof nc);
		for (int it = 0; it < 8; it++) {
			double M[BEND][BEND+2] = { {0} }, sw = 0;
			for (int q = 0; q < k; q++) { const double *r = R + 5 * q; if (r[4] <= 0) continue; const double X = r[0], Y = r[1], du = r[2] - bend(nc[0], X, Y), dv = r[3] - bend(nc[1], X, Y), w = l == 3 && !it ? r[4] : r[4] / (1 + (du * du + dv * dv) / e2), f[BEND+2] = { 1, X, Y, X * X, X * Y, Y * Y, r[2], r[3] }; sw += w; for (int a = 0; a < m; a++) for (int b = 0; b < BEND+2; b++) M[a][b] += w * f[a] * f[b]; }
			if (sw < .5) break;
			/* pull towards the level above, at first towards nothing: few tiles must not invent a rotation */
			for (int a = 1; a < m; a++) { M[a][a] += .0003 * sw; for (int c = 0; c < 2; c++) M[a][BEND+c] += .0003 * sw * cu[c][a]; }
			for (int a = 0; a < m; a++) for (int b = 0; b < m; b++) if (b != a) { const double t = M[b][a] / M[a][a]; for (int c = a; c < BEND+2; c++) M[b][c] -= t * M[a][c]; }
			for (int a = 0; a < m; a++) for (int c = 0; c < 2; c++) nc[c][a] = M[a][BEND+c] / M[a][a];
		}
		if (l == 3) { /* the bend of a camera that has turned so far, until there are tiles enough to measure it */ const double a = nc[0][0], b = nc[1][0], kx = W/FOCAL, ky = H/FOCAL; nc[0][3] = a*kx*kx; nc[0][4] = b*kx*ky; nc[1][4] = a*kx*ky; nc[1][5] = b*ky*ky; }
		if (l) for (int a = 0; a < BEND; a++) for (int c = 0; c < 2; c++) cu[c][a] = nc[c][a] * 2; /* same normalised coordinates, twice the pixels */
		else {
			for (int ty = 0; ty < TY; ty++) for (int tx = 0; tx < TX; tx++) { /* smooth local rest: rolling shutter, parallax */
				static const float kernel[] = {1,.80074f,.41111f,.13534f};
				double su = 0, sv = 0, sw = .6; float X = (tx * s + s * .5f) / GW - .5f, Y = (ty * s + s * .5f) / GH - .5f;
				for (int b = MAX(0, ty - 3); b <= MIN(ny - 1, ty + 3); b++) for (int a = MAX(0, tx - 3); a <= MIN(nx - 1, tx + 3); a++) { double *r = R + 5 * (b * nx + a); double du = r[2] - bend(nc[0], r[0], r[1]), dv = r[3] - bend(nc[1], r[0], r[1]), d2 = du * du + dv * dv; if (r[4] <= 0 || d2 > 4) continue; double w = r[4] * kernel[abs(a-tx)] * kernel[abs(b-ty)]; su += w * du; sv += w * dv; sw += w; }
				j->fu[i][ty][tx] = bend(nc[0], X, Y) + su / sw; j->fv[i][ty][tx] = bend(nc[1], X, Y) + sv / sw;
			}
			float m = 0; for (int q = 0; q < 4; q++) { float X = q & 1 ? .5f : -.5f, Y = q & 2 ? .5f : -.5f; m = MAX(m, hypot(bend(nc[0], X, Y), bend(nc[1], X, Y))); } j->shake[i] = 2 * m;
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

/* The lens darkens the sides up to threefold, so what a hand moves by 170 px changes its brightness by as much as 15 %. How a sample
 * found (u,v) half-size pixels away from block (a,b) compares with one taken in the block itself, for each colour. */
static inline void shade(int a, int b, float u, float v, float *s)
{
	const float gx = 16.f/BX, gy = 16.f/BY, at[2][2] = { { (a+.5f)*gx, (b+.5f)*gy }, { (a+.5f+u*.125f)*gx, (b+.5f+v*.125f)*gy } }; float l[2][3];
	for (int i = 0; i < 2; i++) { const float x = CLAMP(at[i][0],0.f,15.99f), y = CLAMP(at[i][1],0.f,15.99f); const int xi = x, yi = y; const float f = x-xi, g = y-yi; for (int c = 0; c < 3; c++) { const float *q = g_lsc[c]+yi*17+xi; l[i][c] = (1-g)*((1-f)*q[0]+f*q[1])+g*((1-f)*q[17]+f*q[18]); } }
	for (int c = 0; c < 3; c++) s[c] = CLAMP(l[1][c]/l[0][c],.7f,1.4f);
}

/* Equal-brightness objects can move without disturbing the alignment
 * pyramid. Compare all four CFA means as well. Rounding the displacement
 * to a whole cell can move an edge by one pixel, hence the signal margin. */
static inline void cell_mean(const uint8_t *raw, int x, int y, int wide, float *out)
{
	const uint8_t *p = raw + (y*W+x)*(1+wide);
	int pitch = W*(1+wide);
	for (int row = 0; row < 2; row++, p += pitch) {
#if SIMD && defined(__aarch64__)
		uint16x8_t l = vdupq_n_u16(0), r = l;
		for (int i = 0; i < 16; i += 2) {
			const uint8_t *q = p+i*pitch;
			if (wide) {
				uint16x8x2_t v = vld2q_u16((const uint16_t *)q);
				l = vaddq_u16(l,v.val[0]); r = vaddq_u16(r,v.val[1]);
			} else {
				uint8x8x2_t v = vld2_u8(q);
				l = vaddw_u8(l,v.val[0]); r = vaddw_u8(r,v.val[1]);
			}
		}
		unsigned a = vaddlvq_u16(l), b = vaddlvq_u16(r);
#else
		unsigned a = 0, b = 0;
		for (int i = 0; i < 16; i += 2) for (int k = 0; k < 16; k += 2) {
			a += sample(p,i*W+k,wide); b += sample(p,i*W+k+1,wide);
		}
#endif
		out[2*row] = a*(wide ? 1.f/256 : 1.f/64);
		out[2*row+1] = b*(wide ? 1.f/256 : 1.f/64);
	}
}

/* how far each block may be believed, against the noise model */
static void trust(int i, void *p)
{
	Job *j = p; float (*T)[BX] = j->trust[i];
	if (i == j->ref) {
		for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) {
			T[b][a] = 1;
			/* Broaden the spatial kernel only at low signal-to-noise ratios. */
			float mean = MAX(j->pyr[i].l[3][b*BX+a]*.25f-j->black,0.f);
			float var = j->shot*mean+j->read;
			j->width[b][a] = 3.2f-1.55f*var/(var+.24f*mean*mean);
		}
		return;
	}
	const uint16_t *A = j->pyr[j->ref].l[0], *B = j->pyr[i].l[0]; float (*t)[BX] = malloc(sizeof(float) * BX * BY); double sum = 0;
	if (!t) { j->failed = 1; return; }
	for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) {
		float u, v; int x = a * 8, y = b * 8; flow_at(j, i, x + 4, y + 4, &u, &v); int ui = floorf(u), vi = floorf(v); int fx = (u - ui) * 16, fy = (v - vi) * 16; t[b][a] = 0;
		if (x + ui < 0 || y + vi < 0 || x + ui + 9 >= GW || y + vi + 9 >= GH || x + 8 > GW) continue;
		int sad = 0, sd = 0, sa = 0; float s[3]; shade(a,b,u,v,s); const int k = lrintf((s[1]-1)*4096), dark = lrintf(j->black*32);
		for (int yy = 0; yy < 8; yy++) { const uint16_t *q = A + (size_t) (y + yy) * GW + x, *r = B + (size_t) (y + yy + vi) * GW + x + ui;
			for (int xx = 0; xx < 8; xx++) { int c = ((16 - fy) * ((16 - fx) * r[xx] + fx * r[xx + 1]) + fy * ((16 - fx) * r[xx + GW] + fx * r[xx + GW + 1]) + 16) >> 5, e = q[xx] * 8, d = c + ((c - dark) * k >> 12) - e; sad += abs(d); sd += d; sa += e; } }
		float mean = sa / 2048.f, sig = sqrtf((j->shot*MAX(mean-j->black,0.f)+j->read) * (.25f * .141f + .25f * .11f)); /* after averaging the CFA cell and the binomial */
		float m1 = sad / 2048.f / (0.960f * sig + .012f * mean + .25f), m2 = fabsf(sd / 2048.f) / (0.425f * sig + .012f * mean + .25f);
		float color[4], diff = 0;
		int sx = (x+lrintf(u))*2, sy = (y+lrintf(v))*2;
		if (j->wide) cell_mean(j->raw[i],sx,sy,1,color);
		else cell_mean(j->raw[i],sx,sy,0,color);
		for (int k = 0; k < 4; k++) diff = MAX(diff,fabsf((color[k]-j->black)*s[(k+1)/2]+j->black-j->means[b][a][k]));
		float m3 = diff/(0.80f*sig+.035f*mean+.7f);
		t[b][a] = CLAMP(2.6f - MAX(m3,MAX(m1,m2*.75f)),0.f,1.f);
	}
	for (int b = 0; b < BY; b++) for (int a = 0; a < BX; a++) { float m = 1; for (int d = -1; d <= 1; d++) for (int c = -1; c <= 1; c++) if (b + d >= 0 && b + d < BY && a + c >= 0 && a + c < BX) m = MIN(m, .25f * (abs(c) + abs(d)) + t[b + d][a + c]); T[b][a] = m; sum += m; }
	j->drop[i] = sum / (BX * BY); free(t);
}

#ifdef PPP_FRONT
/* Pixels that are too bright or too dark in the whole burst, in the dark. The pattern of the sensor takes off what they do every time, but
 * some change from minute to minute, and what is left of them was as strong as the light: grains of coloured sand. No single frame tells
 * them from noise, all together do. A small light in the scene reaches the neighbours of other colours as well, a bad pixel does not. */
static void specks(int t, void *p)
{
	Job *j = p; enum { R = 32 }; const int y0 = MAX(t * R, 4), y1 = MIN(t * R + R, H - 4), n = j->n; uint8_t *mark = j->mark;
	static __thread int32_t sum[R + 8][W]; for (int y = y0 - 4; y < y1 + 4; y++) { int32_t *o = sum[y - y0 + 4]; memset(o, 0, sizeof *sum); for (int i = 0; i < n; i++) { const uint16_t *q = (const uint16_t *) j->raw[i] + (size_t) y * W; for (int x = 0; x < W; x++) o[x] += q[x]; } }
	const float var = 16 * n;       /* 8-bit units to a sum of 10-bit ones */
	for (int y = y0; y < y1; y++) { const int32_t *q = sum[y - y0 + 4]; for (int x = 4; x < W - 4; x++) {
#define FROM(r, x) ({ const int32_t *r_ = (r) + (x); int a = r_[-2], b = r_[2], c = r_[-2 * W], d = r_[2 * W]; (a + b + c + d - MIN(MIN(a, b), MIN(c, d)) - MAX(MAX(a, b), MAX(c, d))) / 2; })
		const int m = FROM(q, x), d = q[x] - m; if (abs(d) < n * 3) continue; const float s = MAX(m * .25f / n - j->black, 0.f), sd = sqrtf(var * 1.3f * (j->shot * s + j->read)); if (abs(d) < 5 * sd + .1f * 4 * n * s) continue;
		int e = 0; static const int near[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } }; for (int k = 0; k < 4; k++) { const int32_t *r = q + near[k][1] * W; e += r[x + near[k][0]] - FROM(r, x + near[k][0]); }
		if (d > 0 ? e > d : e < d) continue; /* the four together: a quarter of it each */
		mark[(size_t) y * W + x] = 1;
	} }
}
static void specks_off(int i, void *p) { Job *j = p; for (size_t k = 0; k < (size_t) W * H; k++) if (j->mark[k]) { repair(j->raw[i], k, 1, 2, 2 * W); if (!i) atomic_fetch_add(&j->nspecks, 1); } }
#endif

/* ---- merge ---- */
#define RX0 ((W / 4 + 8) / 16 * 16)
#define RY0 ((H / 4 + 8) / 16 * 16)
static void rows_init(Rows *t, const float wb[3], int fine)
{
	for (int r = 0; r < 3; r++) for (int x = 0; x < W; x++) {
		float gx = (fine ? RX0+.5f*x-.25f : x) * 16.f / (W - 1); int xi = MIN((int) gx, 15); gx -= xi;
		for (int y = 0; y < 17; y++) { const float *q = g_lsc[r] + y * 17 + xi; t->lens[r][y][x] = (q[0] * (1 - gx) + q[1] * gx) * wb[r]; }
	}
}
/* Each 16x16 block has one subpixel displacement. Regress the three
 * colours directly from the measured sites. All pixels of the same CFA
 * phase share the denominators, even after motion rejection. */
#if SIMD
/* Three consecutive rows of four deinterleaved columns, reusing the
 * overlap between output pairs. 32 frames * 9 taps * 8192 * 1023
 * fits in uint32_t. The low two sensor bits enter every multiply. */
typedef struct { uint16x8_t p[4]; } Sites;
static inline Sites sites(const uint8_t *p, int wide)
{
	if (wide) {
		const uint16_t *q = (const uint16_t *)p;
		uint16x8x2_t a = vld2q_u16(q), b = vld2q_u16(q+2);
		return (Sites){{a.val[0],a.val[1],b.val[0],b.val[1]}};
	}
	uint8x8x2_t a = vld2_u8(p), b = vld2_u8(p+2);
	return (Sites){{vmovl_u8(a.val[0]),vmovl_u8(a.val[1]),vmovl_u8(b.val[0]),vmovl_u8(b.val[1])}};
}
static inline void add_tap(uint32_t *p, uint16x8_t v, uint16_t k)
{
	vst1q_u32(p, vmlal_n_u16(vld1q_u32(p),vget_low_u16(v),k));
	vst1q_u32(p+4, vmlal_n_u16(vld1q_u32(p+4),vget_high_u16(v),k));
}
#endif
typedef struct { uint32_t sum[2][2][3][8][8], weight[2][2][3]; float dark[2][2][3]; } Accum;

static inline void gather(Accum *restrict acc, const uint8_t *restrict raw, int wide,
                          int sx, int sy, float dx, float dy, float confidence, float width, const float *shade)
{
	uint16_t k[9], lit[3][9];      /* the samples' weights, and with the lens made up for */
	for (int i = 0; i < 9; i++) {
		float x = i%3-1-dx, y = i/3-1-dy;
		k[i] = 8192.f*confidence*fexp2(-width*(x*x+y*y)) + .5f;
		for (int c = 0; c < 3; c++) lit[c][i] = k[i]*shade[c] + .5f;
	}
	for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) {
		int row = (sy+y)&1, col = (sx+x)&1;
		int c = 2*row, d = 2-c, even = row == col;
		int center = even ? c : 1, horiz = even ? 1 : c;
		int vert = even ? 1 : d, diag = even ? d : 1;
		uint32_t *den = acc->weight[y][x];
		uint32_t add[3] = {0}; add[center] += k[4]; add[horiz] += k[3]+k[5]; add[vert] += k[1]+k[7]; add[diag] += k[0]+k[2]+k[6]+k[8];
		for (int i = 0; i < 3; i++) { den[i] += add[i]; acc->dark[y][x][i] += add[i]*(1-shade[i]); }
#if !SIMD
		for (int i = 0; i < 8; i++) {
			const uint8_t *r = raw + ((sy+y+2*i)*W+sx+x-1-W)*(wide+1);
			uint32_t *restrict a = acc->sum[y][x][c][i], *restrict b = acc->sum[y][x][d][i], *restrict g = acc->sum[y][x][1][i];
			for (int j = 0; j < 8; j++) {
#define PIX(t) ((uint32_t)sample(r,2*j+(t),wide))
				const uint16_t *K = lit[center], *L = lit[horiz], *M = lit[vert], *N = lit[diag];
				uint32_t p = PIX(W+1)*K[4], h = PIX(W)*L[3] + PIX(W+2)*L[5];
				uint32_t v = PIX(1)*M[1] + PIX(2*W+1)*M[7];
				uint32_t q = PIX(0)*N[0] + PIX(2)*N[2] + PIX(2*W)*N[6] + PIX(2*W+2)*N[8];
#undef PIX
				a[j] += even ? p : h; b[j] += even ? q : v; g[j] += even ? h+v : p+q;
			}
		}
#endif
	}
#if SIMD
	int pitch = W*(1+wide);
	const uint8_t *p = raw + (sy*W+sx-1)*(1+wide);
	Sites prev = sites(p-pitch,wide), cur = sites(p,wide);
	for (int i = 0; i < BLK; i++, p += pitch) {
		Sites next = sites(p+pitch,wide);
		for (int x = 0; x < 2; x++) {
			int row = (sy+i)&1, even = ((sx+x)&1) == row, c = 2*row;
			uint32_t (*s)[8][8] = acc->sum[i&1][x];
			const int ca = even ? c : 1, cb = even ? 1 : c, cd = even ? 2-c : 1, ce = even ? 1 : 2-c;
			uint32_t *a = s[ca][i/2], *b = s[cb][i/2], *d = s[cd][i/2], *e = s[ce][i/2];
			add_tap(a,cur.p[x+1],lit[ca][4]);
			add_tap(b,cur.p[x],lit[cb][3]); add_tap(b,cur.p[x+2],lit[cb][5]);
			add_tap(d,prev.p[x],lit[cd][0]); add_tap(d,prev.p[x+2],lit[cd][2]);
			add_tap(d,next.p[x],lit[cd][6]); add_tap(d,next.p[x+2],lit[cd][8]);
			add_tap(e,prev.p[x+1],lit[ce][1]); add_tap(e,next.p[x+1],lit[ce][7]);
		}
		prev = cur; cur = next;
	}
#endif
}

/* The kernel blurs. How narrow may it be? In a hand the frames fall between each other's pixels, and with many of them every colour
 * has samples close to every place: then a narrow kernel shows detail that the wide one loses. On a stand they all fall on the same
 * spots and a narrow kernel leaves holes. So: the narrowest kernel with which the least served colour of the least served pixel
 * still gets as much as KEEN full samples. */
/* A narrow kernel adds noise only among the finest detail: the reconstruction must know, the cleaning of the coarser grain must not. */
#ifndef SHARE
#define SHARE .5f
#endif
#ifndef CRISP
#define CRISP 1.f
#endif
#ifndef KEEN
#define KEEN .8f
#endif
typedef struct { float k, dx, dy; int sx, sy; float shade[3]; } Hit;
static void served(const Hit *h, int n, float width, float *least, float *noise)
{
	float w[4][3] = {{0}}, w2[4][3] = {{0}};
	for (int i = 0; i < n; i++) {
		float ex[3], ey[3]; for (int t = 0; t < 3; t++) { float x = t-1-h[i].dx, y = t-1-h[i].dy; ex[t] = fexp2(-width*x*x); ey[t] = h[i].k*fexp2(-width*y*y); }
		const float side = ex[0]+ex[2], flat = ey[0]+ey[2], side2 = ex[0]*ex[0]+ex[2]*ex[2], flat2 = ey[0]*ey[0]+ey[2]*ey[2], mid = ex[1]*ey[1], a = side*ey[1], b = ex[1]*flat, c = side*flat;
		const float mid2 = mid*mid, a2 = side2*ey[1]*ey[1], b2 = ex[1]*ex[1]*flat2, c2 = side2*flat2;
		for (int q = 0; q < 4; q++) {
			const int row = (h[i].sy+(q>>1))&1, col = (h[i].sx+(q&1))&1, own = 2*row, other = 2-own;
			if (row == col) { w[q][own] += mid; w[q][1] += a+b; w[q][other] += c; w2[q][own] += mid2; w2[q][1] += a2+b2; w2[q][other] += c2; }
			else { w[q][1] += mid+c; w[q][own] += a; w[q][other] += b; w2[q][1] += mid2+c2; w2[q][own] += a2; w2[q][other] += b2; }
		}
	}
	*least = 1e9f; *noise = 0; for (int q = 0; q < 4; q++) for (int c = 0; c < 3; c++) { *least = MIN(*least,w[q][c]); *noise += w2[q][c]/(w[q][c]*w[q][c]+1e-12f); }
}
static float keen(const Hit *h, int n, float width, float *more)
{
	*more = 1; if (n < 4) return width; float least, base, noise; served(h,n,width,&least,&base); if (least < KEEN) return width;
	float lo = 1, hi = 3; for (int i = 0; i < 4; i++) { float m = .5f*(lo+hi); served(h,n,width*m,&least,&noise); if (least >= KEEN) lo = m; else hi = m; }
	served(h,n,width*lo,&least,&noise); *more = noise/base; return width*lo;
}
/* At 2x, each output phase is a sensor grid offset by a quarter
 * pixel. Use a narrower kernel to resolve the extra samples. */
static void merge_tile(int task, void *p)
{
	Job *j = p;
	int fine = j->fine, step = 1+fine, phase = fine ? task%4 : 0;
	int row = fine ? task/4 : task, by = row+(fine ? RY0/BLK : 0);
	for (int col = 0; col*step < BX; col++) {
		int bx = col+(fine ? RX0/BLK : 0);
		if (j->need && !j->need[row*step][col*step]) continue;
		Accum acc = {0}; float sw = 0, sw2 = 0;
		int x0 = bx*BLK, y0 = by*BLK;
		float width = 4.5f, more = 1; Hit hit[MAXN]; int id[MAXN], hits = 0;
		for (int i = 0; i < j->n; i++) {
			float confidence = j->trust[i][by][bx] * j->sharp[i];
			if (i != j->ref && (j->drop[i] < .15f || confidence <= 0)) continue;
			float u, v; flow_at(j,i,bx*8+4,by*8+4,&u,&v); Hit *h = hit+hits; shade(bx,by,u,v,h->shade); u *= 2; v *= 2;
			if (fine) { u += (phase&1) ? .25f : -.25f; v += (phase&2) ? .25f : -.25f; }
			int iu = lrintf(u), iv = lrintf(v), sx = x0+iu, sy = y0+iv;
			/* The outside rows are only used for tone statistics. */
			if (sx < 1 || sy < 1 || sx+BLK >= W || sy+BLK >= H) {
				if (i != j->ref) continue;
				sx = CLAMP(sx,2,W-BLK-2); sy = CLAMP(sy,2,H-BLK-2);
			}
			sw += confidence; sw2 += confidence*confidence;
			h->k = confidence; h->dx = u-iu; h->dy = v-iv; h->sx = sx; h->sy = sy; id[hits++] = i;
		}
		if (!fine) width = keen(hit,hits,j->width[by][bx],&more);
		for (int i = 0; i < hits; i++) {
			const Hit *h = hit+i;
			if (j->wide) gather(&acc,j->raw[id[i]],1,h->sx,h->sy,h->dx,h->dy,h->k,width,h->shade);
			else gather(&acc,j->raw[id[i]],0,h->sx,h->sy,h->dx,h->dy,h->k,width,h->shade);
		}
		/* The squared normalised weights estimate inverse effective frame count. */
		int ox = col*step*BLK+(phase&1), oy = row*step*BLK+(phase>>1);
		if (!phase) for (int v = 0; v < step && row*step+v < BY; v++)
			for (int u = 0; u < step && col*step+u < BX; u++)
				j->power[row*step+v][col*step+u] = sw2/(sw*sw)*powf(more,SHARE), j->crisp[row*step+v][col*step+u] = powf(more,1-SHARE);
		for (int c = 0; c < 3; c++) {
			/* Store unbalanced sensor values, six fractional bits. Apply
			 * shading per pixel in the reconstruction pass. */
			for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) {
				float mul = SCALE*(j->wide ? .25f : 1.f)/acc.weight[y][x][c], dark = acc.dark[y][x][c]*j->black*(j->wide ? 4 : 1);
				for (int i = 0; i < 8; i++) {
					int sy = oy+(y+2*i)*step;
					if (sy >= H) break;
					uint16_t *o = j->mrg[c]+sy*W+ox+x*step;
					for (int k = 0; k < 8 && ox+(x+2*k)*step < W; k++)
						o[2*k*step] = MAX(mul*(acc.sum[y][x][c][i][k]+dark)+.5f,0.f);
				}
			}
		}
	}
}

/* The different CFA lattices leave correlated errors in colour differences.
 * Share high frequencies across channels only where the local chroma
 * variance is consistent with noise.
 *
 * In a nearly static burst every second site of a colour is measured and
 * the others are interpolated, so the merged planes carry a pattern at the
 * mosaic frequencies (half a cycle per pixel along either axis or both).
 * Detail is therefore taken from a (-1 4 10 4 -1)/16 filter, which is zero
 * exactly there and flat below, never from the merged sample itself: twice
 * its difference from the 3x3 mean restores the response up to a quarter
 * cycle without bringing the pattern back. */
static void reconstruct(int t, void *p)
{
	Job *j = p;
	enum { P = 256, G = 2, M = P+2*G };
	int y0 = t*32, y1 = MIN(y0+32,H);
	for (int x0 = 0; x0 < W; x0 += P) {
		int w = MIN(P,W-x0);
		if (j->need) { int any = 0; for (int b = y0/BLK; b < MIN(y0/BLK+2,BY); b++) for (int a = x0/BLK; a < MIN((x0+P)/BLK,BX); a++) any |= j->need[b][a]; if (!any) continue; }
		float row[5][10][M];
		for (int y = y0-2; y <= y1+1; y++) {
			int sy = CLAMP(y,0,H-1);
			float (*a)[M] = row[(y+5)%5];
			float gy = (j->fine ? RY0+.5f*sy-.25f : sy)*16.f/(H-1);
			int yi = MIN((int)gy,15); gy -= yi;
			for (int x = -G; x < w+G; x++) {
				int sx = CLAMP(x+x0,0,W-1), i = sy*W+sx;
				float rgb[3];
				for (int k = 0; k < 3; k++) {
					float raw = j->mrg[k][i]/SCALE-j->black;
					const float (*lens)[W] = j->rows->lens[k];
					rgb[k] = raw*(lens[yi][sx]*(1-gy)+lens[yi+1][sx]*gy);
					if (k == 1) a[5][x+G] = raw;
					if (k == 0) a[6][x+G] = raw;
					if (k == 2) a[6][x+G] = MAX(a[6][x+G],raw);
				}
				float r = rgb[0], g = rgb[1], b = rgb[2];
				float l = .25f*(r+2*g+b), u = r-g, v = b-g;
				a[0][x+G] = l; a[1][x+G] = u; a[2][x+G] = v;
				a[3][x+G] = l*l; a[4][x+G] = u*u+v*v;
			}
			for (int k = 0; k < 3; k++) for (int x = G; x < w+G; x++)
				a[7+k][x] = (10*a[k][x]+4*(a[k][x-1]+a[k][x+1])-a[k][x-2]-a[k][x+2])*(1.f/16);
			if (y < y0+2) continue;
			float (*b)[M] = row[(y+3)%5], (*c)[M] = row[(y+2)%5], (*d)[M] = row[(y+4)%5];
			float (*e)[M] = row[(y+1)%5];
			float avg[5][P];
			for (int k = 0; k < 5; k++) for (int x = G; x < w+G; x++) {
#define COL(i) (c[k][i]+2*b[k][i]+d[k][i])
				avg[k][x-G] = (COL(x-1)+2*COL(x)+COL(x+1))*(1.f/16);
#undef COL
			}
			for (int x = 0; x < w; x++) {
				int q = x+G;
				float l = avg[0][x], u = avg[1][x], v = avg[2][x];
				float noise = (j->shot*MAX(l,0.f)+j->read) * j->power[(y-2)/BLK][(x0+x)/BLK] * fmaxf(1, CRISP*j->crisp[(y-2)/BLK][(x0+x)/BLK]);
				/* at high gain the estimate itself is noisy: ask for more evidence */
				noise *= 1.f+.45f*j->shot;
				float vl = MAX(avg[3][x]-l*l-.112f*noise,0.f), vc = MAX(avg[4][x]-u*u-v*v-4.24f*noise,0.f);
				float kl = vl/(vl+.16f*noise), kc = vc/(vc+4.24f*noise);
				#define BAND(k) ((10*b[k][q]+4*(c[k][q]+d[k][q])-e[k][q]-a[k][q])*(1.f/16))
				float m = BAND(7);
				l += 2*kl*(m-l); u += kc*(BAND(8)-u); v += kc*(BAND(9)-v);
				/* Restrict deblurring to the local range, including the
				 * input itself so a thin highlight can survive. */
				float lo = MIN(MIN(b[0][q-1],b[0][q+1]),MIN(c[0][q],d[0][q]));
				float hi = MAX(MAX(b[0][q-1],b[0][q+1]),MAX(c[0][q],d[0][q]));
				l = CLAMP(l,MIN(lo,b[0][q]),MAX(hi,b[0][q]));
				float g = l-.25f*(u+v), r = g+u, blue = g+v;
				/* Both unsaturated colours must support lifting a clipped green. */
				g += CLAMP((b[5][q]-222.f)/16.f,0.f,1.f)*MAX(MIN(r,blue)-g,0.f);
				/* Ratios are unreliable once two channels hit the sensor ceiling.
				 * Taper their differences instead of producing a coloured rim. */
				float clip = CLAMP((MIN(b[5][q],b[6][q])-205.f)/30.f,0.f,1.f);
				r += clip*(g-r); blue += clip*(g-blue);
				int i = (y-2)*W+x0+x;
				j->clean[0][i] = CLAMP(r*SCALE+512.5f,0.f,65535.f);
				j->clean[1][i] = CLAMP(g*SCALE+512.5f,0.f,65535.f);
				j->clean[2][i] = CLAMP(blue*SCALE+512.5f,0.f,65535.f);
			}
		}
	}
}

/* ---- finish ---- */
static float g_lift[256];       /* 2^(i/32) */
static inline void colour(const Job *j, size_t i, float *o)
{
	float r = j->mrg[0][i] - 512.f, g = j->mrg[1][i] - 512.f, b = j->mrg[2][i] - 512.f; const float *m = j->m;
	o[0] = (m[0] * r + m[1] * g + m[2] * b) * j->norm; o[1] = (m[3] * r + m[4] * g + m[5] * b) * j->norm; o[2] = (m[6] * r + m[7] * g + m[8] * b) * j->norm;
	if (j->lift && j->lift[i]) { const float k = g_lift[j->lift[i]]; o[0] *= k; o[1] *= k; o[2] *= k; }
}
#define LUMA(o) (.2126f * (o)[0] + .7152f * (o)[1] + .0722f * (o)[2])
static int cmpf(const void *a, const void *b) { float x = *(const float *) a, y = *(const float *) b; return (x > y) - (x < y); }

#define DS 8
/* log2 of the light that shows as L* */
static float light_of(float L) { return flog2(powf((L + 16) / 116, 3)); }
/* Two curves, light (stops from the 97th percentile) to L*. Where windows or street lamps reach stops over the rest: read off a Pixel's
 * photo of the same yard at night, the middle dark, the top third of the scale kept for the lights, as many stops as they need. In plain
 * rooms nothing needs that reserve: whites are white there, and the last two stops, where most of a room lies, are not squeezed together.
 * dark: where the darkest half percent of the picture lies. Stray light and lifted noise left it grey; half of it is taken off as light,
 * and no more than a little: a scene may have nothing black in it, or a whole room in the shade before a bright window. */
static void tone_for(Job *j, float dark)
{
	static const float at[][3] = { { -5.1f, 5, 4.5f }, { -4.4f, 11, 10 }, { -3.6f, 20, 19 }, { -2.9f, 28, 30 }, { -2.1f, 38, 46 }, { -1.4f, 50, 60.5f }, { -.6f, 61, 75.5f }, { .1f, 69, 85 } }; enum { K = sizeof at / sizeof *at };
	const float w = CLAMP((j->head - .9f) / 1.6f, 0.f, 1.f), top = MAX(j->head, 1.f); float y[161], l[K];
	for (int k = 0; k < K; k++) l[k] = at[k][2] + w * (at[k][1] - at[k][2]);
	for (int i = 0, k = 0; i <= 160; i++) {
		const float x = i * .1f - 12;
		if (x <= at[0][0]) y[i] = light_of(l[0]) + (x - at[0][0]);
		else if (x >= at[K-1][0]) y[i] = light_of(l[K-1] + (97 - l[K-1]) * (1 - powf(1 - MIN((x - at[K-1][0]) / (top - at[K-1][0]), 1.f), 1.3f)));
		else { while (x > at[k+1][0]) k++; y[i] = light_of(l[k] + (l[k+1] - l[k]) * (x - at[k][0]) / (at[k+1][0] - at[k][0])); }
		y[i] = fexp2(y[i]);
	}
	const float veil = MIN(.5f * y[(int) CLAMP((dark + 12) * 10, 0.f, 160.f)], .004f);
	for (int i = 0; i <= 160; i++) j->tone[i] = flog2(MAX(y[i] - veil * (1 - y[i]), y[i] * .1f));
}
#ifndef GRAIN_K
#define GRAIN_K 7.f
#endif
#ifndef DOUBT
#define DOUBT .35f              /* 8-bit steps of luma, after white balance and matrix */
#endif
static int analyse(Job *j)
{
	j->norm = 1 / WHITE; int w = j->lw = W / DS, h = j->lh = H / DS; size_t n = (size_t) w * h; float *Y = malloc(n * 5 * sizeof *Y);
	if (!Y) return -1;
	float *s = Y+n, *L = Y+4*n;
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float a = 0; for (int k = 0; k < 4; k++) { float o[3]; colour(j, (size_t) (y * DS + 1 + (k >> 1) * 4) * W + x * DS + 1 + (k & 1) * 4, o); a += LUMA(o); } Y[y * w + x] = MAX(a / 4, 1e-5f); }
	/* Two passes select the same percentile as sorting the entire plane.
	 * Y is positive, so the high bits of its float encoding are ordered. */
	unsigned hist[4096] = {0};
	for (size_t i = 0; i < n; i++) { union { float f; uint32_t u; } v = {Y[i]}; hist[v.u >> 20]++; }
	unsigned bin = 0, rank = (unsigned)(n*.97), count = 0;
	while (rank >= hist[bin]) rank -= hist[bin++];
	for (size_t i = 0; i < n; i++) { union { float f; uint32_t u; } v = {Y[i]}; if ((v.u >> 20) == bin) s[count++] = Y[i]; }
	qsort(s, count, 4, cmpf); float p97 = MAX(s[rank], .02f);
	/* Where there is next to no light, what would be brightened is noise: the grain left after merging may reach a seventh of white, no more. */
	{ float grain = GRAIN_K * sqrtf(j->read * j->spread) / (WHITE / SCALE); p97 = sqrtf(p97 * p97 + grain * grain); }
	j->norm *= j->ev / p97;
	for (size_t i = 0; i < n; i++) L[i] = flog2(MAX(Y[i] * j->ev / p97, 1e-4f));
	for (int k = 0; k < 4; k++) {
		j->ab[k] = malloc(n * sizeof(float));
		if (!j->ab[k]) { free(Y); return -1; }
	}
	/* how far the lights go: the 99.9th percentile, in stops over white */
	{ unsigned over[60] = { 0 }, c = 0; for (size_t i = 0; i < n; i++) if (L[i] > 0) over[MIN((int) (L[i] * 10), 59)]++; int k = 59; while (k > 0 && (c += over[k]) < n / 1000) k--; j->head = k * .1f; }
	/* Gain map of the HDR rendition: lights may shine up to 2.6 stops brighter than the photo shows them, white paper stays. */
	j->gain_max = CLAMP(j->head, 0.f, 2.6f); if (j->gain_max > .4f && !j->fine && (j->gain = malloc(n)))
		for (size_t i = 0; i < n; i++) { float x = CLAMP((L[i] + .4f) / (j->head + .4f), 0.f, 1.f); j->gain[i] = 255 * x * x * (3 - 2 * x) + .5f; }
	tone_guide(L, w, h, 90 / DS, .35f, j->ab[0], j->ab[1], Y);
	tone_guide(L, w, h, 24 / DS, .08f, j->ab[2], j->ab[3], Y);
	{ unsigned in[160] = { 0 }, c = 0; for (size_t i = 0; i < n; i++) in[(int) CLAMP((j->ab[0][i] * L[i] + j->ab[1][i] + 12) * 10, 0.f, 159.f)]++; int k = 0; while (k < 159 && (c += in[k]) < n / 200) k++; tone_for(j, k * .1f - 12); }
	free(Y); return 0;
}
/* The colour of the surroundings, some 50 pixels wide: red and blue over the light, as a share of it. Where few frames took part the noise is
 * coarse enough to pass the local fits as yellow and violet blotches; chroma() has it to compare them with. */
static void colour_cells(int y, void *p)
{
	Job *j = p; float *o = j->hue + y * j->lw; const size_t n = (size_t) j->lw * j->lh; const float *m = j->m;
	for (int x = 0; x < j->lw; x++) {
		float s[3], rgb[3];
		for (int c = 0; c < 3; c++) {
			unsigned a = 0; const uint16_t *q = j->mrg[c] + (size_t) y * DS * W + x * DS;
			for (int v = 0; v < DS; v++, q += W) for (int u = 0; u < DS; u++) a += q[u];
			s[c] = (a * (1.f / (DS * DS)) - 512.f) * j->norm;
		}
		for (int c = 0; c < 3; c++) rgb[c] = m[3*c] * s[0] + m[3*c+1] * s[1] + m[3*c+2] * s[2];
		o[x] = LUMA(rgb); o[n + x] = rgb[0] - o[x]; o[2 * n + x] = rgb[2] - o[x];
	}
}
static int surroundings(Job *j)
{
	const size_t n = (size_t) j->lw * j->lh; float *t; if (!(j->hue = malloc(n * 5 * sizeof *t))) return -1;
	par(j->lh, colour_cells, j); t = j->hue + 3 * n;
	for (int c = 0; c < 3; c++) { float *o = j->hue + c * n; box_small(o, t, j->lw, j->lh, 3, t + n); box_small(t, o, j->lw, j->lh, 2, t + n); }
	for (size_t i = 0; i < n; i++) { const float k = 1 / MAX(j->hue[i], 1e-4f); j->hue[n + i] *= k; j->hue[2 * n + i] *= k; }
	return 0;
}
static uint8_t g_srgb[4097];
/* The luma fit needs six pixels. Chroma then needs eight half-size
 * neighbours per side plus bilinear interpolation. Use even origins. */
#define FM 26
#define FS 96                    /* output tile height, width */
#define FW 256
#define FNX ((PPP_OUT_W + FW - 1) / FW)
#ifdef PROF
static _Atomic long prof[8];
#define MARK(k) do { double t_ = now_ms(); prof[k] += (long) ((t_ - tp) * 1000); tp = t_; } while (0)
#else
#define MARK(k)
#endif
/* Y, B, E and T are recycled full-tile scratch planes. E aliases C[1]. */
/* How much noisier a place is than the photo on average. Where something moved only one or two frames took part: a passer-by at
 * night came out as coloured grain while everything around was clean. */
static __thread int t_uneven;   /* this strip has such places at all */
static void local_noise(const Job *j, int y, int x0, int step, int n, float *restrict o)
{
	if (!t_uneven) { for (int i = 0; i < n; i++) o[i] = 1; return; }
	float fy = CLAMP((y + .5f) / BLK - .5f, 0.f, BY - 1.001f); int iy = fy; fy -= iy;
	const float *a = j->power[iy], *b = j->power[iy+1], k = 1 / MAX(j->spread, 1e-6f); float r[BX];
	for (int x = 0; x < BX; x++) r[x] = (a[x] + (b[x] - a[x]) * fy) * k;   /* the rows first: a pixel then takes two values, not four */
	for (int i = 0; i < n; i++) {
		float fx = CLAMP((x0 + i * step + .5f) / BLK - .5f, 0.f, BX - 1.001f); int ix = fx;
		o[i] = CLAMP(r[ix] + (r[ix+1] - r[ix]) * (fx - ix), 1.f, 30.f);
	}
}
static void chroma(const Job *j, int a0, int b0, float *C[3], const float *X, int w, int h,
                   float n2, float model, float *Y, float *B, float *E, float *T)
{
	/* Both chroma axes use the same luma guide. Regress on half-size
	 * samples so isolated CFA errors have little leverage on the fit. */
	int hw = w/2, hh = h/2, hn = hw*hh;
	float *strength = E, *guard = E+hn, *detail = E+2*hn, *energy = E+3*hn;
	float *g = Y, *mg = g+hn, *ig = mg+hn, *cc = ig+hn;
	float *mc = B, *cov = mc+hn, *a = cov+hn, *b = a+hn;
	float unit = j->norm*SCALE, read = j->read*unit*unit;
	/* The black level is known to about a third of a 10-bit step per colour. Light no stronger than that has no colour to speak of:
	 * it came out green. Eyes see no colour there either. */
	const float doubt = DOUBT*unit;
	const float rest = j->fine ? 1/17.f : 1/70.f;   /* the share of a pixel's noise that the fit leaves; at 2x a grain covers four pixels */
	for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
		const float *q = X + 2*y*w + 2*x;
		g[y*hw+x] = .25f*(q[0]+q[1]+q[w]+q[w+1]);
	}
	box_small(g,mg,hw,hh,3,T);
	for (int i = 0; i < hn; i++) cc[i] = g[i]*g[i];
	box_small(cc,ig,hw,hh,3,T);
	/* Chroma energy measured after binning excludes the CFA carrier. */
	for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
		int i = y*hw+x, idx = 2*y*w+2*x;
		const float *r = C[0]+idx, *blue = C[2]+idx;
		float u = .25f*(r[0]+r[1]+r[w]+r[w+1]), v = .25f*(blue[0]+blue[1]+blue[w]+blue[w+1]);
		strength[i] = u; guard[i] = v; detail[i] = u*u+v*v;
	}
	box_small(detail,energy,hw,hh,2,T);
	box_small(strength,mc,hw,hh,2,T); box_small(guard,cov,hw,hh,2,T);
	for (int y = 0; y < hh; y++) local_noise(j,a0+2*y,b0,2,hw,strength+y*hw);
	for (int i = 0; i < hn; i++) {
		const float grain = strength[i];
		float v = MAX(energy[i]-mc[i]*mc[i]-cov[i]*cov[i],0.f);
		float noise = (model*mg[i]+read)*j->spread*grain;     /* by the frames that really took part, not by those taken */
		float lum = MAX(ig[i]-mg[i]*mg[i],0.f);
		ig[i] = 1.f/(lum + 25*n2*grain*(mg[i]+.02f));
		/* CFA offsets can create chroma at a pure luminance edge.
		 * The blue gain also amplifies sensor noise under warm light. */
		v -= .08f*lum;
		/* Near bright edges, keep the wide fit unless there is
		 * strong colour over a larger area than the fringe itself. */
		float clip = CLAMP((mg[i]+2.5f*sqrtf(lum))/(j->norm*WHITE)*5.f-3.25f,0.f,1.f);
		float threshold = (noise+5.f*read*j->spread*grain)*(1.6f+2.24f*j->wb[2]*j->wb[2]);
		guard[i] = 1.f-clip*CLAMP(1.5f - 3.f*energy[i]/(lum+mg[i]*mg[i]+1e-6f),0.f,1.f);
		detail[i] = CLAMP((v-threshold)/(threshold+1e-9f),0.f,1.f);
		energy[i] = noise*rest;
	}
	box_small(detail,strength,hw,hh,2,T);
	for (int i = 0; i < hn; i++) strength[i] *= guard[i]*guard[i];
	/* Smooth slope and intercept, then evaluate at full resolution.
	 * Interpolate their rows separately to keep the inner loop contiguous. */
	for (int c = 0; c < 3; c += 2) {
		for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
			const float *q = C[c] + 2*y*w + 2*x;
			cc[y*hw+x] = .25f*(q[0]+q[1]+q[w]+q[w+1]);
		}
		box_small(cc,mc,hw,hh,3,T);
		for (int i = 0; i < hn; i++) cc[i] *= g[i];
		box_small(cc,cov,hw,hh,3,T);
		for (int i = 0; i < hn; i++) {
			cov[i] = (cov[i]-mg[i]*mc[i])*ig[i];
			mc[i] -= cov[i]*mg[i];
		}
		box_small(cov,a,hw,hh,3,T);
		box_small(mc,b,hw,hh,3,T);
		box_small(a,cov,hw,hh,2,T); box_small(b,mc,hw,hh,2,T);
		/* What differs from the colour of the surroundings by no more than the noise does, is noise. */
		const float *hue = j->hue+(size_t)(c ? 2 : 1)*j->lw*j->lh, gain = 1+j->wb[c]*j->wb[c];
		for (int y = 0; y < hh; y++) {
			float fy = CLAMP((a0+2*y+1.f)/DS-.5f,0.f,j->lh-1.001f); int iy = fy; fy -= iy;
			const float *up = hue+(size_t)iy*j->lw, *dn = up+j->lw;
			for (int x = 0; x < hw; x++) {
				float fx = CLAMP((b0+2*x+1.f)/DS-.5f,0.f,j->lw-1.001f); int ix = fx, i = y*hw+x; fx -= ix;
				float u = up[ix]+fx*(up[ix+1]-up[ix]), v = dn[ix]+fx*(dn[ix+1]-dn[ix]), d;
				a[i] = u+fy*(v-u); d = (cov[i]-a[i])*mg[i]+mc[i]; b[i] = d*d;
			}
		}
		box_small(b,detail,hw,hh,2,T);
		for (int i = 0; i < hn; i++) {
			float k = MAX(1-gain*energy[i]/(detail[i]+1e-12f),0.f);
			cov[i] = a[i]+k*(cov[i]-a[i]); mc[i] *= k;
		}
		for (int y = FM; y < h-FM; y++) {
			int y1 = y/2*hw, y2 = y1 + ((y&1) ? hw : -hw);
			float *ar = T, *br = T+hw, *sr = T+2*hw;
			for (int x = 0; x < hw; x++) {
				sr[x] = .75f*strength[y1+x]+.25f*strength[y2+x];
				ar[x] = .75f*cov[y1+x]+.25f*cov[y2+x];
				br[x] = .75f*mc[y1+x]+.25f*mc[y2+x];
			}
			for (int x = FM/2; x < hw-FM/2; x++) for (int k = 0; k < 2; k++) {
				int i = y*w+2*x+k, u = x+2*k-1;
				float ca = .75f*ar[x]+.25f*ar[u], cb = .75f*br[x]+.25f*br[u];
				float dim = mg[y1+x]*mg[y1+x]; dim /= dim + doubt*doubt;
				float sat = dim * X[i] / (X[i]+2*n2+.0002f+0.50f*sqrtf(read*j->spread));
				/* Do not carry a bright intercept into deep shadow. */
				float broad = ca*X[i]+cb;
				broad *= MIN(1.f,2*X[i]/(mg[y1+x]+.0001f));
				float t = .75f*sr[x]+.25f*sr[u];
				t *= MIN(1.f,2*t);
				C[c][i] = (broad+t*(C[c][i]-broad))*sat;
			}
		}
	}
	for (int y = FM; y < h-FM; y++) for (int x = FM; x < w-FM; x++) {
		int i = y*w+x;
		C[1][i] = -(.2126f*C[0][i]+.0722f*C[2][i])/.7152f;
	}
}

/* (1 2 1)/4 both ways between pixels a step apart */
static void binomial(const float *restrict in, float *restrict out, int w, int h, int margin, int step)
{
	const int r = step*w;
	for (int y = margin; y < h-margin; y++) for (int x = margin; x < w-margin; x++) {
		const float *q = in+y*w+x;
		out[y*w+x] = (4*q[0]+2*(q[-step]+q[step]+q[r]+q[-r])+q[-r-step]+q[-r+step]+q[r-step]+q[r+step])*(1.f/16);
	}
}

static void finish_strip(int s, void *p)
{
#ifdef PROF
	double tp = now_ms();
#endif
	Job *j = p; int y0 = PPP_CROP + s / FNX * FS, y1 = MIN(y0 + FS, H - PPP_CROP), a0 = y0 - FM, h = (y1 - y0 + 2 * FM + 1) & ~1;
	int x0 = PPP_CROP + s % FNX * FW, x1 = MIN(x0 + FW, W - PPP_CROP), b0 = x0 - FM, w = (x1 - x0 + 2 * FM + 1) & ~1; size_t n = (size_t) w * h;
	float *buf = malloc(n * sizeof(float) * 9);
	if (!buf) { j->failed = 1; return; }
	float *C[3], *Y = buf + 3 * n, *S = buf + 4 * n, *A = buf + 5 * n, *B = buf + 6 * n, *T = buf + 7 * n, *X = buf + 8 * n, *E = buf + n; /* reuse the green residual until the final conversion */
	for (int c = 0; c < 3; c++) C[c] = buf + c * n;
	t_uneven = 0; for (int y = MAX(a0 / BLK - 1, 0); y <= MIN((a0 + h) / BLK + 1, BY - 1); y++) for (int x = MAX(b0 / BLK - 1, 0); x <= MIN((b0 + w) / BLK + 1, BX - 1); x++) t_uneven |= j->power[y][x] > 1.3f * j->spread;
	for (int y = 0; y < h; y++) {
		size_t row = (size_t)CLAMP(a0+y,0,H-1)*W;
		for (int x = 0; x < w; x++) {
			/* The front crop is narrower than the filter margin. */
			float rgb[3]; colour(j,row+CLAMP(b0+x,0,W-1),rgb);
			float l = MAX(LUMA(rgb),1e-4f);
			int i = y*w+x;
			Y[i] = l; C[0][i] = rgb[0]-l; C[2][i] = rgb[2]-l;
		}
	}
	MARK(0);
	/* Estimate the variance of structure above the noise floor, then
	 * average overlapping local fits to avoid printing a box around edges. */
	float model = j->shot*j->norm*SCALE;
	float n2 = LUMA_N*model*j->spread;
	float unit_read = j->read*j->norm*SCALE/j->shot;
	/* Four pixels of the finer grid share each sample: their grain is coarser, and the windows below see fewer independent ones. */
	const float seen = n2*(j->fine ? 1.7f : 1.f);   /* 2.5 in all: 1.5 of it is in the map of the noise already */
	int radius = 3;
	box_small(Y,A,w,h,radius,T);
	for (size_t i = 0; i < n; i++) S[i] = Y[i]*Y[i];
	box_small(S,B,w,h,radius,T);
	float grain[FW+2*FM+2];
	for (int y = 0; y < h; y++) {
		local_noise(j,a0+y,b0,1,w,grain);
		for (int x = 0; x < w; x++) {
			int i = y*w+x;
			float v = seen*grain[x]*(A[i]+.01f+READ_SEEN*unit_read), texture = MAX(B[i]-A[i]*A[i]-2.5f*v,0.f);
			S[i] = texture / (texture+1.4f*v);
			B[i] = A[i]*(1-S[i]);
		}
	}
	box_small(S,E,w,h,radius,T);
	box_small(B,X,w,h,radius,T);
	/* The wide window sees an edge from six pixels away and would leave
	 * a band of grain beside it. There a 3x3 estimate decides instead. */
	for (int y = 0; y < h; y++) {
		const float *q = Y+y*w; float *t = T+y*w, *u = B+y*w;
		t[0] = 3*q[0]; u[0] = 3*q[0]*q[0]; t[w-1] = 3*q[w-1]; u[w-1] = 3*q[w-1]*q[w-1];
		for (int x = 1; x < w-1; x++) { t[x] = q[x-1]+q[x]+q[x+1]; u[x] = q[x-1]*q[x-1]+q[x]*q[x]+q[x+1]*q[x+1]; }
	}
	float extra = .01f+READ_SEEN*unit_read;
	for (int y = 0; y < h; y++) {
		int up = y ? -w : 0, dn = y < h-1 ? w : 0; local_noise(j,a0+y,b0,1,w,grain);
		for (int x = 0; x < w; x++) {
			int i = y*w+x;
			float m = (T[i+up]+T[i]+T[i+dn])*(1.f/9), v = seen*grain[x]*(A[i]+extra);
			float texture = MAX((B[i+up]+B[i]+B[i+dn])*(1.f/9)-m*m-2*v,0.f);
			float near = m+texture/(texture+v)*(Y[i]-m);
			X[i] = MAX(X[i]+E[i]*near,1e-4f);
		}
	}
	memcpy(S,E,n*sizeof *S);
	MARK(1);
	chroma(j,a0,b0,C,X,w,h,n2,model,Y,B,E,T);
	MARK(2);
	/* Undo the softness of lens and merge with the Laplacian of a 3x3
	 * binomial: it peaks near a quarter cycle and is zero at the mosaic
	 * frequencies. The lens passes .5 there (slanted edges, raw green), the
	 * merge .3. On the finer grid blur and mosaic are twice as wide, and so
	 * is the filter. Hair and strokes may pass their neighbours by up to a
	 * fifth of the local contrast, the less the stronger it is: at a step of
	 * 10:1 that would be a rim. */
	const int step = 1+j->fine, row = step*w; const float sharp = (j->fine ? 6.f : 5.f)/(1.f+0.25f*j->shot), *soft = T;
	binomial(X,T,w,h,1,1);
	if (j->fine) { binomial(T,A,w,h,3,2); soft = A; }
	for (int y = 5; y < h-5; y++) for (int x = 5; x < w-5; x++) {
		int i = y*w+x; const float *q = X+i, *t = soft+i;
		float lo = MIN(MIN(MIN(q[-step],q[step]),MIN(q[row],q[-row])),q[0]), hi = MAX(MAX(MAX(q[-step],q[step]),MAX(q[row],q[-row])),q[0]);
		float d = t[0]-.25f*(t[-step]+t[step]+t[row]+t[-row]), k = lo/hi, over = .2f*(hi-lo)*k*k;
		B[i] = CLAMP(q[0]+sharp*S[i]*d, lo-over, hi+over);
	}
	MARK(3);
	/* tone */
	for (int y = FM; y < FM + y1 - y0; y++) {
		uint8_t *o = j->rgb + ((size_t) (a0 + y - PPP_CROP) * PPP_OUT_W + x0 - PPP_CROP) * 3; size_t d = (size_t) y * w; float fy = CLAMP((a0 + y + .5f) / DS - .5f, 0.f, j->lh - 1.001f); int yi = fy; fy -= yi; float V[4][W / DS + 1];
		for (int k = 0; k < 4; k++) { const float *q = j->ab[k] + (size_t) yi * j->lw; for (int x = MAX(0,b0 / DS - 1); x <= MIN((b0 + w) / DS + 1, j->lw - 1); x++) V[k][x] = (1 - fy) * q[x] + fy * q[x + j->lw]; if ((b0 + w) / DS + 1 >= j->lw - 1) V[k][j->lw] = V[k][j->lw - 1]; }
		int m = x1 - x0; float Lx[FW], ba[FW], nl[FW], rr[FW], gg[FW], bb[FW]; const float *restrict e = B + d + FM, *restrict xx = X + d + FM;
		for (int x = 0; x < m; x++) Lx[x] = flog2(e[x] > 1e-4f ? e[x] : 1e-4f);
		for (int x = 0; x < m; x++) {
			float fx = (x0 + x + .5f) / DS - .5f; int xi = fx; fx -= xi;
#define AT(k) (V[k][xi] + fx * (V[k][xi + 1] - V[k][xi]))
			float base = AT(0) * Lx[x] + AT(1), mid = AT(2) * Lx[x] + AT(3), t = CLAMP((base + 12) * 10, 0.f, 159.9f); int ti = t; t -= ti;
			ba[x] = j->tone[ti] + t * (j->tone[ti + 1] - j->tone[ti]) + CAL_MID * (mid - base) + CAL_DETAIL * (Lx[x] - mid);
			/* Back off local contrast as shadows approach the noise floor. */
			float detail = Lx[x]-mid;
			float confidence = xx[x]/(xx[x]+6*n2);
			ba[x] -= (CAL_DETAIL-1.f)*(1-confidence)*detail;
		}
		for (int x = 0; x < m; x++) nl[x] = fexp2(ba[x]);
		const float *restrict c0 = C[0] + d + FM, *restrict c1 = C[1] + d + FM, *restrict c2 = C[2] + d + FM;
		for (int x = 0; x < m; x++) {
			float v = xx[x], k = nl[x] / v, r = v + c0[x], g = v + c1[x], b = v + c2[x]; r = (r > 0 ? r : 0) * k; g = (g > 0 ? g : 0) * k; b = (b > 0 ? b : 0) * k;
			/* roll clipped colours towards white; the first reaches white soon enough for paper to be white */
			float mx = r > g ? r : g; mx = mx > b ? mx : b; float ov = mx - .75f; ov = ov > 0 ? ov : 0; float tg = .75f + .25f * ov / sqrtf(ov * ov + .0625f), q = ov > 0 ? tg / (mx + 1e-6f) : 1.f, wh = ov * ov / (ov * ov + 2.2f); tg = ov > 0 ? tg : 0;
			rr[x] = r * q * (1 - wh) + tg * wh; gg[x] = g * q * (1 - wh) + tg * wh; bb[x] = b * q * (1 - wh) + tg * wh;
		}
		for (int x = 0; x < m; x++) { rr[x] = sqrtf(rr[x]) * 4095.f + .5f; gg[x] = sqrtf(gg[x]) * 4095.f + .5f; bb[x] = sqrtf(bb[x]) * 4095.f + .5f; } /* index by square root: fine steps in the shadows */
		for (int x = 0; x < m; x++, o += 3) { o[0] = g_srgb[(int) rr[x]]; o[1] = g_srgb[(int) gg[x]]; o[2] = g_srgb[(int) bb[x]]; }
	}
	MARK(4);
	free(buf);
}

static void free_pyramids(Job *j)
{
	for (int i = 0; i < j->n; i++) for (int l = 0; l < 5; l++) {
		free(j->pyr[i].l[l]); j->pyr[i].l[l] = NULL;
	}
}

/* ---- lights ----
 * What is burnt out in the burst comes from a few frames with less light. They are a burst of their own, merged only where needed:
 * aligned to the reference of the others, which works because lamps and windows are a small part of what the tiles see. */
static int shorts_align(Job *j, uint8_t **raw, const PppShot *shot)
{
	Job *s = calloc(1, sizeof *s); if (!s) return -1;
	j->shorts = s; atomic_init(&s->failed,0); s->n = shot->shorts; s->wide = j->wide; s->black = j->black; s->raw = raw; s->fine = j->fine; j->less = shot->less;
	noise_params(shot->short_gain,s->wide,shot->plain,&s->shot,&s->read); memcpy(s->wb,j->wb,sizeof s->wb);
	s->trust = malloc(sizeof *s->trust * s->n); if (!s->trust) return -1;
	par(s->n, prep, s); if (s->failed) return -1;
	/* To each other first: they see what is in the lights, the others do not. Then the first of them to the reference, its pyramid as if
	 * it had got as much light, burnt places included. */
	s->ref = 0; par(s->n, align, s);
	for (int y = 0; y < BY; y++) for (int x = 0; x < BX; x++) cell_mean(raw[0],x*BLK,y*BLK,s->wide,s->means[y][x]);
	par(s->n, trust, s); if (s->failed) return -1;
	const float b = 4*s->black; for (int l = 0; l < 5; l++) { uint16_t *q = s->pyr[0].l[l]; const size_t n = (size_t) s->pyr[0].w[l]*s->pyr[0].h[l]; for (size_t k = 0; k < n; k++) { float v = (q[k]-b)*j->less+b; q[k] = CLAMP(v,0.f,1020.f); } }
	float (*u0)[TX] = malloc(sizeof(float)*TY*TX*2), (*v0)[TX] = u0+TY; if (!u0) return -1;
	s->ref = s->n; s->pyr[s->n] = j->pyr[j->ref]; align(0, s); memset(&s->pyr[s->n],0,sizeof(Pyr)); s->ref = -1; memcpy(u0,s->fu[0],sizeof s->fu[0]); memcpy(v0,s->fv[0],sizeof s->fv[0]);
	for (int i = 1; i < s->n; i++) { static float du[TY][TX], dv[TY][TX]; for (int y = 0; y < TY; y++) for (int x = 0; x < TX; x++) flow_at(s,i,(x+.5f)*TILE+u0[y][x],(y+.5f)*TILE+v0[y][x],&du[y][x],&dv[y][x]); for (int y = 0; y < TY; y++) for (int x = 0; x < TX; x++) { s->fu[i][y][x] = u0[y][x]+du[y][x]; s->fv[i][y][x] = v0[y][x]+dv[y][x]; } }
	free(u0);
	/* Inside a burnt place nothing tells whether the frames fit, so the rest of the picture must. */
	for (int i = 0; i < 1; i++) {
		const uint16_t *A = j->pyr[j->ref].l[3], *B = s->pyr[i].l[3]; const int w = s->pyr[i].w[3], h = s->pyr[i].h[3]; double n = 1e-9, sa = 0, sb = 0, aa = 0, bb = 0, ab = 0;
		for (int y = 1; y < h-1; y++) for (int x = 1; x < w-1; x++) {
			float u, v; flow_at(s,i,x*8+4,y*8+4,&u,&v); const float X = x+u*.125f, Y = y+v*.125f; const int xi = floorf(X), yi = floorf(Y); if (xi < 0 || yi < 0 || xi+1 >= w || yi+1 >= h) continue;
			const uint16_t *q = B+yi*w+xi; const float f = X-xi, g = Y-yi, p1 = (1-g)*((1-f)*q[0]+f*q[1])+g*((1-f)*q[w]+f*q[w+1]), r = A[y*w+x]; if (r > 800) continue;
			const double c = sqrtf(MAX(r-b,0.f)+8), d = sqrtf(MAX(p1-b,0.f)+8); n++; sa += c; sb += d; aa += c*c; bb += d*d; ab += c*d;
		}
		const double fit = (ab/n-sa/n*sb/n)/sqrt(MAX((aa/n-sa/n*sa/n)*(bb/n-sb/n*sb/n),1e-12)); for (int k = 0; k < s->n; k++) s->sharp[k] = fit > .9 ? 1 : 0;
#ifdef FITS
		fprintf(stderr,"short %d fits %.3f, moved %.0f px\n",i,fit,s->shake[i]);
#endif
	}
	/* what the frames think of each other was found on the grid of the first of them: move it to the reference's */
	float (*T)[BX] = malloc(sizeof(float)*BY*BX); if (!T) return -1;
	for (int i = 0; i <= s->n; i++) {
		float (*o)[BX] = i < s->n ? s->trust[i] : s->width; memcpy(T,o,sizeof(float)*BY*BX);
		for (int y = 0; y < BY; y++) for (int x = 0; x < BX; x++) { float u, v; flow_at(s,0,x*8+4,y*8+4,&u,&v); o[y][x] = T[CLAMP((int)lrintf(y+v*.125f),0,BY-1)][CLAMP((int)lrintf(x+u*.125f),0,BX-1)]; }
		if (i < s->n) s->drop[i] = s->sharp[i];
	}
	free(T);
	s->ref = 0; free_pyramids(s); return s->failed ? -1 : 0;
}
/* where the merged samples come near the end of the scale; half size, a little wider than the lights themselves: at their rim
 * burnt samples have already been averaged with good ones */
static void hot_rows(int t, void *p)
{
	Job *j = p; const float a = (185+j->black)*SCALE, k = 255/(40*SCALE);
	for (int y = t*16; y < MIN(t*16+16,GH); y++) for (int x = 0; x < GW; x++) {
		int m = 0; for (int c = 0; c < 3; c++) { const uint16_t *q = j->mrg[c]+(size_t)2*y*W+2*x; m = MAX(m,MAX(MAX(q[0],q[1]),MAX(q[W],q[W+1]))); }
		float v = (m-a)*k; j->hot[(size_t)y*GW+x] = CLAMP(v,0.f,255.f);
	}
}
static int hot_find(Job *j)
{
	const size_t n = (size_t)GW*GH; j->hot = malloc(n); uint8_t *t = malloc(n); if (!j->hot || !t) { free(t); return -1; }
	par((GH+15)/16, hot_rows, j);
	size_t sum = 0; for (size_t i = 0; i < n; i++) sum += j->hot[i] > 127; j->burnt = sum/(float)n;
	if (sum < 40) { free(j->hot); j->hot = NULL; free(t); return 0; }
	/* wider by two, then soft */
	for (int y = 0; y < GH; y++) { const uint8_t *q = j->hot+(size_t)y*GW; uint8_t *o = t+(size_t)y*GW; for (int x = 0; x < GW; x++) { int m = 0; for (int d = -2; d <= 2; d++) m = MAX(m,q[CLAMP(x+d,0,GW-1)]); o[x] = m; } }
	for (int y = 0; y < GH; y++) { uint8_t *o = j->hot+(size_t)y*GW; memset(o,0,GW); for (int d = -2; d <= 2; d++) { const uint8_t *q = t+(size_t)CLAMP(y+d,0,GH-1)*GW; for (int x = 0; x < GW; x++) o[x] = MAX(o[x],q[x]); } }
	for (int y = 0; y < GH; y++) { const uint8_t *q = j->hot+(size_t)y*GW; uint8_t *o = t+(size_t)y*GW; for (int x = 0; x < GW; x++) { int m = 0; for (int d = -1; d <= 1; d++) m += q[CLAMP(x+d,0,GW-1)]; o[x] = m/3; } }
	for (int y = 0; y < GH; y++) { const uint8_t *a = t+(size_t)MAX(y-1,0)*GW, *b = t+(size_t)y*GW, *c = t+(size_t)MIN(y+1,GH-1)*GW; uint8_t *o = j->hot+(size_t)y*GW; for (int x = 0; x < GW; x++) o[x] = (a[x]+b[x]+c[x])/3; }
	free(t); return 0;
}
static void lights_rows(int t, void *p)
{
	Job *j = p; Job *s = j->shorts; const float less = j->less;
	for (int by = t; by <= t; by++) for (int bx = 0; bx < BX; bx++) {
		if (!s->need[by][bx]) continue; float sum = 0;
		for (int y = by*BLK; y < by*BLK+BLK; y++) for (int x = bx*BLK; x < bx*BLK+BLK; x++) {
			float w = j->hot[(size_t)(y/2)*GW+x/2]*(1.f/255); if (w <= 0) continue; const size_t i = (size_t)y*W+x;
			float a[3], b[3], top = 0; for (int c = 0; c < 3; c++) { a[c] = j->clean[c][i]-512.f; b[c] = (s->clean[c][i]-512.f)*less; }
			/* something that has moved away: a burnt place cannot be darker than burnt */
			const float ya = a[0]+2*a[1]+a[2], yb = b[0]+2*b[1]+b[2]; w *= CLAMP((yb/MAX(ya,1.f)-.6f)*4,0.f,1.f); sum += w;
			for (int c = 0; c < 3; c++) { a[c] += w*(b[c]-a[c]); top = MAX(top,a[c]); }
			int e = 0; if (top > 60000.f) e = MIN((int)ceilf(32*flog2(top*(1.f/60000.f))),255); const float k = 1/g_lift[e]; j->lift[i] = e;
			for (int c = 0; c < 3; c++) j->clean[c][i] = CLAMP(a[c]*k+512.5f,0.f,65535.f);
		}
		sum *= 1.f/(BLK*BLK); const float noise = s->power[by][bx]*s->shot*less/j->shot; j->power[by][bx] += sum*(MAX(noise,j->power[by][bx])-j->power[by][bx]);
	}
}
static int lights(Job *j)
{
	Job *s = j->shorts; s->rows = j->rows; s->need = calloc(BY, BX); j->lift = calloc(W, H); if (!s->need || !j->lift) return -1;
	for (int i = 0; i < 256; i++) g_lift[i] = exp2f(i/32.f);
	for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) if (j->hot[(size_t)y*GW+x]) { const int a = x/(BLK/2), b = y/(BLK/2); for (int v = MAX(b-1,0); v <= MIN(b+1,BY-1); v++) for (int u = MAX(a-1,0); u <= MIN(a+1,BX-1); u++) s->need[v][u] = 1; x |= BLK/2-1; }
	for (int c = 0; c < 3; c++) { s->mrg[c] = calloc((size_t)W*H,2); s->clean[c] = calloc((size_t)W*H,2); if (!s->mrg[c] || !s->clean[c]) return -1; } /* only the parts in use take memory */
	par(s->fine ? 4*((BY+1)/2) : BY, merge_tile, s); par((H+31)/32, reconstruct, s); par(BY, lights_rows, j);
	for (int c = 0; c < 3; c++) { free(s->mrg[c]); free(s->clean[c]); s->mrg[c] = s->clean[c] = NULL; }
	return 0;
}

static int merge(Job *j)
{
	for (int c = 0; c < 3; c++) {
		j->mrg[c] = malloc((size_t)W*H*2);
		j->clean[c] = malloc((size_t)W*H*2);
		if (!j->mrg[c] || !j->clean[c]) return -1;
	}
	j->rows = malloc(sizeof *j->rows);
	if (!j->rows) return -1;
	rows_init(j->rows, j->wb, j->fine);
	par(j->fine ? 4*((BY+1)/2) : BY, merge_tile, j);
	if (j->shorts) { int fit = 0; for (int i = 0; i < j->shorts->n; i++) fit += j->shorts->sharp[i] > 0; if (fit && hot_find(j)) return -1; }
	par((H+31)/32, reconstruct, j);
	if (j->hot && lights(j)) return -1;
	/* Mean inverse effective frame count: the finish scales the sensor's
	 * noise model by it. Measuring noise in the picture instead mistook
	 * fine texture for noise and noise without its finest part for none. */
	double spread = 0;
	for (int y = 0; y < BY; y++) for (int x = 0; x < BX; x++) spread += j->power[y][x];
	j->spread = spread/(BX*BY);
	/* The lens correction lifts the sides up to threefold and the noise with them: photons as the gain (against the lifted light), read noise
	 * as its square. The filters only ask how much noisier a place is than the average. For the front camera the plain gain: it leaves
	 * the corners with as little grain, and the root more began to cost fur its hairs. At 2x the kernel is narrower and leaves more of it. */
#ifdef PPP_FRONT
#define LIFTED(g) (g)
#else
#define LIFTED(g) ((g) * sqrtf(g))
#endif
	for (int y = 0; y < BY; y++) for (int x = 0; x < BX; x++) {
		const int v = j->fine ? RY0/BLK + y/2 : y, u = j->fine ? RX0/BLK + x/2 : x; const float g = g_lsc[1][(v * 16 + BY / 2) / (BY - 1) * 17 + (u * 16 + BX / 2) / (BX - 1)];
		j->power[y][x] *= j->fine ? 1.5f * LIFTED(g) : MAX(LENS_NOISE * LIFTED(g), 1.f);
	}
	for (int c = 0; c < 3; c++) {
		free(j->mrg[c]); j->mrg[c] = j->clean[c]; j->clean[c] = NULL;
	}
	return 0;
}

static int develop(uint8_t **frames, int n, const PppShot *shot, uint8_t *rgb, PppReport *rep)
{
	if (n < 1 || n > MAXN || (shot->bits && shot->bits != 8 && shot->bits != 10)) return -1;
#ifdef __GLIBC__
	/* tiles allocate the same scratch over and over: do not hand it back in between */
	mallopt(M_MMAP_THRESHOLD, 16 << 20); mallopt(M_TRIM_THRESHOLD, 64 << 20);
#endif
	double t0 = now_ms(), t1, t2, t3; int status = -1; const int shorts = CLAMP(shot->shorts, 0, n-1); n -= shorts;
	Job *j = calloc(1, sizeof *j);
	if (!j) return -1;
	atomic_init(&j->failed,0); atomic_init(&j->nspecks,0);
	j->n = n; j->wide = shot->bits == 10; j->black = j->wide ? (shot->black10 > 0 ? (float) shot->black10 : BLACK10)*.25f : BLACK;
	j->deep = shot->black10 > 0; j->raw = frames; noise_params(shot->gain,j->wide,shot->plain,&j->shot,&j->read); j->ev = exp2f(shot->ev); j->fine = shot->superres == 2; j->rgb = rgb; j->trust = malloc(sizeof *j->trust * n);
	if (!j->trust) goto done;
	for (int i = 0; i <= 4096; i++) { float v = i / 4095.f; v = MIN(v * v, 1.f); g_srgb[i] = (v <= .0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - .055f) * 255 + .5f; }
#ifdef PPP_FRONT
	if (j->deep && n > 3 && !getenv("PPP_NO_SPECKS")) { if (!(j->mark = calloc(W, H))) goto done; par(H/32, specks, j); par(n, specks_off, j); free(j->mark); j->mark = NULL; }
#endif
	par(n, prep, j);
	if (j->failed) goto done;
	double best = -1; for (int i = 0; i < n; i++) { double z, s = sharpness(j, &j->pyr[i], &z);
		s = MAX(s - z, 0) + .03 * z; /* the share in reserve: where only noise is left, all frames count alike */ j->sharp[i] = s; best = MAX(best, s); }
	/* The sharpest leads; of those that are as sharp but for a few percent, which is chance, the first: it is the nearest to the tap. */
	while (j->sharp[j->ref] < .96 * best) j->ref++;
	float rg = shot->wb_r, bg = shot->wb_b; if (rg <= 0 || bg <= 0) estimate_light(frames[j->ref], W * (1+j->wide), 1+j->wide, &rg, &bg);
	lens_for(warmth(rg, bg)); color(rg, bg, j->m, j->wb);
	/* frames smeared by hand shake count less */
	for (int i = 0; i < n; i++) { float q = j->sharp[i] / MAX(best, 1); j->sharp[i] = i == j->ref ? 1 : MAX(q * q * q, .02f); }
	par(n, align, j);
	if (j->failed) goto done;
	for (int y = 0; y < BY; y++) for (int x = 0; x < BX; x++)
		cell_mean(frames[j->ref],x*BLK,y*BLK,j->wide,j->means[y][x]);
	par(n, trust, j);
	if (j->failed) goto done;
	if (shorts && shot->less > 1 && shorts_align(j,frames+n,shot)) goto done;
	free_pyramids(j); t1 = now_ms();
	if (merge(j)) goto done;
	t2 = now_ms();
	if (analyse(j)) goto done;
	if (surroundings(j)) goto done;
	par((PPP_OUT_H + FS - 1) / FS * FNX, finish_strip, j);
	if (j->failed) goto done;
	t3 = now_ms();
#ifdef PROF
	static const char *nm[] = { "load", "luma", "chroma", "sharpen", "tone" }; for (int i = 0; i < 5; i++) fprintf(stderr, "%s %.0f  ", nm[i], prof[i] / 1e3); fputc('\n', stderr);
#endif
	if (rep) { memset(rep, 0, sizeof *rep); rep->specks = atomic_load(&j->nspecks); rep->reference = j->ref; for (int i = 0; i < n; i++) { rep->used += i == j->ref || j->drop[i] >= .15f; rep->shake = MAX(rep->shake, j->shake[i]); } rep->ms_align = t1 - t0; rep->ms_merge = t2 - t1; rep->ms_finish = t3 - t2; rep->ms_total = t3 - t0; rep->wb_r = rg; rep->wb_b = bg; rep->burnt = j->burnt; }
	status = 0;
done:
	free_pyramids(j);
	for (int c = 0; c < 3; c++) { free(j->mrg[c]); free(j->clean[c]); }
	if (rep && j->gain && !j->failed) { /* the part of the map that the photo shows */
		const int c = PPP_CROP / DS, gw = PPP_OUT_W / DS, gh = PPP_OUT_H / DS; for (int y = 0; y < gh; y++) memmove(j->gain + (size_t) y * gw, j->gain + (size_t) (y + c) * j->lw + c, gw);
		rep->gain = j->gain; rep->gain_w = gw; rep->gain_h = gh; rep->gain_max = j->gain_max; j->gain = NULL;
	}
	free(j->gain);
	for (int k = 0; k < 4; k++) free(j->ab[k]);
	if (j->shorts) { Job *s = j->shorts; free_pyramids(s); for (int c = 0; c < 3; c++) { free(s->mrg[c]); free(s->clean[c]); } free(s->need); free(s->trust); free(s); }
	free(j->hue); free(j->hot); free(j->lift); free(j->rows); free(j->trust); free(j);
#ifdef __GLIBC__
	malloc_trim(0);
#endif
	return status;
}

#ifdef PPP_FRONT
const PppEngine ppp_front
#else
const PppEngine ppp_rear
#endif
	= { W, H, PPP_OUT_W, PPP_OUT_H, develop, estimate_light, light_from_cells, color, lens_table, { .734f, .411f }, set_defects, BLACK, NOISE_A, BLACK10, scene, black_sites, set_plain };
