/* How soon after a lens move the phase signal is right, frame by frame. */
#define main unused_main
#include "../src/camera.c"
#undef main
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(2500000); puts(ppp_camera_describe(c));
	if (argc > 1) { /* how fast it finds its way back: by itself, and after a tap */
		static const int from[] = { 330, 180, 420, 300, 560, 200 }; for (int tap = 0; tap < 2; tap++) for (unsigned k = 0; k < G_N_ELEMENTS(from); k++) { printf("%s from %d\n", tap ? "tap" : "alone", from[k]); g_mutex_lock(&c->lock); c->tapped = FALSE; c->fstate = PPP_FOCUS_LOCKED; c->flast = PPP_FOCUS_LOCKED; g_mutex_unlock(&c->lock); ppp_camera_move_lens(c, from[k]); if (!tap) { int tr[70]; for (int i = 0; i < 70; i++) { g_usleep(33000); g_mutex_lock(&c->lock); tr[i] = c->fpos; g_mutex_unlock(&c->lock); } int i = 69; while (i > 0 && abs(tr[i - 1] - tr[69]) < 12) i--; printf("   back to %d in %d ms\n", tr[69], (i + 1) * 33); continue; } if (tap) { g_usleep(100000); g_mutex_lock(&c->lock); c->fstart = 0; g_mutex_unlock(&c->lock); ppp_camera_focus_at(c, .5, .5); } g_usleep(2300000); }
		/* standing still: how often does the lens move by itself in 10 s */
		g_usleep(1500000); g_mutex_lock(&c->lock); int p0 = c->fpos, moves = 0, was = c->fpos; g_mutex_unlock(&c->lock); for (int i = 0; i < 300; i++) { g_usleep(33000); g_mutex_lock(&c->lock); moves += c->fpos != was; was = c->fpos; g_mutex_unlock(&c->lock); } printf("still for 10 s: %d lens moves, %d -> %d\n", moves, p0, was);
		ppp_camera_free(c); return 0; }
	static const int to[] = { 240, 300, 240, 180, 240, 340, 240, 420, 240, 520, 240 }; g_mutex_lock(&c->lock); c->fwait = 1 << 30; g_mutex_unlock(&c->lock);
	for (unsigned k = 0; k < G_N_ELEMENTS(to); k++) {
		g_mutex_lock(&c->lock); ppp_lens(c, to[k]); c->fwait = 1 << 30; gint64 t0 = g_get_monotonic_time(); guint last = c->seq; g_mutex_unlock(&c->lock); printf("lens %d:", to[k]);
		for (int i = 0; i < 9; i++) { for (;;) { g_mutex_lock(&c->lock); if (c->seq != last && c->nheld) break; g_mutex_unlock(&c->lock); g_usleep(1000); } last = c->seq; Buf b = c->b[c->held[c->nheld - 1]]; g_mutex_unlock(&c->lock); gint64 t = g_get_monotonic_time(); g_mutex_lock(&c->lock); memset(c->phases, 0, sizeof c->phases); phase(c, &b); g_mutex_unlock(&c->lock); printf(" %d:%+.2f%s", (int) ((t - t0) / 1000), c->ph.shift, MAX(c->ph.sure, c->ph.here) > 3 ? "" : "?"); if (i == 8) printf("  (phase takes %.1f ms, sure %.1f)", (g_get_monotonic_time() - t) / 1e3, c->ph.sure); }
		puts("");
	}
	ppp_camera_free(c); return 0;
}
