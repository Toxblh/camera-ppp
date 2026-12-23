/* The gyroscope against the movement of the picture: gyro [SECONDS] [f], on the phone, turned about in the hand.
 * f: frame's stamp (us), exposure, movement since the one before (canvas px, roll in rad); g: time (ns), angle (rad). tools/gyro-fit.py */
#include "../src/camera-private.h"
#include "../src/gyro.h"
#include <time.h>
int main(int argc, char **argv)
{
	g_setenv("PPP_MOTION", "1", TRUE); GError *e = NULL; Gyro *g = gyro_open(); if (!g) { puts("no gyroscope"); return 1; }
	struct timespec m, b; clock_gettime(CLOCK_MONOTONIC, &m); clock_gettime(CLOCK_BOOTTIME, &b); printf("b %lld\n", (long long) (b.tv_sec - m.tv_sec) * 1000000000 + b.tv_nsec - m.tv_nsec);
	PppCamera *c = ppp_camera_new(argc > 2, TRUE, &e); if (!c) { puts(e->message); gyro_close(g); return 1; }
	printf("m %s %d %d %d %d line %.3f focal %d\n", c->m->sensor, c->w, c->h, c->m->sw, c->m->sh, c->line_us, c->m->focal); int miss = 0;
	const int s = argc > 1 ? atoi(argv[1]) : 10; clock_gettime(CLOCK_BOOTTIME, &b); gint64 t = b.tv_sec * 1000000000ll + b.tv_nsec, end = t + s * 1000000000ll;
	while (t < end) { g_usleep(100000); clock_gettime(CLOCK_BOOTTIME, &b); const gint64 now = b.tv_sec * 1000000000ll + b.tv_nsec - 60000000; for (; t < now; t += 5000000) { float a[3]; if (gyro_angle(g, t, a)) printf("g %lld %.6f %.6f %.6f\n", (long long) t, a[0], a[1], a[2]); else miss++; } }
	ppp_camera_free(c); gyro_close(g); fprintf(stderr, "%d moments without the gyroscope\n", miss); return 0;
}
