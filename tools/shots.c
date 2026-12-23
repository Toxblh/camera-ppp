/* Photos without the window: shots DIR [CAMERAS [MODES [raw]]], cameras r and f, modes p photo, n night, t tripod:
 * shots /tmp rf p   one with each camera; shots /tmp r pn raw   two with the rear one, their frames beside them */
#include "../src/camera.h"
#include <stdio.h>
#include <string.h>
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
int main(int argc, char **argv)
{
	const char *cams = argc > 2 ? argv[2] : "rf", *modes = argc > 3 ? argv[3] : "p"; const gboolean raw = argc > 4;
	if (argc < 2) { puts("shots DIR [r|f|rf [p|n|t|pn.. [raw]]]"); return 1; }
	loop = g_main_loop_new(NULL, FALSE);
	for (; *cams; cams++) {
		GError *e = NULL; PppCamera *c = ppp_camera_new(*cams == 'f', FALSE, &e); if (!c) { puts(e->message); return 1; }
		for (int i = 0; modes[i]; i++) {
			g_usleep(3500000); puts(ppp_camera_describe(c)); g_autofree char *p = g_strdup_printf("%s/%s-%d%c.jpg", argv[1], *cams == 'f' ? "front" : "rear", i, modes[i]);
			ppp_camera_shoot(c, p, 1, modes[i] == 'n' ? PPP_MODE_NIGHT : modes[i] == 't' ? PPP_MODE_TRIPOD : PPP_MODE_PHOTO, raw, done, NULL); g_main_loop_run(loop);
		}
		ppp_camera_free(c);
	}
	return 0;
}
