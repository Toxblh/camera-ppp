/* How far the phase signal may be trusted: phase-noise, on the phone, at rest. The lens stands still, the light is split between
 * time and gain in several ways; prints for each how the measured shift scatters by how sure it was, frame by frame */
#define main unused_main
#include "../src/camera.c"
#undef main
int main(void)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3500000); puts(ppp_camera_describe(c));
	g_mutex_lock(&c->lock); const int at = c->fpos; const float ev = c->tus * c->tgain; g_mutex_unlock(&c->lock); static const int off[] = { 0, 40, -40, 100, -60 }; static const float gains[] = { 4, 8, 16, 16, 16 }, less[] = { 1, 1, 1, .5f, .25f };
	for (int k = 0; k < 5; k++) for (int j = 0; j < 5; j++) {
		g_mutex_lock(&c->lock); ppp_lens(c, at + off[j]); c->fwait = 1 << 30; ppp_expose(c, MIN(ev * less[k] / gains[k], 33000), gains[k]); g_mutex_unlock(&c->lock); g_usleep(450000);
		guint last = 0; int n[5] = { 0 }; double s1[5] = { 0 }, s2[5] = { 0 };
		for (int i = 0; i < 45; i++) {
			for (;;) { g_mutex_lock(&c->lock); c->settle = 10; if (c->seq != last && c->nheld) break; g_mutex_unlock(&c->lock); g_usleep(1000); } last = c->seq; Buf b = c->b[c->held[c->nheld - 1]]; g_mutex_unlock(&c->lock);
			g_mutex_lock(&c->lock); memset(c->phases, 0, sizeof c->phases); phase(c, &b); g_mutex_unlock(&c->lock); const float s = c->ph.shift, q = c->ph.sure; int z = q < 2 ? 0 : q < 3 ? 1 : q < 4 ? 2 : q < 6 ? 3 : 4; n[z]++; s1[z] += s; s2[z] += s * s;
		}
		printf("%5.0f us x%-2.0f lens %+4d:", c->tus, c->tgain, off[j]); static const char *name[] = { "<2", "2", "3", "4", "6+" };
		for (int z = 0; z < 5; z++) if (n[z]) { double m = s1[z] / n[z]; printf("  sure %s: %2d of %+.2f +-%.2f", name[z], n[z], m, sqrt(MAX(s2[z] / n[z] - m * m, 0))); } puts("");
	}
	ppp_camera_free(c); return 0;
}
