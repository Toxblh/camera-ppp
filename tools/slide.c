/* What the movement estimate says, frame by frame. slide: hold still or lay the phone down */
#include "../src/camera-private.h"
int main(void)
{
	GError *e = NULL; PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(2500000); guint last = 0; float px = c->px, py = c->py; double path = 0; int n = 0, moved = 0;
	while (n < 90) { g_mutex_lock(&c->lock); if (c->seq == last) { g_mutex_unlock(&c->lock); g_usleep(2000); continue; } last = c->seq; float d = hypotf(c->px - px, c->py - py); px = c->px; py = c->py; g_mutex_unlock(&c->lock); path += d; moved += d > 2; if (n++ < 24) printf("%.1f ", d); }
	printf("\n%d of %d frames moved more than 2 px, mean step %.2f px\n%s\n", moved, n, path / n, ppp_camera_describe(c)); ppp_camera_free(c); return 0;
}
