/* A night sky with a known truth, fed frame by frame to the astro engine.
 *
 *   astro-sim OUT_PREFIX FRAMES [W H]      env: SEED, K1 (lens distortion, default -.04), GAIN (2), EXPOSURE (.717),
 *                                               RUNS (comma list of astro,plain,single,nearest,norej,nohot,nok1,list,allsky,nograd,
 *                                               dark: with a dark calibration made here first),
 *                                               POLE (1: the celestial pole near the picture centre), NOGROUND (1: sky all over),
 *                                               CITY (1: no sky at all: a dark wall, lit windows from dim to five times over
 *                                               saturation, a red neon sign, door lights; also writes OUT_PREFIX-lights.pgm:
 *                                               1 window well below saturation, 2 every colour saturated, 3 neon, 4 in between),
 *                                               GLOW (sky brightness against the suburban default; .1 is a dark site),
 *                                               BUMP (frame from which the stars sit 9 px aside: a test of finding them again, the ground stays), CLOUD (frame, 12 frames without stars)
 * Build: clang -O3 -ffast-math -std=gnu11 -w -o astro-sim tools/astro-sim.c src/astro.c src/darkcal.c -lm
 * Writes OUT_PREFIX-<run>.ppm, -<run>.lin (float rgb before the tone curve), OUT_PREFIX-stars.txt (x y mag r/g b/g sky),
 * OUT_PREFIX-truth.txt (what else is in the scene) and OUT_PREFIX-ground.pgm.
 *
 * The scene: stars to magnitude 9.5 with the real slope of counts and black-body colours, a Moffat point spread that
 * widens to the corners, the sky turning about a pole 58 degrees off the axis, lens distortion and vignetting, sky glow
 * that brightens to the horizon and to one side, a hill line with trees, a lit house wall with a bar target, a lamp, dark
 * current with amplifier glow in a corner, hot pixels, phase pixels, a satellite, a blinking plane, and the noise model
 * var = 0.688*gain*signal + 0.64 + 1.68*gain^2 in 10-bit units (0.172, 0.04, 0.105 in 8-bit ones, measured). */
#include "../src/astro.h"
#include "../src/darkcal.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

static int W = 4208, H = 3120;
static const double F = 3250, OMEGA = 7.2921e-5; static double AXIS[3] = { .30, -.80, .52 };   /* POLE=1: the pole near the picture centre */
static double K1 = -.04, GAIN = 2, EXPO = .717;
#define BLACK 64.4f
#define KS 15
#define PH 8
static float kern[3][PH * PH][KS * KS];
static const double FWHM[3] = { 2.4, 2.8, 3.2 };

typedef struct { double ray[3]; float mag, rg, bg, flux; } SimStar;
static SimStar *stars; static int nstars;
static float *base;      /* electrons per frame that do not move: glow, ground, dark current */
static uint8_t *gmask;   /* 1: ground */
static uint64_t rng_s = 88172645463325252ull;
static double rnd(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return (rng_s >> 11) * (1.0 / 9007199254740992.0); }

static void axis_rot(double t, double *R)
{
	double n = sqrt(AXIS[0] * AXIS[0] + AXIS[1] * AXIS[1] + AXIS[2] * AXIS[2]), k[3] = { AXIS[0] / n, AXIS[1] / n, AXIS[2] / n }, th = OMEGA * t, c = cos(th), s = sin(th), v = 1 - c;
	R[0] = c + k[0] * k[0] * v; R[1] = k[0] * k[1] * v - k[2] * s; R[2] = k[0] * k[2] * v + k[1] * s; R[3] = k[1] * k[0] * v + k[2] * s; R[4] = c + k[1] * k[1] * v; R[5] = k[1] * k[2] * v - k[0] * s; R[6] = k[2] * k[0] * v - k[1] * s; R[7] = k[2] * k[1] * v + k[0] * s; R[8] = c + k[2] * k[2] * v;
}
static int project(const double *r, double ox, double oy, double *x, double *y)
{
	if (r[2] < .1) return 0; double ux = r[0] / r[2], uy = r[1] / r[2], s = 1 + K1 * (ux * ux + uy * uy); *x = ux * s * F + (W - 1) * .5 + ox; *y = uy * s * F + (H - 1) * .5 + oy; return 1;
}
static double vignette(double x, double y) { double dx = x - (W - 1) * .5, dy = y - (H - 1) * .5, r2 = (dx * dx + dy * dy) / ((W * W + H * H) * .25); return 1 / (1 + .9 * r2); }
static inline int cfa(int x, int y) { return (y & 1) ? ((x & 1) ? 2 : 1) : ((x & 1) ? 1 : 0); }
static void planck(double T, float *rg, float *bg)
{ /* relative to a 5800 K star, which reads as the daylight white of the sensor */
	double l[3] = { 610e-9, 535e-9, 465e-9 }, v[3], s[3]; for (int i = 0; i < 3; i++) { v[i] = 1 / (pow(l[i], 5) * (exp(1.4388e-2 / (l[i] * T)) - 1)); s[i] = 1 / (pow(l[i], 5) * (exp(1.4388e-2 / (l[i] * 5800)) - 1)); }
	*rg = .59035 * (v[0] / v[1]) / (s[0] / s[1]); *bg = .70155 * (v[2] / v[1]) / (s[2] / s[1]);
}
static void splat(float *img, double x, double y, const float rgb[3], int masked)
{ /* rgb: electrons per frame a pixel of each colour would gather from the whole star */
	double dx = x - (W - 1) * .5, dy = y - (H - 1) * .5, r2 = (dx * dx + dy * dy) / ((W * W + H * H) * .25); int ki = r2 < .25 ? 0 : r2 < .65 ? 1 : 2;
	int ix = (int) floor(x), iy = (int) floor(y), px = (int) ((x - ix) * PH), py = (int) ((y - iy) * PH); const float *k = kern[ki][py * PH + px]; float v = vignette(x, y);
	for (int j = 0; j < KS; j++) { int yy = iy + j - KS / 2; if (yy < 0 || yy >= H) continue; for (int i = 0; i < KS; i++) { int xx = ix + i - KS / 2; if (xx < 0 || xx >= W) continue; if (masked && gmask[(size_t) yy * W + xx]) continue; img[(size_t) yy * W + xx] += k[j * KS + i] * rgb[cfa(xx, yy)] * v; } }
}

typedef struct { const float *e; uint16_t *raw; uint64_t seed; int y0, y1; } NoiseJob;
static void *noise_rows(void *p)
{
	NoiseJob *j = p; uint64_t s = j->seed; const float K = .688f * GAIN, rn2 = (.64f + 1.68f * GAIN * GAIN) / (K * K);
#define U() (s ^= s << 13, s ^= s >> 7, s ^= s << 17, (float) ((s >> 40) + 1) * (1.f / 16777217.f))
	for (int y = j->y0; y < j->y1; y++) { float row = 0; /* no row noise in the model */
		for (int x = 0; x < W; x += 2) { const float *e = j->e + (size_t) y * W + x; float u1 = U(), u2 = U(), r = sqrtf(-2 * logf(u1)), g0 = r * cosf(6.2831853f * u2), g1 = r * sinf(6.2831853f * u2);
			float pd0 = 1, pd1 = 1; int cy = y & 31, cx = x & 31;   /* phase pixels: half the light */
			if ((cy == 0 && (cx == 8 || cx == 24)) || (cy == 16 && (cx == 0 || cx == 16))) pd1 = .5f; if ((cy == 13 && (cx == 2 || cx == 18)) || (cy == 29 && (cx == 10 || cx == 26))) pd0 = .5f;
			float a = e[0] * pd0, b = e[1] * pd1, va = BLACK + row + K * (a + g0 * sqrtf(a + rn2)), vb = BLACK + row + K * (b + g1 * sqrtf(b + rn2));
			j->raw[(size_t) y * W + x] = va < 0 ? 0 : va > 1023 ? 1023 : (uint16_t) (va + .5f); j->raw[(size_t) y * W + x + 1] = vb < 0 ? 0 : vb > 1023 ? 1023 : (uint16_t) (vb + .5f); }
	}
	return NULL;
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "astro-sim OUT_PREFIX FRAMES [W H]\n"); return 1; }
	const char *out = argv[1]; int frames = atoi(argv[2]); if (argc > 4) { W = atoi(argv[3]); H = atoi(argv[4]); }
	if (getenv("SEED")) rng_s ^= strtoull(getenv("SEED"), 0, 10) * 0x9E3779B97F4A7C15ull; if (getenv("K1")) K1 = atof(getenv("K1")); if (getenv("GAIN")) GAIN = atof(getenv("GAIN")); if (getenv("EXPOSURE")) EXPO = atof(getenv("EXPOSURE"));
	if (getenv("POLE")) { AXIS[0] = .05; AXIS[1] = -.12; AXIS[2] = .99; }
	const char *runs_s = getenv("RUNS") ? getenv("RUNS") : "astro,plain,single"; int bump = getenv("BUMP") ? atoi(getenv("BUMP")) : -1, cloud = getenv("CLOUD") ? atoi(getenv("CLOUD")) : -1;
	const double dt = EXPO + .0001; size_t n = (size_t) W * H; char name[512];
	/* point spread: Moffat, beta 2.5, integrated over the pixel */
	for (int k = 0; k < 3; k++) { double al = FWHM[k] / (2 * sqrt(pow(2, 1 / 2.5) - 1));
		for (int p = 0; p < PH * PH; p++) { double ox = (p % PH + .5) / PH, oy = (p / PH + .5) / PH, sum = 0; float *t = kern[k][p];
			for (int j = 0; j < KS; j++) for (int i = 0; i < KS; i++) { double v = 0; for (int sj = 0; sj < 5; sj++) for (int si = 0; si < 5; si++) { double x = i - KS / 2 + (si + .5) / 5 - ox, y = j - KS / 2 + (sj + .5) / 5 - oy; v += pow(1 + (x * x + y * y) / (al * al), -2.5); } t[j * KS + i] = v; sum += v; }
			for (int i = 0; i < KS * KS; i++) t[i] /= sum; } }
	/* the ground: a hill line with trees */
	const double glow_k = getenv("GLOW") ? atof(getenv("GLOW")) : 1;
	base = calloc(n, sizeof *base); gmask = calloc(n, 1); float *top = malloc(W * sizeof *top); FILE *truth; snprintf(name, sizeof name, "%s-truth.txt", out); truth = fopen(name, "w");
	for (int x = 0; x < W; x++) top[x] = .76 * H + .013 * H * sin(x * 13.6 / W) + .008 * H * sin(x * 43.0 / W + 1);
	float *hill = malloc(W * sizeof *hill); memcpy(hill, top, W * sizeof *hill);
	for (int t = 0; t < 26; t++) { double cx = rnd() * W, hgt = (.02 + .07 * rnd()) * H, wd = (.008 + .016 * rnd()) * W; for (int x = MAX(0, (int) (cx - wd)); x < MIN(W, (int) (cx + wd)); x++) { double u = 1 - fabs(x - cx) / wd, v = top[x] - hgt * pow(u, .7) * (.8 + .2 * sin(x * .9)) ; if (v < top[x]) top[x] = v; } }
	for (int x = 0; x < W; x++) top[x] += 3 * (rnd() - .5);
	const int city = getenv("CITY") != NULL; uint8_t *lights = city ? calloc(n, 1) : NULL;
	if (city) { /* windows: half in neutral light, half in lamp light, crossed by dark bars */
		const double KD = .688 * GAIN, clip = 1023 - 64.4;
		for (size_t k = 0; k < n; k++) { int x = k % W, y = k / W; gmask[k] = 1; base[k] = (.25 * (1 + .4 * sin(x / 9.0) * sin(y / 7.0)) * (cfa(x, y) == 0 ? .8 : cfa(x, y) == 2 ? .5 : 1) * vignette(x, y) + .02) * EXPO; }
		for (int t = 0; t < 90; t++) { int ww = (.008 + .02 * rnd()) * W, wh = (.012 + .03 * rnd()) * H, x0 = rnd() * (W - ww), y0 = rnd() * (H - wh), warm = t & 1, neon = t >= 86; double lvl = 60 * pow(10, rnd() * 2.2) * EXPO, col[3] = { warm ? .86 : .59, 1, warm ? .35 : .70 };
			if (neon) { lvl = 2500 * EXPO; col[0] = 1.6; col[1] = .12; col[2] = .08; ww *= 3; wh /= 3; }
			for (int y = y0; y < y0 + wh; y++) for (int x = x0; x < x0 + ww; x++) { size_t k = (size_t) y * W + x; double bar = !neon && ((x - x0) % 24 < 3 || (y - y0) % 32 < 3) ? .15 : 1, v = vignette(x, y); base[k] = lvl * bar * col[cfa(x, y)] * v + .02 * EXPO;
				double lo = lvl * bar * v * KD * MIN(col[0], MIN(col[1], col[2])), hi = lvl * bar * v * KD * MAX(col[0], MAX(col[1], col[2])); lights[k] = bar < 1 ? 0 : neon ? 3 : hi < .5 * clip ? 1 : lo > 1.15 * clip ? 2 : 4; } }
		for (int t = 0; t < 12; t++) { float f = 4e5 * EXPO, rgb[3] = { f * .86f, f, f * .35f }; splat(base, rnd() * W, rnd() * H, rgb, 0); }
		snprintf(name, sizeof name, "%s-lights.pgm", out); FILE *lf = fopen(name, "wb"); fprintf(lf, "P5 %d %d 4\n", W, H); fwrite(lights, 1, n, lf); fclose(lf); }
	int hx0 = .55 * W, hx1 = .70 * W, hy0 = .80 * H, hy1 = .93 * H;   /* the house wall */
	for (int y = 0; y < H && !city; y++) for (int x = 0; x < W; x++) { size_t k = (size_t) y * W + x; int c = cfa(x, y); double v = vignette(x, y), e;
		if (y >= top[x] && !getenv("NOGROUND")) { gmask[k] = 1; double tex = 1 + .45 * sin(x / 5.3) * sin(y / 6.1) + .25 * sin(x / 17.0 + y / 23.0); e = .10 * tex;
			if (x >= hx0 && x < hx1 && y >= hy0 && y < hy1) { /* lit wall: bars of 8, 6 and 4 px, tilted a little, and a dark window */
				double u = x + .08 * y; int zone = (x - hx0) * 4 / (hx1 - hx0); double per = zone == 0 ? 8 : zone == 1 ? 6 : zone == 2 ? 4 : 0; e = 2.2; if (per > 0 && y < (hy0 + hy1) / 2) e = 2.2 * (1 + .6 * (fmod(u, per) < per / 2 ? 1 : -1)); if (zone == 3 && y > hy0 + 40 && y < hy1 - 40 && x > hx0 + (hx1 - hx0) * 7 / 8 - 60 && x < hx0 + (hx1 - hx0) * 7 / 8 + 60) e = .15; }
			e *= c == 0 ? .80 : c == 2 ? .50 : 1.0; }
		else { double g = .6 * glow_k * (1 + 3 * exp(-(hill[x] - y) / (.13 * H))) * (1 + .35 * x / W); e = g * (c == 0 ? .75 : c == 2 ? .45 : 1.0); }
		e = e * v + .02 + 1.5 * exp(-hypot(W - x, H - y) / (.07 * W));   /* dark current and amplifier glow */
		base[k] = e * EXPO; }
	fprintf(truth, "house %d %d %d %d\nglow_e_per_s .6 horizon_gain 3\n", hx0, hy0, hx1, hy1);
	float lamp_rgb[3] = { 2000 * EXPO * .9, 2000 * EXPO, 2000 * EXPO * .4 }; double lampx = .3 * W + .37, lampy = top[(int) (.3 * W)] + .05 * H + .21; if (!city) splat(base, lampx, lampy, lamp_rgb, 0); fprintf(truth, "lamp %.2f %.2f\n", lampx, lampy);
	int nhot = n / 5000; unsigned *hot = malloc(nhot * sizeof *hot), *list = malloc(nhot * sizeof *list); int nlist = 0; double *hotr = malloc(nhot * sizeof *hotr);
	for (int i = 0; i < nhot; i++) { unsigned k = (unsigned) (rnd() * n); hotr[i] = rnd() * 2.6; double rate = 5 * pow(10, hotr[i]); base[k] += rate * EXPO; hot[i] = k; if (i & 1) list[nlist++] = k; fprintf(truth, "hot %u %u %.1f %d\n", k % W, k / W, rate * EXPO * .688 * GAIN, i & 1); }
	/* stars over a cap that covers the field and its drift */
	double cap = 42 * M_PI / 180, frac = (1 - cos(cap)) / 2; nstars = (int) (5000 * pow(10, .5 * (9.5 - 6)) * frac); stars = malloc(nstars * sizeof *stars);
	snprintf(name, sizeof name, "%s-stars.txt", out); FILE *sf = fopen(name, "w");
	for (int i = 0; i < nstars; i++) { SimStar *s = &stars[i]; double z = 1 - rnd() * (1 - cos(cap)), ph = rnd() * 2 * M_PI, q = sqrt(1 - z * z); s->ray[0] = q * cos(ph); s->ray[1] = q * sin(ph); s->ray[2] = z;
		s->mag = 9.5 + 2 * log10(rnd() + 1e-12); if (s->mag < -1) s->mag = -1; planck(3000 * pow(4.0, rnd() * rnd() + .15 * rnd()) , &s->rg, &s->bg); s->flux = 1e4 * pow(10, -.4 * s->mag);
		double x, y; if (project(s->ray, 0, 0, &x, &y) && x > -20 && y > -20 && x < W + 20 && y < H + 20) fprintf(sf, "%.3f %.3f %.3f %.4f %.4f %d %d\n", x, y, s->mag, s->rg, s->bg, x >= 0 && y >= 0 && x < W && y < H ? !gmask[(size_t) (int) y * W + (int) x] : 0, i); }
	fclose(sf); snprintf(name, sizeof name, "%s-ground.pgm", out); FILE *gf = fopen(name, "wb"); fprintf(gf, "P5 %d %d 1\n", W, H); fwrite(gmask, 1, n, gf); fclose(gf);
	/* the engines */
	float lens[3][289]; for (int c = 0; c < 3; c++) for (int i = 0; i < 289; i++) lens[c][i] = 1 / vignette((i % 17) * (W - 1) / 16.0, (i / 17) * (H - 1) / 16.0);
	/* a dark calibration as the phone would make it: lens covered, 8 short frames and 8 of the astro exposure */
	PppDark dark = { 0 }; unsigned *dlist = NULL; int ndlist = 0;
	if (strstr(runs_s, "dark")) { PppDarkRun *dr = ppp_dark_begin(W, H); float *de = malloc(n * sizeof *de); uint16_t *draw = malloc(n * 2);
		for (int set = 0; set < 2; set++) { double t = set ? EXPO : .03; for (size_t k = 0; k < n; k++) { int x = k % W, y = k / W; de[k] = (.02 + 1.5 * exp(-hypot(W - x, H - y) / (.07 * W))) * t; } for (int i = 0; i < nhot; i++) de[hot[i]] += 5 * pow(10, hotr[i]) * t;
			for (int f = 0; f < 8; f++) { NoiseJob nj = { de, draw, (rng_s ^ (0xD1B54A32D192ED03ull * (set * 8 + f + 1))) | 1, 0, H }; noise_rows(&nj); ppp_dark_add(dr, draw, set, t, GAIN); } }
		int e = ppp_dark_end(dr, 20, &dark); free(de); free(draw); if (e) { fprintf(stderr, "dark calibration failed: %d\n", e); return 1; }
		dlist = malloc((dark.npix + 1) * sizeof *dlist); ndlist = ppp_dark_select(&dark, EXPO, GAIN, 20, sqrt(.64 + 1.68 * GAIN * GAIN) / sqrt(frames), 5, dlist, dark.npix);
		printf("dark calibration: %d defects, %d of them matter here; read noise %.2f, dark rate %.3f, glow in the corner %.2f\n", dark.npix, ndlist, dark.read_noise[1], dark.dark_rate, dark.glow[dark.gw * dark.gh - 1]); }
	enum { MAXR = 8 }; Astro *eng[MAXR]; char *rname[MAXR]; int nr = 0, single[MAXR] = { 0 }; char *rs = strdup(runs_s);
	for (char *t = strtok(rs, ","); t && nr < MAXR; t = strtok(NULL, ",")) { AstroOptions o = { 0 }; o.lens[0] = lens[0]; o.lens[1] = lens[1]; o.lens[2] = lens[2]; o.phase_pixels = 1; o.threads = getenv("THREADS") ? atoi(getenv("THREADS")) : 4;
		if (!strcmp(t, "plain")) o.flags |= ASTRO_PLAIN; if (!strcmp(t, "single")) single[nr] = 1; if (!strcmp(t, "nearest")) o.flags |= ASTRO_G_NEAREST; if (!strcmp(t, "norej")) o.flags |= ASTRO_NO_REJECT; if (!strcmp(t, "nohot")) o.flags |= ASTRO_NO_HOT;
		if (!strcmp(t, "nok1")) o.fit_k1 = -1; if (!strcmp(t, "list")) { o.defects = list; o.ndefects = nlist; } if (!strcmp(t, "allsky")) o.flags |= ASTRO_ALL_SKY; if (!strcmp(t, "dark")) { o.defects = dlist; o.ndefects = ndlist; o.glow = dark.glow; o.glow_w = dark.gw; o.glow_h = dark.gh; } if (!strcmp(t, "nograd")) o.gradient = -1;
		rname[nr] = t; eng[nr] = astro_new(W, H, &o); if (!eng[nr]) { fprintf(stderr, "no memory\n"); return 1; } nr++; }
	float *e = malloc(n * sizeof *e); uint16_t *raw = malloc(n * 2), *copy = malloc(n * 2);
	/* satellite: 40 px/s across the upper sky for 8 s; plane: 6 px/s, blinking */
	double sat_t0 = .3 * frames * dt, pl_t0 = .5 * frames * dt; fprintf(truth, "satellite %.1f %.1f %.1f %.1f from_s %.2f for_s 8\nplane %.1f %.1f %.1f %.1f from_s %.2f for_s 40\n", .2 * W, .15 * H, 34.6, 20.0, sat_t0, .7 * W, .1 * H, -5.2, 3.0, pl_t0);
	for (int fr = 0; fr < frames; fr++) {
		double t = fr * dt + EXPO / 2, R[9], ox = 0, oy = 0; axis_rot(t, R); if (bump >= 0 && fr >= bump) { ox = 9; oy = -6; }
		memcpy(e, base, n * sizeof *e);
		if (!city && !(cloud >= 0 && fr >= cloud && fr < cloud + 12)) for (int i = 0; i < nstars; i++) { const SimStar *s = &stars[i]; double r[3], x, y; for (int k = 0; k < 3; k++) r[k] = R[k * 3] * s->ray[0] + R[k * 3 + 1] * s->ray[1] + R[k * 3 + 2] * s->ray[2];
			if (!project(r, ox, oy, &x, &y) || x < -8 || y < -8 || x > W + 8 || y > H + 8) continue; float f = s->flux * EXPO, rgb[3] = { f * s->rg, f, f * s->bg }; splat(e, x, y, rgb, 1); }
		double ts = fr * dt - sat_t0; if (!city && ts >= 0 && ts < 8) for (double u = 0; u < EXPO; u += .25 / 40) { float f = 1e4 * pow(10, -.4 * -1.5) * .25 / 40, rgb[3] = { f * .6f, f, f * .7f }; splat(e, .2 * W + 34.6 * (ts + u), .15 * H + 20.0 * (ts + u), rgb, 1); }
		double tp = fr * dt - pl_t0; if (!city && tp >= 0 && tp < 40) for (double u = 0; u < EXPO; u += .25 / 6) { float f = 1e4 * pow(10, -.4 * 1.0) * .25 / 6 * (fr % 3 == 0 ? 5 : 1), rgb[3] = { f * .9f, f * .7f, f * .5f }; splat(e, .7 * W - 5.2 * (tp + u), .1 * H + 3.0 * (tp + u), rgb, 1); }
		enum { NT = 8 }; pthread_t th[NT]; NoiseJob nj[NT]; for (int k = 0; k < NT; k++) { nj[k] = (NoiseJob) { e, raw, (rng_s ^ (0x9E3779B97F4A7C15ull * (fr * NT + k + 1))) | 1, (H / NT * k) & ~1, k == NT - 1 ? H : (H / NT * (k + 1)) & ~1 }; pthread_create(&th[k], NULL, noise_rows, &nj[k]); } for (int k = 0; k < NT; k++) pthread_join(th[k], NULL);
		if (fr == 0 && getenv("DUMP")) { snprintf(name, sizeof name, "%s-frame0.raw", out); FILE *o = fopen(name, "wb"); fwrite(raw, 2, n, o); fclose(o); }
		for (int k = 0; k < nr; k++) { if (single[k] && fr) continue; memcpy(copy, raw, n * 2); astro_add(eng[k], copy, EXPO, GAIN); }
		if (fr % 20 == 0 || fr == frames - 1) for (int k = 0; k < nr; k++) { if (single[k]) continue; AstroStatus s; astro_status(eng[k], &s);
			printf("frame %3d %-8s aligned %3d stars %3d matched %3d rms %.2f px drift %5.1f px turn %.3f k1 %+.4f sky %.2f hot %d rejected %ld  %.0f ms (mean %.0f)\n", fr, rname[k], s.aligned, s.stars, s.matched, s.rms, s.drift, s.turn, s.k1, s.sky_part, s.hot, s.rejected, s.ms_last, s.ms_mean); fflush(stdout); }
	}
	uint8_t *rgb = malloc(n * 3); float *lin = getenv("NOLIN") ? NULL : malloc(n * 3 * sizeof *lin);
	for (int k = 0; k < nr; k++) {
		if (k == 0) { int pw = W / 8, ph = H / 8; uint8_t *pv = malloc(pw * ph * 3); astro_preview(eng[k], pv, pw, ph); snprintf(name, sizeof name, "%s-%s-preview.ppm", out, rname[k]); FILE *o = fopen(name, "wb"); fprintf(o, "P6 %d %d 255\n", pw, ph); fwrite(pv, 3, pw * ph, o); fclose(o); free(pv); }
		struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); if (astro_finish(eng[k], rgb, lin)) { fprintf(stderr, "%s: finish failed\n", rname[k]); continue; } clock_gettime(CLOCK_MONOTONIC, &b);
		printf("%s: finish %.0f ms\n", rname[k], (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6);
		snprintf(name, sizeof name, "%s-%s.ppm", out, rname[k]); FILE *o = fopen(name, "wb"); fprintf(o, "P6 %d %d 255\n", W, H); fwrite(rgb, 3, n, o); fclose(o);
		if (lin) { snprintf(name, sizeof name, "%s-%s.lin", out, rname[k]); o = fopen(name, "wb"); fwrite(lin, sizeof *lin, n * 3, o); fclose(o); }
		astro_free(eng[k]);
	}
	fclose(truth); return 0;
}
