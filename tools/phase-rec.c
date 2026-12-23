/* Samples of the phase pixels for work on the focus away from the phone: phase-rec OUT, on the phone. Records per frame: header
 * { float lens, us, gain, n, speed, seq }, then n of { u8 side, big-only, u16 x, y, p, t[27] }, brightness times 4 */
#define main unused_main
#include "../src/camera.c"
#undef main
int main(int argc, char **argv)
{
	enum { R = 12 }; static const guint8 site[8][3] = { {0,9,0},{0,25,0},{13,2,0},{13,18,0},{16,1,1},{16,17,1},{29,10,1},{29,26,1} };
	GError *e = NULL; FILE *f = fopen(argv[1], "wb"); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c || !f) { puts("no"); return 1; } g_usleep(3500000); puts(ppp_camera_describe(c));
	g_mutex_lock(&c->lock); const int at = c->fpos; const float ev = c->tus * c->tgain; g_mutex_unlock(&c->lock); static const int off[] = { 0, 60, -60, 0, 130, -110, 0 }; static const float less[] = { 1, 2.5f };
	static struct { guint8 side, big; guint16 v[2 + 1 + 27]; } o[8 * 54 * 41]; static guint8 *copy; if (!copy) copy = g_malloc((size_t) c->stride * c->h);
	for (int k = 0; k < 2; k++) for (guint j = 0; j < G_N_ELEMENTS(off); j++) {
		const float gain = MIN(16, ev * less[k] / 10000 > 16 ? 16 : ev * less[k] / 10000), us = MIN(ev * less[k] / gain, 33000); g_mutex_lock(&c->lock); ppp_lens(c, at + off[j]); c->fwait = 1 << 30; c->settle = 0; ppp_expose(c, us, gain); c->us = c->tus; c->gain = c->tgain; g_mutex_unlock(&c->lock);
		guint last = 0; for (int i = 0; i < 28; i++) {
			for (;;) { g_mutex_lock(&c->lock); c->settle = 10; if (c->seq != last && c->nheld) break; g_mutex_unlock(&c->lock); g_usleep(1000); } last = c->seq; Buf b = c->b[c->held[c->nheld - 1]]; float sp = c->speed; g_mutex_unlock(&c->lock); if (i < 8) continue;
			int n = 0, x0 = (c->w / 2 - 840) & ~31, y0 = (c->h / 2 - 640) & ~31; guint8 r[3][2 * (2 * R + 5)];
			for (int q = 0; q < 8; q++) for (int y = y0 + site[q][0]; y < y0 + 1280; y += 32) for (int x = x0 + site[q][1]; x < x0 + 1680; x += 32) {
				for (int l = 0; l < 3; l++) memcpy(r[l], b.map + (size_t) (y + l - 1) * c->stride + (size_t) (x - R - 2) * 2, sizeof r[l]);
#undef P
#define P(j, o) ((r[j][2 * ((o) + R + 2)] << 2 | r[j][2 * ((o) + R + 2) + 1] >> 6))
				o[n].side = site[q][2]; o[n].big = abs(x - c->w / 2) > 420 || abs(y - c->h / 2) > 320; o[n].v[0] = x; o[n].v[1] = y; o[n].v[2] = P(1, 0) * 4; for (int d = -R - 1; d <= R + 1; d++) o[n].v[3 + d + R + 1] = (d & 1) ? 2 * (P(0, d) + P(2, d)) : d ? 4 * P(1, d) : P(0, -1) + P(0, 1) + P(2, -1) + P(2, 1); n++; }
			float hd[6] = { at + off[j], c->tus, c->tgain, n, sp, last }; fwrite(hd, sizeof hd, 1, f); fwrite(o, sizeof *o, n, f);
		}
	}
	fclose(f); ppp_camera_free(c); return 0;
}
