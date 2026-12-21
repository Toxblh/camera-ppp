/* Black level of every colour site at every gain, without covering the lens: the shortest exposure there is, and three times it,
 * so that what little light there is can be taken out. 10-bit units. black [front|rear [fine]] */
#include "../src/camera-private.h"
static void level(PppCamera *c, int lines, float gain, double m[4])
{
	enum { N = 6 }; if (gain > 0) { g_mutex_lock(&c->lock); ppp_expose(c, 10000, gain); ppp_set_ctrl(c->sfd, V4L2_CID_EXPOSURE, lines); c->settle = 1 << 30; g_mutex_unlock(&c->lock); g_usleep(500000); }
	for (int i = 0; i < 4; i++) m[i] = 0; guint last = 0; long n = 0; static guint16 r[4224];
	for (int k = 0; k < N; k++) {
		for (;;) { g_mutex_lock(&c->lock); if (c->nheld && c->seq != last) break; g_mutex_unlock(&c->lock); g_usleep(3000); } last = c->seq; const guint8 *p = c->b[c->held[c->nheld - 1]].map;
		for (int y = 200; y < c->h - 200; y += 34) for (int j = 0; j < 2; j++) { memcpy(r, p + (size_t) (y + j) * c->stride, c->w * 2); for (int x = 200; x < c->w - 200; x += 2) for (int i = 0; i < 2; i++) { int v = (r[x + i] & 255) << 2 | r[x + i] >> 14; m[2 * j + i] += MIN(v, 300); } if (!j) n += (c->w - 400) / 2; }
		g_mutex_unlock(&c->lock);
	}
	for (int i = 0; i < 4; i++) m[i] /= n;
}
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(argc > 1 && !strcmp(argv[1], "front"), FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(2500000); puts(ppp_camera_describe(c)); printf("site order as in memory; the engine subtracts %.1f\n", c->m->eng->black10);
	if (argc > 2 && !strcmp(argv[2], "time")) { /* how it settles after a change of gain */
		static const float to[] = { 1, 16, 1, 16, 8, 16, 4, 14.2f }; for (int k = 0; k < 8; k++) { double a[4]; gint64 t0 = g_get_monotonic_time(); level(c, 4, to[k], a); printf("gain %.1f:", to[k]); for (int i = 0; i < 7; i++) { printf("  %.1fs %.2f %.2f %.2f %.2f", (g_get_monotonic_time() - t0) / 1e6, a[0], a[1], a[2], a[3]); g_usleep(500000); level(c, 0, -1, a); } puts(""); }
		ppp_camera_free(c); return 0; }
	for (float g = argc > 2 ? 2.8284f : PPP_LEAST_GAIN(c); g <= 16.01f; g *= argc > 2 ? 1.18921f : 2) { double a[4], b[4]; level(c, 4, g, a); level(c, 12, g, b); printf("gain %5.2f: black", g); for (int i = 0; i < 4; i++) printf(" %6.2f", a[i] - (b[i] - a[i]) / 2); printf("   light in 4 lines"); for (int i = 0; i < 4; i++) printf(" %.2f", (b[i] - a[i]) / 2); puts(""); }
	ppp_camera_free(c); return 0;
}
