/* The front camera's long shots taken apart: one recorded burst, developed with and without each step.
 * deep rec FILE [US FRAMES]: a photo as the app takes it in the dark (or FRAMES of US at full gain; NO_NUDGE=1: one black level for all of them), kept before anything is done to it
 * deep dev FILE OUT.ppm [FRAMES]: develop it, with the first FRAMES only. PPP_NO_PATTERN=1, PPP_NO_ROWS=1, NO_DARK=1 (level from the table, one for all frames)
 * deep test ALL.raw OUT.ppm: a drawn scene on real frames without light (tools/bracket.c, 54 us at gain 16, from the third on); LAMP=.5:.5 the light's colour, DUMP=file: the frames as the engine gets them, for tools/develop (BITS, TEN=1, BLACK10=64), MOVE=px a frame, LIGHT=steps, BLACKS=n, WOBBLE=steps: the black level of every colour site strays by so much from frame to frame, or with HOLD=1 once before the shot and once after it, as it does without nudge; SEED=n
 * Set XDG_DATA_HOME to keep the owner's pattern and defects out of it. */
#include <glib.h>
static void burst(void *s);
#define PPP_BURST burst
#include "../src/camera.c"
static const char *keep; static GMainLoop *loop;
static void burst(void *p)
{
	Shot *s = p; if (!keep || !s->deep) return; const size_t z = (size_t) s->m->eng->w * s->m->eng->h * 2; FILE *f = fopen(keep, "wb"); struct { int n, nblack, nbk, plain; float us, gain, push; double rg, bg; } h = { s->n, s->nblack, s->nbk, s->plain, s->us, s->gain, s->push, s->rg, s->bg };
	fwrite(&h, sizeof h, 1, f); fwrite(s->bk, sizeof s->bk, 1, f); fwrite(s->seen, sizeof *s->seen, s->n, f); for (int i = 0; i < s->n; i++) fwrite(s->f[i], z, 1, f); fclose(f); g_clear_pointer(&s->pat, g_free); s->npat = 0;
}
static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("%s, %d frames, %.1f s\n", e ? e : "ok", n, s); g_main_loop_quit(loop); }
static int develop(Shot *s, const char *out)
{
	const PppEngine *e = s->m->eng; e->plain(s->plain); defects_load(s->m); if (g_getenv("NO_DARK")) { memset(s->bk, 0, sizeof s->bk); for (int f = 1; f < s->n; f++) memcpy(s->seen[f], s->seen[0], sizeof *s->seen); } dark_fix(s);
	{ const char *l = g_getenv("LAMP"); if (l) sscanf(l, "%lf:%lf", &s->rg, &s->bg); } PppShot in = { s->gain, s->rg, s->bg, 0, 0, 10, s->plain, DEEP_BLACK }; PppReport r = { 0 }; if (g_getenv("DUMP")) { FILE *o = fopen(g_getenv("DUMP"), "wb"); for (int i = 0; i < s->n; i++) fwrite(s->f[i], 2, (size_t) e->w * e->h, o); fclose(o); printf("gain %g light %.4f:%.4f\n", s->gain, s->rg, s->bg); } guint8 *rgb = g_malloc((size_t) e->out_w * e->out_h * 3); if (e->develop(s->f, s->n, &in, rgb, &r)) return 1;
	printf("%d of %d frames, shake %.1f, %.0f ms\n", r.used, s->n, r.shake, r.ms_total); FILE *o = fopen(out, "wb"); fprintf(o, "P6 %d %d 255\n", e->out_w, e->out_h); fwrite(rgb, 3, (size_t) e->out_w * e->out_h, o); return fclose(o);
}
/* light of the drawn scene, 0..1: a slope, grey fields, thin bars, a fine check */
static float scene_at(float x, float y)
{
	const int c = (int) (x / 400), r = (int) (y / 400); if (x < 0 || y < 0) return .1f; const float u = fmodf(x, 400) - 200, v = fmodf(y, 400) - 200; float g = .08f + .5f * x / 3232;
	switch ((r * 3 + c) % 6) { case 0: return hypotf(u, v) < 150 ? .9f : g; case 1: return fabsf(u) < 150 && fabsf(v) < 150 ? .05f : g; case 2: return g * (1 + .5f * sinf(u * .25f)); case 3: return g * (1 + .5f * sinf(v * .25f)); case 4: return g * (1 + .3f * sinf(u * .5f + v * .3f)); default: return g; }
}
int main(int argc, char **argv)
{
	if (argc < 3) return 1; const Model *m = &MODELS[1]; const size_t n = (size_t) m->eng->w * m->eng->h; setvbuf(stdout, NULL, _IOLBF, 0);
	if (!strcmp(argv[1], "rec")) {
		keep = argv[2]; loop = g_main_loop_new(NULL, FALSE); GError *e = NULL; PppCamera *c = ppp_camera_new(TRUE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3500000); puts(ppp_camera_describe(c));
		if (argc > 4) { Shot *s = g_new0(Shot, 1); g_mutex_lock(&c->lock); s->m = c->m; s->plain = c->plain; s->path = g_strdup("/dev/null"); s->done = done; s->t0 = g_get_monotonic_time(); s->fixed = s->deep = TRUE; s->nblack = NBLACK_FRONT; s->push = 16 / DEEP_GAIN; s->target = atoi(argv[4]); s->rg = c->rg; s->bg = c->bg; s->zoom = 1; c->saved_us = c->tus; c->saved_gain = c->tgain; ppp_expose(c, atof(argv[3]), DEEP_GAIN); c->want = s; c->wskip = 2; g_mutex_unlock(&c->lock); g_atomic_int_inc(&pending); }
		else ppp_camera_shoot(c, "/dev/null", 1, PPP_MODE_PHOTO, FALSE, done, NULL);
		g_main_loop_run(loop); ppp_camera_free(c); return 0;
	}
	Shot *s = g_new0(Shot, 1); s->m = m; s->deep = s->fixed = TRUE; s->push = 1; s->seen = g_malloc(sizeof *s->seen * 32); FILE *f = fopen(argv[2], "rb"); if (!f) return 1;
	if (!strcmp(argv[1], "dev")) {
		struct { int n, nblack, nbk, plain; float us, gain, push; double rg, bg; } h; if (fread(&h, sizeof h, 1, f) != 1 || fread(s->bk, sizeof s->bk, 1, f) != 1 || fread(s->seen, sizeof *s->seen, h.n, f) != (size_t) h.n) return 1;
		s->n = argc > 4 ? MIN(atoi(argv[4]), h.n) : h.n; s->nblack = h.nblack; s->nbk = h.nbk; s->plain = h.plain; s->us = h.us; s->gain = h.gain; s->push = h.push; s->rg = h.rg; s->bg = h.bg; for (int i = 0; i < s->n; i++) { s->f[i] = g_malloc(n * 2); if (fread(s->f[i], 2, n, f) != n) return 1; }
		return develop(s, argv[3]);
	}
	const char *q = g_getenv("MOVE"); const float move = q ? atof(q) : 0, light = (q = g_getenv("LIGHT")) ? atof(q) : 12; s->nblack = (q = g_getenv("BLACKS")) ? atoi(q) : 18; s->plain = TRUE; s->gain = 15.99f; s->us = 60000; s->rg = .5; s->bg = .5; s->zoom = 1; m->eng->plain(TRUE); GRand *g = g_rand_new_with_seed((q = g_getenv("SEED")) ? atoi(q) : 7); const float wobble = (q = g_getenv("WOBBLE")) ? atof(q) : 0; int over[4] = { 0 };
	const size_t all = (size_t) m->w * m->h; guint16 *b = g_malloc(all * 2); fseeko(f, (off_t) all * 4, SEEK_SET); static float bell[65536]; for (int i = 0; i < 65536; i++) { float a = 0; for (int k = 0; k < 12; k++) a += g_rand_double(g); bell[i] = a - 6; }
	for (int i = 0; i < 20 + s->nblack && fread(b, 2, all, f) == all; i++) {
		if (wobble > 0 && (!g_getenv("HOLD") || !i || i == 20)) for (int k = 0; k < 4; k++) over[k] = lrintf(wobble * bell[g_rand_int(g) & 65535]);
		if (wobble > 0) for (int y = 0; y < m->h; y++) for (int x = 0; x < m->w; x++) { const int v = b[(size_t) y * m->w + x] + over[(y & 1) * 2 + (x & 1)]; b[(size_t) y * m->w + x] = CLAMP(v, 0, 1023); }
		if (i < 20) for (int y = 0; y < m->h; y++) for (int x = 0; x < m->w; x++) { /* photons: var8 = .0875 g s, that is 5.6 steps^2 a step at gain 16 */
			const float l = light * scene_at(x + move * i, y + move * .6f * i), c = ((x ^ m->ox) & 1) == ((y ^ m->oy) & 1) ? (((y ^ m->oy) & 1) ? .5f / 1.0f : .5f) * l : l; size_t k = (size_t) y * m->w + x; const int v = lrintf(b[k] + c + sqrtf(5.6f * c) * bell[g_rand_int(g) & 65535]); b[k] = CLAMP(v, 0, 1023); }
		for (size_t k = 0; k < all; k++) b[k] = b[k] >> 2 | (b[k] & 3) << 14;
		if (i < 20) { s->f[i] = take10(m, (guint8 *) b, m->w * 2); patches(m, (guint8 *) b, m->w * 2, s->gain, s->seen[i]); s->n++; } else black_frame(s, (guint8 *) b, m->w * 2, s->gain);
	}
	return develop(s, argv[3]);
}
