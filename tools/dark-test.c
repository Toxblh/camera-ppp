/* Dark calibration against a made-up sensor with a known truth: dark-test [W H]
 * Hot pixels with rates from 0.3 to 300 units a gain-second, pixels with a fixed offset, a row and a column pattern,
 * rows that move from frame to frame, amplifier glow in a corner, read noise as in the noise model. */
#include "../src/darkcal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t s = 0x9E3779B97F4A7C15ull;
static double rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (s >> 11) * (1.0 / 9007199254740992.0); }
static double gauss(void) { return sqrt(-2 * log(rnd() + 1e-300)) * cos(6.283185307 * rnd()); }
int main(int c, char **v)
{
	int W = c > 2 ? atoi(v[1]) : 4208, H = c > 2 ? atoi(v[2]) : 3120; size_t n = (size_t) W * H; const double gain = 2, T[2] = { .03, .717 }, RN = sqrt(.64 + 1.68 * gain * gain), ROWF = .30, COLF = .20, ROWT = .25, DARK = .05;
	float *rate = calloc(n, sizeof *rate), *off = calloc(n, sizeof *off), *rowf = malloc(H * sizeof *rowf), *colf = malloc(W * sizeof *colf); uint16_t *raw = malloc(n * 2);
	int nhot = n / 4000, noff = n / 40000; for (int i = 0; i < nhot; i++) rate[(size_t) (rnd() * n)] = .3 * pow(10, rnd() * 3); for (int i = 0; i < noff; i++) off[(size_t) (rnd() * n)] = (rnd() < .5 ? -1 : 1) * (2 + rnd() * 10);
	for (int y = 0; y < H; y++) rowf[y] = ROWF * gauss(); for (int x = 0; x < W; x++) colf[x] = COLF * gauss();
	PppDarkRun *r = ppp_dark_begin(W, H);
	for (int set = 0; set < 2; set++) for (int f = 0; f < 12; f++) {
		for (int y = 0; y < H; y++) { double rt = ROWT * gauss(); for (int x = 0; x < W; x++) { size_t k = (size_t) y * W + x; double glow = 1.5 * exp(-hypot(W - x, H - y) / (.07 * W));
			double e = 64.4 + rowf[y] + colf[x] + rt + gain * (off[k] + (DARK + glow + rate[k]) * T[set]) + RN * gauss(); raw[k] = e < 0 ? 0 : e > 1023 ? 1023 : (uint16_t) (e + .5); } }
		ppp_dark_add(r, raw, set, T[set], gain);
	}
	PppDark d; int e = ppp_dark_end(r, 30, &d); if (e) { printf("failed: %d (light %.2f)\n", e, d.light); return 1; }
	printf("black %.2f %.2f %.2f %.2f (truth 64.4 + %.3f)   read noise %.2f %.2f (truth %.2f)\n", d.black[0], d.black[1], d.black[2], d.black[3], gain * DARK * T[0], d.read_noise[0], d.read_noise[1], RN);
	printf("dark rate %.3f (truth %.3f + glow)   fixed pattern rows %.3f (truth %.2f) columns %.3f (truth %.2f)   rows from frame to frame %.3f (truth %.2f)\n", d.dark_rate, DARK, d.row_fixed, ROWF, d.col_fixed, COLF, d.row_temporal, ROWT);
	printf("glow: corner cell %.2f, centre cell %.3f (truth about %.2f and %.3f)\n", d.glow[d.gw * d.gh - 1], d.glow[d.gw * (d.gh / 2) + d.gw / 2], DARK + 1.5 * exp(-45 / (.07 * W)), DARK);
	/* how many of the hot pixels are found, by rate; how well the rate is measured; how many found are not defects */
	char *found = calloc(n, 1); for (int i = 0; i < d.npix; i++) found[d.pix[i].pos] = 1; int wrong = 0; for (int i = 0; i < d.npix; i++) if (!rate[d.pix[i].pos] && !off[d.pix[i].pos]) wrong++;
	for (double lo = .3; lo < 299; lo *= 3.1623) { int all = 0, hit = 0; double err = 0; for (size_t k = 0; k < n; k++) if (rate[k] >= lo && rate[k] < lo * 3.1623 && k / W > 1 && k / W < (size_t) H - 2 && k % W > 1 && k % W < (size_t) W - 2) { all++; hit += found[k]; }
		for (int i = 0; i < d.npix; i++) { float t = rate[d.pix[i].pos]; if (t >= lo && t < lo * 3.1623 && t * gain * T[1] < 900) err += fabs(d.pix[i].rate / t - 1); }
		printf("rate %6.1f..%6.1f: found %d of %d, rate error %.0f %%   (excess in an astro frame %.0f..%.0f units, noise of one frame %.1f)\n", lo, lo * 3.1623, hit, all, hit ? 100 * err / hit : 0, lo * gain * T[1], lo * 3.1623 * gain * T[1], RN); }
	int oa = 0, oh = 0; for (size_t k = 0; k < n; k++) if (off[k]) { oa++; oh += found[k]; } printf("offset pixels: found %d of %d; found without cause: %d of %d\n", oh, oa, wrong, d.npix);
	unsigned *list = malloc(d.npix * sizeof *list + 4);
	printf("defects that matter (5 sigma): one astro frame .717 s gain 2: %d;  335 astro frames: %d;  the same 20 degrees warmer: %d;  a daylight frame 1 ms gain .25: %d\n", ppp_dark_select(&d, .717, 2, 30, RN, 5, list, d.npix), ppp_dark_select(&d, .717, 2, 30, RN / sqrt(335), 5, list, d.npix), ppp_dark_select(&d, .717, 2, 50, RN / sqrt(335), 5, list, d.npix), ppp_dark_select(&d, .001, .25, 30, sqrt(.64 + 1.68 / 16), 5, list, d.npix));
	if (ppp_dark_save(&d, "/tmp/dark-test.bin") == 0) { PppDark q; if (ppp_dark_load(&q, "/tmp/dark-test.bin") == 0) { printf("saved and loaded: %d pixels, %dx%d glow cells\n", q.npix, q.gw, q.gh); ppp_dark_free(&q); } remove("/tmp/dark-test.bin"); }
	return 0;
}
