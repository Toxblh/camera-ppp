/* The same scene through the ISP at full size (plain and filtered) and as a RAW burst. isp-photo DIR */
#include "../src/camera.h"
#include <stdio.h>
#include <stdlib.h>
static GMainLoop *loop;
static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("raw photo %s %s, %.1f s\n", p, e ? e : "ok", s); g_main_loop_quit(loop); }
static void settle(PppCamera *c, guint n) { for (int i = 0; i < 200 && ppp_camera_get_sequence(c) < n; i++) g_usleep(50000); }
int main(int argc, char **argv)
{
	const char *dir = argv[1]; GError *e = NULL; loop = g_main_loop_new(NULL, FALSE); g_setenv("PPP_ISP_FULL", "1", TRUE);
	PppCamera *r = ppp_camera_new(FALSE, FALSE, &e); if (!r) { puts(e->message); return 1; } settle(r, 60); g_autofree char *q = g_strdup_printf("%s/raw.jpg", dir); ppp_camera_shoot(r, q, 1, PPP_MODE_PHOTO, TRUE, done, NULL); g_main_loop_run(loop); puts(ppp_camera_describe(r)); ppp_camera_free(r);
	for (int k = 0; k < 2; k++) { if (k) g_setenv("PPP_ISP_PLAIN", "1", TRUE); PppCamera *v = ppp_camera_new(FALSE, TRUE, &e); if (!v) { puts(e->message); return 1; } settle(v, 70); g_autofree char *p = g_strdup_printf("%s/isp%d.nv12", dir, k); ppp_camera_dump(v, p, 8); puts(ppp_camera_describe(v)); ppp_camera_free(v); }
	return 0;
}
