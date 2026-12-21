/* One astro shot without the window: astro-shot OUT.jpg */
#include "../src/camera.h"
#include <stdio.h>
static GMainLoop *loop; static int previews;
static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s %s, %d frames, %.1f s, %d previews\n", p, e ? e : "ok", n, s, previews); g_main_loop_quit(loop); }
static void quick(GBytes *rgb, int w, int h, int o, gpointer d) { previews++; }
int main(int argc, char **argv)
{
	loop = g_main_loop_new(NULL, FALSE); GError *e = NULL; PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } ppp_camera_set_quick(c, quick, NULL); g_usleep(3000000); puts(ppp_camera_describe(c));
	ppp_camera_shoot(c, argv[1], 1, PPP_MODE_ASTRO, FALSE, done, NULL); g_main_loop_run(loop); ppp_camera_free(c); return 0;
}
