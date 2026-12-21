/* Dark calibration, see darkcal.h. Nothing here keeps frames: two running sums, the row means of every frame and a thinned
 * copy of the previous frame for the noise. */
#include "darkcal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MAXF 64
#define THIN 5                  /* every fifth sample each way goes into the frame-to-frame noise */
#define GLOW 64

struct PppDarkRun {
	int w, h, n[2]; double seconds[2], gain;
	float *sum[2];
	float *rows[2][MAXF];       /* mean of every row of every frame */
	uint16_t *prev; int prev_set; double d2[2]; long nd[2];
};

PppDarkRun *ppp_dark_begin(int w, int h)
{
	PppDarkRun *r = calloc(1, sizeof *r); if (!r) return NULL; r->w = w; r->h = h; r->prev_set = -1;
	r->sum[0] = calloc((size_t) w * h, sizeof(float)); r->sum[1] = calloc((size_t) w * h, sizeof(float)); r->prev = malloc((size_t) (w / THIN + 1) * (h / THIN + 1) * 2);
	if (!r->sum[0] || !r->sum[1] || !r->prev) { free(r->sum[0]); free(r->sum[1]); free(r->prev); free(r); return NULL; }
	return r;
}

void ppp_dark_add(PppDarkRun *r, const uint16_t *raw, int set, double seconds, double gain)
{
	if (set < 0 || set > 1 || r->n[set] >= MAXF) return; const int w = r->w, h = r->h; float *rm = malloc(h * sizeof *rm), *s = r->sum[set];
	for (int y = 0; y < h; y++) { const uint16_t *p = raw + (size_t) y * w; float *q = s + (size_t) y * w; unsigned t = 0; for (int x = 0; x < w; x++) { q[x] += p[x]; t += p[x]; } rm[y] = (float) t / w; }
	/* noise from the difference to the frame before, which takes out everything that repeats */
	size_t k = 0; double d2 = 0; long nd = 0;
	for (int y = 0; y < h; y += THIN) for (int x = 0; x < w; x += THIN, k++) { int v = raw[(size_t) y * w + x]; if (r->prev_set == set) { int d = v - r->prev[k]; if (abs(d) < 200) { d2 += d * d; nd++; } } r->prev[k] = v; }
	r->d2[set] += d2; r->nd[set] += nd; r->prev_set = set; r->rows[set][r->n[set]++] = rm; r->seconds[set] = seconds; r->gain = gain;
}

static int cmp_f(const void *a, const void *b) { float d = *(const float *) a - *(const float *) b; return d > 0 ? 1 : d < 0 ? -1 : 0; }
static int cmp_pix(const void *a, const void *b) { uint32_t x = ((const PppDarkPixel *) a)->pos, y = ((const PppDarkPixel *) b)->pos; return x > y ? 1 : x < y ? -1 : 0; }
/* a sample against the middle two of the four nearest of its colour */
static inline float rest(const float *p, int w) { float a = p[-2], b = p[2], c = p[-2 * w], d = p[2 * w]; return p[0] - (a + b + c + d - MIN(MIN(a, b), MIN(c, d)) - MAX(MAX(a, b), MAX(c, d))) * .5f; }
static float spread(const float *m, int w, int h)
{ /* sd of `rest` over ordinary pixels, from the middle half of a sample */
	enum { NS = 60000 }; float *q = malloc(NS * sizeof *q); for (int i = 0; i < NS; i++) { size_t k = (size_t) (2 + i * 7919ull % (h - 4)) * w + 2 + i * 104729ull % (w - 4); q[i] = rest(m + k, w); }
	qsort(q, NS, sizeof *q, cmp_f); float sd = (q[NS * 3 / 4] - q[NS / 4]) / 1.349f; free(q); return sd;
}
/* rms of the part of a line profile that changes from one line to the next of its parity, less what noise alone gives */
static float pattern(const float *p, int n, float noise_var)
{
	double s = 0; int c = 0; for (int i = 4; i < n - 4; i++) { float d = p[i] - (p[i - 2] + p[i + 2]) * .5f; s += d * d; c++; }
	double v = s / c / 1.5 - noise_var; return v > 0 ? sqrt(v) : 0;
}

int ppp_dark_end(PppDarkRun *r, float temp, PppDark *d)
{
	const int w = r->w, h = r->h; int ret = 0; memset(d, 0, sizeof *d); d->w = w; d->h = h; d->temp = temp; d->gain = r->gain; d->seconds[0] = r->seconds[0]; d->seconds[1] = r->seconds[1];
	if (r->n[0] < 4 || r->n[1] < 4 || r->seconds[1] <= r->seconds[0] * 1.5) { ret = 2; goto out; }
	float *m[2] = { r->sum[0], r->sum[1] }; size_t n = (size_t) w * h;
	for (int s = 0; s < 2; s++) { float inv = 1.f / r->n[s]; for (size_t i = 0; i < n; i++) m[s][i] *= inv; d->read_noise[s] = r->nd[s] ? sqrt(r->d2[s] / r->nd[s] / 2) : 0; }
	/* black per colour site: the median of a sample, which no defect moves */
	double level[2][4];
	for (int s = 0; s < 2; s++) for (int c = 0; c < 4; c++) { enum { NS = 40000 }; float *q = malloc(NS * sizeof *q); for (int i = 0; i < NS; i++) { int y = (int) (i * 7919ull % (h / 2)) * 2 + (c >> 1), x = (int) (i * 104729ull % (w / 2)) * 2 + (c & 1); q[i] = m[s][(size_t) y * w + x]; }
		qsort(q, NS, sizeof *q, cmp_f); level[s][c] = q[NS / 2]; free(q); if (!s) d->black[c] = level[s][c]; }
	const double g = r->gain, dt = r->seconds[1] - r->seconds[0];
	d->dark_rate = 0; for (int c = 0; c < 4; c++) d->dark_rate += (level[1][c] - level[0][c]) / (g * dt) / 4; d->light = (level[1][0] + level[1][1] + level[1][2] + level[1][3] - d->black[0] - d->black[1] - d->black[2] - d->black[3]) / 4;
	/* A covered sensor at the long exposure gains little: the dark current of this class of sensor stays far below 2 units
	 * a gain-second at any temperature a phone reaches. More is light getting in. */
	if (d->light > 3 * g * r->seconds[1] + 2) { ret = 1; goto out; }
	/* defects: far from the neighbours of their colour in either set */
	float sd[2] = { spread(m[0], w, h), spread(m[1], w, h) }; int cap = 4096; d->pix = malloc(cap * sizeof *d->pix);
	for (int y = 2; y < h - 2; y++) for (int x = 2; x < w - 2; x++) { size_t k = (size_t) y * w + x; float a = rest(m[0] + k, w), b = rest(m[1] + k, w); if (fabsf(a) < 6 * sd[0] && fabsf(b) < 6 * sd[1]) continue;
		if (d->npix == cap) { cap *= 2; d->pix = realloc(d->pix, cap * sizeof *d->pix); }
		float rate = (b - a) / (g * dt); d->pix[d->npix++] = (PppDarkPixel) { (uint32_t) k, a / g - rate * r->seconds[0], rate }; }
	/* rows and columns: the pattern that stays, and what a row does from frame to frame */
	{ float *row = calloc(h, sizeof *row), *col = calloc(w, sizeof *col); const float *q = m[1];
	  for (int y = 0; y < h; y++) { double s = 0; for (int x = 0; x < w; x++) { float v = q[(size_t) y * w + x] - level[1][(y & 1) * 2 + (x & 1)]; v = v > 20 ? 20 : v < -20 ? -20 : v; s += v; col[x] += v / h; } row[y] = s / w; }
	  float rn = d->read_noise[1]; d->row_fixed = pattern(row, h, rn * rn / r->n[1] / w); d->col_fixed = pattern(col, w, rn * rn / r->n[1] / h);
	  double s = 0; int c = 0; for (int y = 0; y < h; y++) { double mean = 0; for (int f = 0; f < r->n[1]; f++) mean += r->rows[1][f][y]; mean /= r->n[1]; for (int f = 0; f < r->n[1]; f++) { double e = r->rows[1][f][y] - mean; s += e * e; c++; } }
	  double v = s / c * r->n[1] / (r->n[1] - 1) - rn * rn / w; d->row_temporal = v > 0 ? sqrt(v) : 0; free(row); free(col); }
	/* smooth dark signal in cells: the median of the growth from the short to the long set */
	d->gw = (w + GLOW - 1) / GLOW; d->gh = (h + GLOW - 1) / GLOW; d->glow = malloc((size_t) d->gw * d->gh * sizeof(float)); float *q = malloc(GLOW * GLOW / 4 * sizeof *q);
	for (int cy = 0; cy < d->gh; cy++) for (int cx = 0; cx < d->gw; cx++) { int c = 0; for (int y = cy * GLOW; y < MIN((cy + 1) * GLOW, h); y += 2) for (int x = cx * GLOW + (y / 2 & 1); x < MIN((cx + 1) * GLOW, w); x += 2) { size_t k = (size_t) y * w + x; int s = (y & 1) * 2 + (x & 1); q[c++] = (m[1][k] - level[1][s]) - (m[0][k] - level[0][s]); }
		qsort(q, c, sizeof *q, cmp_f); d->glow[cy * d->gw + cx] = c ? q[c / 2] / (g * dt) + d->dark_rate : 0; }
	free(q);
	/* The glow is smooth and each cell's median is not: taken off a picture as it is, the map would print its own noise on it
	 * as blotches. 1 4 6 4 1 both ways, three times, leaves a seventh of that noise and a glow that is 150 px wider. */
	{ const int gw = d->gw, gh = d->gh; float *t = malloc((size_t) gw * gh * sizeof *t); static const float K[5] = { 1 / 16.f, 4 / 16.f, 6 / 16.f, 4 / 16.f, 1 / 16.f };
	  for (int pass = 0; pass < 3; pass++) {
		for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) { float v = 0; for (int k = -2; k <= 2; k++) { int xx = x + k; xx = xx < 0 ? 0 : xx >= gw ? gw - 1 : xx; v += K[k + 2] * d->glow[y * gw + xx]; } t[y * gw + x] = v; }
		for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) { float v = 0; for (int k = -2; k <= 2; k++) { int yy = y + k; yy = yy < 0 ? 0 : yy >= gh ? gh - 1 : yy; v += K[k + 2] * t[yy * gw + x]; } d->glow[y * gw + x] = v; } }
	  free(t); }
	qsort(d->pix, d->npix, sizeof *d->pix, cmp_pix);
out:
	for (int s = 0; s < 2; s++) { free(r->sum[s]); for (int i = 0; i < r->n[s]; i++) free(r->rows[s][i]); } free(r->prev); free(r); return ret;
}

void ppp_dark_free(PppDark *d) { free(d->pix); free(d->glow); d->pix = NULL; d->glow = NULL; d->npix = 0; }

int ppp_dark_select(const PppDark *d, double seconds, double gain, float temp, float sigma, float k, unsigned *list, int max)
{
	int n = 0; float warm = powf(2, (temp - d->temp) / 6.5f), lim = k * sigma;
	for (int i = 0; i < d->npix && n < max; i++) { const PppDarkPixel *p = &d->pix[i]; if (fabsf((float) gain * (p->offset + p->rate * warm * (float) seconds)) > lim) list[n++] = p->pos; }
	return n;
}

static const char MAGIC[8] = "PPPDARK1";
int ppp_dark_save(const PppDark *d, const char *path)
{
	FILE *f = fopen(path, "wb"); if (!f) return -1; PppDark h = *d; h.pix = NULL; h.glow = NULL;
	int ok = fwrite(MAGIC, 8, 1, f) == 1 && fwrite(&h, sizeof h, 1, f) == 1 && (!d->npix || fwrite(d->pix, sizeof *d->pix, d->npix, f) == (size_t) d->npix) && fwrite(d->glow, sizeof(float), (size_t) d->gw * d->gh, f) == (size_t) d->gw * d->gh;
	return fclose(f) || !ok ? -1 : 0;
}
int ppp_dark_load(PppDark *d, const char *path)
{
	FILE *f = fopen(path, "rb"); if (!f) return -1; char m[8]; memset(d, 0, sizeof *d);
	if (fread(m, 8, 1, f) != 1 || memcmp(m, MAGIC, 8) || fread(d, sizeof *d, 1, f) != 1 || d->npix < 0 || d->npix > 50000000 || d->gw <= 0 || d->gh <= 0 || d->gw * d->gh > 1 << 20) { fclose(f); memset(d, 0, sizeof *d); return -1; }
	d->pix = malloc((d->npix + 1) * sizeof *d->pix); d->glow = malloc((size_t) d->gw * d->gh * sizeof(float));
	int ok = d->pix && d->glow && (!d->npix || fread(d->pix, sizeof *d->pix, d->npix, f) == (size_t) d->npix) && fread(d->glow, sizeof(float), (size_t) d->gw * d->gh, f) == (size_t) d->gw * d->gh; fclose(f);
	if (!ok) { free(d->pix); free(d->glow); memset(d, 0, sizeof *d); return -1; } return 0;
}
