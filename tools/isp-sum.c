/* Averages of 1..64 ISP frames, same exposure and focus, under several ISP settings, and a RAW burst of the scene. isp-sum DIR */
#include "../src/camera.h"
#include <stdio.h>
#include <stdlib.h>
static GMainLoop *loop;
static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("raw photo %s %s, %.1f s\n", p, e ? e : "ok", s); g_main_loop_quit(loop); }
static void settle(PppCamera *c, guint n) { for (int i = 0; i < 200 && ppp_camera_get_sequence(c) < n; i++) g_usleep(50000); }
int main(int argc, char **argv)
{
	const char *dir = argv[1]; GError *e = NULL; loop = g_main_loop_new(NULL, FALSE); g_setenv("PPP_ISP_FULL", "1", TRUE); g_setenv("PPP_ISP_PLAIN", "1", TRUE);
	PppCamera *r = ppp_camera_new(FALSE, FALSE, &e); if (!r) { puts(e->message); return 1; } settle(r, 60); ppp_camera_move_lens(r, 252); settle(r, 100); g_autofree char *q = g_strdup_printf("%s/raw.jpg", dir); ppp_camera_shoot(r, q, 1, PPP_MODE_PHOTO, TRUE, done, NULL); g_main_loop_run(loop); puts(ppp_camera_describe(r)); ppp_camera_free(r);
	PppCamera *v = ppp_camera_new(FALSE, TRUE, &e); if (!v) { puts(e->message); return 1; } settle(v, 60); ppp_camera_move_lens(v, 252); settle(v, 120);
	static const struct { const char *name; int flat, pedestal, noflt, dpf; } T[] = { { "tone", 0, 0, 0, 0 }, { "flat", 1, 128, 0, 0 }, { "noflt", 1, 128, 1, 0 }, { "dpf64", 1, 128, 1, 64 }, { "dpf32", 1, 128, 1, 32 }, { "dpf16", 1, 128, 1, 16 }, { "dpf8", 1, 128, 1, 8 } };
	puts(ppp_camera_describe(v)); for (unsigned i = 0; i < G_N_ELEMENTS(T); i++) { g_autofree char *p = g_strdup_printf("%s/%s", dir, T[i].name); ppp_camera_sum(v, p, 64, T[i].flat, T[i].pedestal, T[i].noflt, T[i].dpf); }
	ppp_camera_free(v); return 0;
}
