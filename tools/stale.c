/* A night shot after the phone has turned to something at another distance: stale DIR, on the phone. The lens is put far off while
 * the camera still believes in its focus; the shot has to look for it again */
#include "../src/camera-private.h"
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
int main(int argc, char **argv)
{
	GError *e = NULL; PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } loop = g_main_loop_new(NULL, FALSE);
	for (int i = 0; i < 2; i++) {
		g_usleep(2500000); g_autofree char *f = g_strdup_printf("%s/stale-%d.jpg", argv[1], i); g_mutex_lock(&c->lock); printf("lens at %d, focus %d\n", c->fpos, c->fstate); c->fstate = PPP_FOCUS_LOCKED; if (i) { ppp_lens(c, 500); c->px += 1000; } c->tev = 200000; g_mutex_unlock(&c->lock);
		ppp_camera_shoot(c, f, 6, PPP_MODE_NIGHT, FALSE, done, NULL); g_main_loop_run(loop); printf("lens at %d, focus %d\n", c->fpos, c->fstate);
	}
	ppp_camera_free(c); return 0;
}
