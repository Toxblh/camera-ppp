/* Offline test: develop GAIN OUT.ppm frame.raw... */
#include "../src/process.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef ENGINE
#define ENGINE ppp_rear   /* -DENGINE=ppp_front for the front camera */
#endif
#define PPP_W ENGINE.w
#define PPP_H ENGINE.h
#define PPP_OUT_W ENGINE.out_w
#define PPP_OUT_H ENGINE.out_h
int main(int c, char **v)
{
	if (c < 4) return 1; int n = c - 3; uint8_t *f[32]; int ten = getenv("TEN") != 0; size_t z = (size_t) PPP_W * PPP_H * (1 + ten); /* TEN=1: one file of 16-bit frames (tools/record.c), then the numbers of the frames */
	if (ten) { FILE *h = fopen(v[3], "rb"); n--; for (int i = 0; i < n; i++) { f[i] = malloc(z); fseeko(h, (off_t) z * atoi(v[i + 4]), SEEK_SET); if (fread(f[i], 1, z, h) != z) return 1;
#ifndef BITS
		for (size_t k = 0; k < z / 2; k++) f[i][k] = ((uint16_t *) f[i])[k] >> 2;
#endif
	} fclose(h); }
	else for (int i = 0; i < n; i++) { f[i] = malloc(z); FILE *h = fopen(v[i + 3], "rb"); if (!h || fread(f[i], 1, z, h) != z) { perror(v[i + 3]); return 1; } fclose(h); }
	uint8_t *rgb = malloc((size_t) PPP_OUT_W * PPP_OUT_H * 3); PppShot s = { atof(v[1]), 0, 0, 0, getenv("SUPERRES") ? 2 : 0 };
#ifdef BITS
	s.bits = ten ? 10 : 8;
#endif
	 if (getenv("BLACK10")) s.black10 = atof(getenv("BLACK10")); if (getenv("LAMP")) sscanf(getenv("LAMP"), "%lf:%lf", &s.wb_r, &s.wb_b); /* frames of tools/deep.c */
	 PppReport r; s.plain = getenv("PLAIN") != 0; ENGINE.plain(s.plain); /* PLAIN=1: front sensor's pixel filter off */
 if (getenv("SHORTS")) { float l, g; if (sscanf(getenv("SHORTS"), "%d:%f:%f", &s.shorts, &l, &g) == 3) { s.less = l; s.short_gain = g; } } /* SHORTS=COUNT:LESS:GAIN: the last frames had LESS times less light */
 if (getenv("EV")) ENGINE.scene(s.gain, atof(getenv("EV"))); /* EV: time x gain, us */ if (ENGINE.develop(f, n, &s, rgb, &r)) return 1;
	if (r.specks) printf("%d specks, ", r.specks); printf("used %d/%d ref %d shake %.1f px light %.3f %.3f | align %.0f merge %.0f finish %.0f total %.0f ms\n", r.used, n, r.reference, r.shake, r.wb_r, r.wb_b, r.ms_align, r.ms_merge, r.ms_finish, r.ms_total);
	if (s.shorts) printf("from the short frames: %.3f %%\n", r.burnt * 100);
	if (getenv("MAP") && r.gain) { FILE *g = fopen(getenv("MAP"), "wb"); fprintf(g, "P5 %d %d 255\n", r.gain_w, r.gain_h); fwrite(r.gain, r.gain_w, r.gain_h, g); fclose(g); printf("gain map up to %.2f stops\n", r.gain_max); } /* MAP=file.pgm: the HDR gain map */
	FILE *o = fopen(v[2], "wb"); fprintf(o, "P6 %d %d 255\n", PPP_OUT_W, PPP_OUT_H); fwrite(rgb, 3, (size_t) PPP_OUT_W * PPP_OUT_H, o); fclose(o); return 0;
}
