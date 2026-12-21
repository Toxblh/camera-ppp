/* Keep the rear camera streaming to look at the driver meanwhile, and once a second say what the two bytes of a RAW pixel hold. hold SECONDS raw|isp */
#include "../src/camera-private.h"
int main(int argc, char **argv)
{
	GError *e = NULL; g_setenv("PPP_ISP_FULL", "1", TRUE); setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(FALSE, !strcmp(argv[2], "isp"), &e); if (!c) { puts(e->message); return 1; }
	for (int s = 0; s < atoi(argv[1]); s++) {
		g_usleep(1000000); if (c->video) continue; g_mutex_lock(&c->lock); guint lo[256] = { 0 }, hi[256] = { 0 }; if (c->nheld) { const guint8 *p = c->b[c->held[c->nheld - 1]].map; guint8 row[8416]; for (int y = 0; y < c->h; y += 16) { memcpy(row, p + (size_t) y * c->stride, sizeof row); for (int x = 0; x < 8416; x += 2) lo[row[x]]++, hi[row[x + 1]]++; } } g_mutex_unlock(&c->lock);
		int nl = 0, nh = 0, a = 0, b = 0; for (int i = 0; i < 256; i++) { nl += lo[i] > 0; nh += hi[i] > 0; if (lo[i] > lo[a]) a = i; if (hi[i] > hi[b]) b = i; } printf("%d: byte0 %d values, top %d (%u); byte1 %d values, top 0x%02x (%u)\n", s, nl, a, lo[a], nh, b, hi[b]);
	}
	puts(ppp_camera_describe(c)); ppp_camera_free(c); return 0;
}
