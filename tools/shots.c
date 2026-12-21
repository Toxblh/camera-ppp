/* One photo with each camera, without the window: shots DIR */
#include "../src/camera.h"
#include <stdio.h>
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
int main(int argc, char **argv)
{
	loop = g_main_loop_new(NULL, FALSE); for (int k = 0; k < 2; k++) { GError *e = NULL; PppCamera *c = ppp_camera_new(k, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3500000); puts(ppp_camera_describe(c)); g_autofree char *p = g_strdup_printf("%s/%s.jpg", argv[1], k ? "front" : "rear"); ppp_camera_shoot(c, p, 1, PPP_MODE_PHOTO, FALSE, done, NULL); g_main_loop_run(loop); ppp_camera_free(c); } return 0;
}
