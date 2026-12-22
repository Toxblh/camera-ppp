/* Sensor calibration without the window: calibrate [front [pattern]]. The lens covered for the defects; the front sensor's pattern needs no cover, and
 * with `pattern` it is all that is learned */
#include "../src/camera.h"
#include <stdio.h>
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { puts(e ? e : p); g_main_loop_quit(loop); }
int main(int argc, char **argv)
{
	loop = g_main_loop_new(NULL, FALSE); GError *e = NULL; PppCamera *c = ppp_camera_new(argc > 1, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3500000); (argc > 2 ? ppp_camera_learn_pattern : ppp_camera_calibrate)(c, done, NULL); g_main_loop_run(loop); ppp_camera_free(c); return 0;
}
