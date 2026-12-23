/* A film with all that is known of the hand: film-gyro FILM.mp4 [SECONDS] [f][e], on the phone. f: front camera. Prints frames and angles as
 * tools/gyro.c does. The gyroscope has one reader: the film is made without it here, unless e leaves it to the engine */
#include "../src/camera-private.h"
#include "../src/gyro.h"
#include <time.h>
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { fprintf(stderr, "%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
static gint64 boot(void) { struct timespec b; clock_gettime(CLOCK_BOOTTIME, &b); return b.tv_sec * 1000000000ll + b.tv_nsec; }
int main(int argc, char **argv)
{
	g_setenv("PPP_MOTION", "1", TRUE); g_setenv("PPP_LEVELS", "1", FALSE); GError *e = NULL; const char *o = argc > 3 ? argv[3] : ""; Gyro *g = strchr(o, 'e') ? NULL : gyro_open(); struct timespec m; clock_gettime(CLOCK_MONOTONIC, &m); printf("b %lld\n", (long long) (boot() - m.tv_sec * 1000000000ll - m.tv_nsec));
	PppCamera *c = ppp_camera_new(strchr(o, 'f') != NULL, TRUE, &e); if (!c) { puts(e->message); return 1; } printf("m %s %d %d %d %d line %.3f focal %d\n", c->m->sensor, c->w, c->h, c->m->sw, c->m->sh, c->line_us, c->m->focal);
	g_usleep(1500000); if (!ppp_camera_record(c, argv[1], 6, &e)) { puts(e->message); return 1; } printf("r %lld\n", (long long) c->last);
	gint64 t = boot(), end = t + (argc > 2 ? atoi(argv[2]) : 8) * 1000000000ll; while (t < end) { g_usleep(100000); for (const gint64 now = boot() - 60000000; t < now; t += 5000000) { float a[3]; if (g && gyro_angle(g, t, a)) printf("g %lld %.6f %.6f %.6f\n", (long long) t, a[0], a[1], a[2]); } }
	loop = g_main_loop_new(NULL, FALSE); ppp_camera_stop_recording(c, done, NULL); g_main_loop_run(loop); ppp_camera_free(c); gyro_close(g); return 0;
}
