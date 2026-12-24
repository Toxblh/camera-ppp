/* The focus of films, frame by frame, on the phone: number, ms, lens, sharpness by a measure of its own, hand, state, exposure, gain, sharpness as the film has it, share of noise. Built with video.c inside:
 * leave libengine's out. film-focus curve FILE [GAIN]: the lens goes through its way, at this gain if given, the middle of the picture into FILE. film-focus run [FILM.mp4]:
 * left alone, thrown out of focus both ways, tapped */
#include "../src/video.c"
static PppCamera *c; static guint last; static GMainLoop *loop; static gint64 t0, took; static int count;
static void done(const char *p, const char *e, double s, int n, gpointer d) { fprintf(stderr, "%s %s, %d frames, %.1f s\n", p, e ? e : "ok", n, s); g_main_loop_quit(loop); }
enum { W = 512, H = 384 }; static guint8 win[H][W];
static void frames(int n, FILE *f)
{
	for (int k = 0; k < n; k++) {
		for (;;) { g_mutex_lock(&c->lock); if (c->seq != last && c->v->nheld) break; g_mutex_unlock(&c->lock); g_usleep(1000); }
		if (last && c->seq != last + 1) printf("# %u missed\n", c->seq - last - 1); last = c->seq; const int x0 = CLAMP((int) (c->roix * c->m->sw) - W / 2, 0, c->m->sw - W), y0 = CLAMP((int) (c->roiy * c->m->sh) - H / 2, 0, c->m->sh - H); const guint8 *y = c->v->b[c->v->held[c->v->nheld - 1]].map;
		for (int j = 0; j < H; j++) memcpy(win[j], y + (size_t) (y0 + j) * c->stride + x0, W);
		const gint64 t = g_get_monotonic_time(); const float own = contrast(c, y, c->stride); took += g_get_monotonic_time() - t; count++;
		const int pos = c->fpos, st = c->fstate; const float v = c->speed, us = c->us, g = c->gain, left = c->v->left_over; const double ms = (c->last - t0) / 1e3; g_mutex_unlock(&c->lock);
		double s = 0; for (int j = 2; j < H - 2; j += 2) for (int i = 2; i < W - 2; i++) { int d = 2 * win[j][i] - win[j][i - 2] - win[j][i + 2]; s += d * d; } s /= (H / 2 - 2) * (W - 4);
		printf("%u %.0f %d %.2f %.3f %d %.0f %.2f %.3f %.3f\n", last, ms, pos, s, v, st, us, g, own, left); if (f) fwrite(win, W, H, f);
	}
}
static void lens(int p) { g_mutex_lock(&c->lock); ppp_lens(c, p); g_mutex_unlock(&c->lock); }
int main(int argc, char **argv)
{
	GError *e = NULL; if (!(c = ppp_camera_new(FALSE, TRUE, &e))) { puts(e->message); return 1; } t0 = g_get_monotonic_time();
	if (!strcmp(argv[1], "curve")) {
		frames(75, NULL); FILE *f = fopen(argv[2], "wb"); g_mutex_lock(&c->lock); c->v->acc = g_new0(guint32, 1); if (argc > 3) { const float g = atof(argv[3]); ppp_expose(c, c->tus * c->tgain / g, g); } g_mutex_unlock(&c->lock); /* focus and exposure stay as they are */
		lens(150); frames(12, NULL); for (int p = 150; p <= 540; p += 15) { lens(p); frames(2, NULL); frames(4, f); } for (int k = 0; k < 4; k++) { const int step = k < 2 ? 6 : 12; printf("# glide %s by %d\n", k % 2 ? "out" : "back", step); for (int p = 0; p <= 390; p += step) { lens(k % 2 ? 150 + p : 540 - p); frames(1, f); } }
		puts("# jumps"); static const int to[] = { 240, 300, 240, 260, 240, 340 }; for (unsigned k = 0; k < G_N_ELEMENTS(to); k++) { lens(to[k]); frames(9, f); } fclose(f);
	} else {
		const gboolean film = argc > 2; frames(15, NULL); if (film && !ppp_camera_record(c, argv[2], 6, &e)) { puts(e->message); return 1; }
		puts("# alone"); frames(240, NULL); static const int off[] = { 60, -60, 120, -100 };
		for (unsigned k = 0; k < G_N_ELEMENTS(off); k++) { printf("# off by %d\n", off[k]); lens(c->fpos + off[k]); frames(150, NULL); }
		for (int k = 0; k < 4; k++) { printf("# tap%s\n", k % 2 ? " after a throw" : ""); if (k % 2) lens(c->fpos + (k > 1 ? 90 : -90)); ppp_camera_focus_at(c, .5, k > 1 ? .4 : .5); frames(75, NULL); }
		if (film) { loop = g_main_loop_new(NULL, FALSE); ppp_camera_stop_recording(c, done, NULL); g_main_loop_run(loop); }
	}
	printf("# %.2f ms for the measure\n", took / 1e3 / count); ppp_camera_free(c); return 0;
}
