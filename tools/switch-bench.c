/* How long does the sensor need from an ISP viewfinder to full RAW frames? Close the app first. */
#include "../src/camera.h"
#include <stdio.h>
static double wait_seq(PppCamera *c, guint n) { gint64 t = g_get_monotonic_time(); while (ppp_camera_get_sequence(c) < n && g_get_monotonic_time() - t < 5000000) g_usleep(1000); return (g_get_monotonic_time() - t) / 1e3; }
int main(void)
{
	for (int i = 0; i < 4; i++) {
		GError *e = NULL; PppCamera *v = ppp_camera_new(FALSE, TRUE, &e); if (!v) { puts(e->message); return 1; } wait_seq(v, 40); char *d = ppp_camera_describe(v); if (!i) puts(d); g_free(d);
		gint64 t0 = g_get_monotonic_time(); ppp_camera_free(v); gint64 t1 = g_get_monotonic_time(); PppCamera *r = ppp_camera_new(FALSE, FALSE, &e); if (!r) { puts(e->message); return 1; } gint64 t2 = g_get_monotonic_time(); wait_seq(r, 1); gint64 t3 = g_get_monotonic_time(); wait_seq(r, 4); gint64 t4 = g_get_monotonic_time(); wait_seq(r, 11); gint64 t5 = g_get_monotonic_time();
		printf("close ISP %.0f, open RAW %.0f, first frame +%.0f, exposure settled +%.0f, burst of 8 +%.0f, total %.0f ms\n", (t1 - t0) / 1e3, (t2 - t1) / 1e3, (t3 - t2) / 1e3, (t4 - t3) / 1e3, (t5 - t4) / 1e3, (t5 - t0) / 1e3); fflush(stdout); ppp_camera_free(r);
	}
	return 0;
}
