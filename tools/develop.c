/* Offline test: develop GAIN OUT.ppm frame.raw... */
#include "../src/process.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef ENGINE
#define ENGINE ppp_rear   /* -DENGINE=ppp_front with src/process-front.c for the front camera */
#endif
#define PPP_W ENGINE.w
#define PPP_H ENGINE.h
#define PPP_OUT_W ENGINE.out_w
#define PPP_OUT_H ENGINE.out_h
int main(int c, char **v)
{
	if (c < 4) return 1; int n = c - 3; uint8_t *f[32]; size_t z = (size_t) PPP_W * PPP_H;
	for (int i = 0; i < n; i++) { f[i] = malloc(z); FILE *h = fopen(v[i + 3], "rb"); if (!h || fread(f[i], 1, z, h) != z) { perror(v[i + 3]); return 1; } fclose(h); }
	uint8_t *rgb = malloc((size_t) PPP_OUT_W * PPP_OUT_H * 3); PppShot s = { atof(v[1]), 0, 0, 0, getenv("SUPERRES") ? 2 : 0 }; PppReport r; if (ENGINE.develop(f, n, &s, rgb, &r)) return 1;
	printf("used %d/%d ref %d shake %.1f px light %.3f %.3f | align %.0f merge %.0f finish %.0f total %.0f ms\n", r.used, n, r.reference, r.shake, r.wb_r, r.wb_b, r.ms_align, r.ms_merge, r.ms_finish, r.ms_total);
	FILE *o = fopen(v[2], "wb"); fprintf(o, "P6 %d %d 255\n", PPP_OUT_W, PPP_OUT_H); fwrite(rgb, 3, (size_t) PPP_OUT_W * PPP_OUT_H, o); fclose(o); return 0;
}
