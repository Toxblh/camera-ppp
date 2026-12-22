/* Does the front sensor's black level hold still? Means of every colour site (10-bit units) of every frame while the exposure is
 * changed by a hair, far less light than a step. level US GAIN EVERY COUNT [US2]: EVERY frames, then US2 (one line more if not given), and back, COUNT times.
 * The last column is how much whole rows of a site differ from each other: hum, for one that of the screen's dimming.
 * CODE=ANALOGUE:DIGITAL sets the driver's gains (128 and 256 are one) */
#include "../src/camera-private.h"
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(TRUE, FALSE, &e); if (!c || argc < 5) { puts(e ? e->message : "level US GAIN EVERY COUNT [US2]"); return 1; } g_usleep(3000000);
	const float us = atof(argv[1]), gain = atof(argv[2]), us2 = argc > 5 ? atof(argv[5]) : us + c->line_us; const int every = atoi(argv[3]), count = atoi(argv[4]); guint last = 0; static guint16 r[4224];
	for (int k = 0; k < count; k++) {
		g_mutex_lock(&c->lock); ppp_expose(c, k & 1 ? us2 : us, gain); if (g_getenv("CODE")) { int a = 0, d = 0; sscanf(g_getenv("CODE"), "%d:%d", &a, &d); ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, d); ppp_set_ctrl(c->sfd, V4L2_CID_ANALOGUE_GAIN, a); } c->settle = 1 << 30; const float U = c->tus; g_mutex_unlock(&c->lock);
		for (int f = 0; f < every; f++) {
			for (;;) { g_mutex_lock(&c->lock); if (c->nheld && c->seq != last) break; g_mutex_unlock(&c->lock); g_usleep(1000); } last = c->seq; const guint8 *p = c->b[c->held[c->nheld - 1]].map; double m[4] = { 0 }, z[4] = { 0 }, hum = 0; long n = 0; int lines = 0;
			for (int y = 100; y < c->h - 100; y += 26) for (int j = 0; j < 2; j++) { double t[2] = { 0 }; memcpy(r, p + (size_t) (y + j) * c->stride, c->w * 2); for (int x = 100; x < c->w - 100; x += 2) for (int i = 0; i < 2; i++) { int v = (r[x + i] & 255) << 2 | r[x + i] >> 14; t[i] += MIN(v, 300); } for (int i = 0; i < 2; i++) { m[2 * j + i] += t[i]; t[i] /= (c->w - 200) / 2; z[2 * j + i] += t[i] * t[i]; } lines += !j; if (!j) n += (c->w - 200) / 2; }
			g_mutex_unlock(&c->lock); for (int i = 0; i < 4; i++) hum += z[i] / lines - m[i] / n * m[i] / n; printf("%d %d %u %.0f %.3f %.3f %.3f %.3f  %.2f\n", k, f, last, U, m[0] / n, m[1] / n, m[2] / n, m[3] / n, sqrt(hum / 4));
		}
	}
	ppp_camera_free(c); return 0;
}
