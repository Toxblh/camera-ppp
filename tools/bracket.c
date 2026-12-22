/* Bursts of several exposures of one scene, for work on the computer. bracket DIR US:GAIN:COUNT ... (FRONT=1: front camera); first come two frames as the viewfinder has them (black level settled).
 * all.raw: 16-bit little endian, 10 bits used, full size; all.txt: one line a frame */
#include "../src/camera-private.h"
int main(int argc, char **argv)
{
	GError *e = NULL; const gboolean front = g_getenv("FRONT") != NULL; PppCamera *c = ppp_camera_new(front, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(4000000); puts(ppp_camera_describe(c)); const size_t n = (size_t) c->w * c->h;
	g_autofree char *p = g_strdup_printf("%s/all.raw", argv[1]), *q = g_strdup_printf("%s/all.txt", argv[1]); FILE *o = fopen(p, "wb"), *t = fopen(q, "w"); guint16 *f[64]; int nf = 0; guint last = 0;
	g_mutex_lock(&c->lock); c->fwait = 1 << 30; /* the lens stays */ g_mutex_unlock(&c->lock);
	for (int a = 1; a < argc; a++) {
		float us = 0, gain = 0; int count = 2; if (a > 1) sscanf(argv[a], "%f:%f:%d", &us, &gain, &count);
		g_mutex_lock(&c->lock); if (a > 1) ppp_expose(c, us, gain); const float U = c->tus, G = c->tgain; const int skip = a > 1 ? 6 : 0; guint from = c->seq + skip; c->settle = 1 << 30; g_mutex_unlock(&c->lock);
		for (int k = 0; k < count && nf < 64;) { g_mutex_lock(&c->lock); if (c->seq <= from || c->seq == last || !c->nheld) { g_mutex_unlock(&c->lock); g_usleep(2000); continue; } last = c->seq; const guint8 *m = c->b[c->held[c->nheld - 1]].map; f[nf] = g_malloc(n * 2); for (int y = 0; y < c->h; y++) memcpy(f[nf] + (size_t) y * c->w, m + (size_t) y * c->stride, c->w * 2); fprintf(t, "%d seq %u us %.0f gain %.4f\n", nf, last, U, G); g_mutex_unlock(&c->lock); nf++; k++; }
	}
	ppp_camera_free(c); fclose(t); for (int i = 0; i < nf; i++) { for (size_t k = 0; k < n; k++) f[i][k] = (f[i][k] & 255) << 2 | f[i][k] >> 14; fwrite(f[i], 2, n, o); g_free(f[i]); } fclose(o); printf("%d frames\n", nf); return 0;
}
