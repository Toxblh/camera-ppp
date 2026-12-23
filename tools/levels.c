/* What a film sees when the exposure is changed: levels, on the phone, camera at rest. Prints the brightness step of every frame;
 * levels FILM.mp4: films it too (PPP_NO_GLIDE=1: with the steps left in) */
#include "../src/camera-private.h"
static GMainLoop *loop; static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
int main(int argc, char **argv)
{
	static const float at[][2] = { { 10000, 8 }, { 10000, 6.8 }, { 10000, 5.8 }, { 20000, 4 }, { 20000, 3.4 }, { 10000, 6.8 }, { 30000, 2.3 }, { 10000, 8 } };
	g_setenv("PPP_LEVELS", "1", TRUE); GError *e = NULL; PppCamera *c = ppp_camera_new(FALSE, TRUE, &e); if (!c) { puts(e->message); return 1; } g_usleep(2000000);
	if (argc > 1 && !ppp_camera_record(c, argv[1], 1, &e)) { puts(e->message); return 1; } g_usleep(1500000);
	for (guint i = 0; i < G_N_ELEMENTS(at); i++) { g_mutex_lock(&c->lock); g_message("-> %.0f x%.2f", at[i][0], at[i][1]); c->tev = at[i][0] * at[i][1]; ppp_expose(c, at[i][0], at[i][1]); c->settle = 60; /* the meter keeps out */ g_mutex_unlock(&c->lock); g_usleep(500000); }
	if (argc > 1) { loop = g_main_loop_new(NULL, FALSE); ppp_camera_stop_recording(c, done, NULL); g_main_loop_run(loop); }
	ppp_camera_free(c); return 0;
}
