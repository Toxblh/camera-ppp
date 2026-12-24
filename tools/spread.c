/* where the lens ends from many starts, and how it behaves at rest: spread [longest exposure, us] */
#define main unused_main
#include "../src/camera.c"
#undef main
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } const float t = argc > 1 ? atof(argv[1]) : 0;
#define NAP(ms) for (int z_ = 0; z_ < (ms) / 20; z_++) { g_usleep(20000); if (t > 0) { g_mutex_lock(&c->lock); c->tmax = t; g_mutex_unlock(&c->lock); } }
	NAP(3000); puts(ppp_camera_describe(c)); static const int from[] = { 330, 180, 420, 240, 480, 210, 380, 280, 300, 440 }; double s1 = 0, s2 = 0, ms = 0; int n = 0, lock = 0;
	for (unsigned k = 0; k < G_N_ELEMENTS(from); k++) {
		g_mutex_lock(&c->lock); ppp_lens(c, from[k]); c->tapped = FALSE; c->fstate = PPP_FOCUS_SEEKING; c->flast = PPP_FOCUS_IDLE; c->fiter = c->sweep = 0; gint64 t0 = g_get_monotonic_time(); g_mutex_unlock(&c->lock);
		int last = -1, at = 0; for (int i = 0; i < 90; i++) { NAP(20); g_mutex_lock(&c->lock); if (c->fstate != PPP_FOCUS_SEEKING && last < 0) { last = (g_get_monotonic_time() - t0) / 1000; at = c->fpos; lock += c->fstate == PPP_FOCUS_LOCKED; printf("%d: %d %s in %d ms, ", from[k], at, c->fstate == PPP_FOCUS_LOCKED ? "locked" : "none", last); } g_mutex_unlock(&c->lock); }
		printf("then %d\n", c->fpos); s1 += c->fpos; s2 += c->fpos * c->fpos; ms += last < 0 ? 1800 : last; n++;
	}
	printf("mean %.0f, scatter %.1f, locked %d/%d, %.0f ms\n", s1 / n, sqrt(MAX(s2 / n - s1 / n * s1 / n, 0)), lock, n, ms / n); puts(ppp_camera_describe(c));
	int was = c->fpos, p0 = was, moves = 0, lo = was, hi = was; for (int i = 0; i < 500; i++) { NAP(20); int p = c->fpos; moves += p != was; was = p; lo = MIN(lo, p); hi = MAX(hi, p); } printf("still for 10 s: %d moves, %d -> %d, between %d and %d\n", moves, p0, was, lo, hi);
	ppp_camera_free(c); return 0;
}
