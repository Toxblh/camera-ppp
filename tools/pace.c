/* The viewfinder as the window runs it, off screen: a look for a new picture at every refresh, drawn when there is one. At rest first, then while photos
 * are taken and developed. pace SECONDS DIR [f] : how many pictures were drawn, how old they were, who was late. */
#include "../src/camera-private.h"
#include <sys/syscall.h>
static float lag[6000], cpu[6000], gpu[6000], age[6000], beat[6000]; static int nl, nd, nb, left; static gboolean stop; static PppCamera *cam;
static int up(const void *a, const void *b) { float x = *(float *) a, y = *(float *) b; return (x > y) - (x < y); }
static void say(const char *name, float *v, int n) { if (!n) return; double s = 0; for (int i = 0; i < n; i++) s += v[i]; qsort(v, n, sizeof *v, up); printf("  %-34s mean %6.1f  half %6.1f  90%% %6.1f  99%% %6.1f  worst %6.1f\n", name, s / n, v[n / 2], v[n * 9 / 10], v[n * 99 / 100], v[n - 1]); }
static char *slurp(int tid, const char *f, char *b) { char p[64]; g_snprintf(p, sizeof p, "/proc/self/task/%d/%s", tid, f); FILE *h = fopen(p, "r"); b[0] = 0; if (h) { if (!fgets(b, 200, h)) b[0] = 0; fclose(h); } return b; }
/* the camera thread: when each frame reached the program, and where the thread was when one is overdue */
static gpointer watch(gpointer p)
{
	int tid = 0; GDir *d = g_dir_open("/proc/self/task", 0, NULL); const char *n; char b[200]; while ((n = g_dir_read_name(d))) if (!strcmp(g_strchomp(slurp(atoi(n), "comm", b)), "camera")) tid = atoi(n); g_dir_close(d);
	GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL); guint s = 0; gint64 last = 0, clocks = 0; int late = 0, nc = 0; double mhz[4] = { 0 };
	while (!g_atomic_int_get(&stop)) {
		const gint64 t = g_get_monotonic_time(); const guint q = g_atomic_int_get(&cam->shown); if (q != s) { if (nl < 6000) lag[nl++] = (t - cam->last) / 1e3; s = q; last = t; }
		else if (last && t - last > 45000) { late++; char st[200], w[200]; slurp(tid, "stat", st); char *z = strrchr(st, ')'); g_autofree char *k = g_strdup_printf("%c %s", z ? z[2] : '?', slurp(tid, "wchan", w)); g_hash_table_insert(seen, g_strdup(k), GINT_TO_POINTER(GPOINTER_TO_INT(g_hash_table_lookup(seen, k)) + 1)); }
		if (t - clocks > 200000) { static const char *f[4] = { "/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", "/sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq", "/sys/class/devfreq/ff9a0000.gpu/cur_freq", "/sys/class/thermal/thermal_zone0/temp" }; clocks = t; nc++; for (int i = 0; i < 4; i++) { char v[64] = ""; FILE *h = fopen(f[i], "r"); if (h) { if (fgets(v, sizeof v, h)) mhz[i] += atof(v) / (i == 2 ? 1e6 : 1e3); fclose(h); } } }
		g_usleep(2000);
	}
	printf("  clocks: small cores %.0f MHz, big %.0f, GPU %.0f; %.1f degrees\n", mhz[0] / nc, mhz[1] / nc, mhz[2] / nc, mhz[3] / nc);
	GHashTableIter i; gpointer k, v; g_hash_table_iter_init(&i, seen); while (g_hash_table_iter_next(&i, &k, &v)) if (GPOINTER_TO_INT(v) > 9) printf("  camera thread overdue, in %s: %d of %d looks\n", (char *) k, GPOINTER_TO_INT(v), late); return NULL;
}
static void done(const char *p, const char *e, double s, int n, gpointer d) { printf("  photo: %s, %d frames, %.1f s\n", e ? e : "ok", n, s); left--; }
int main(int argc, char **argv)
{
	enum { W = 720, H = 960 }; GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0);
	EGLDisplay d = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, 0, 0); eglInitialize(d, NULL, NULL); eglBindAPI(EGL_OPENGL_ES_API); EGLint a[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE }; EGLContext x = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, a); if (!eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x)) { puts("no GL"); return 1; }
	GLuint t, f; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H); glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	cam = ppp_camera_new(argc > 3, FALSE, &e); if (!cam) { puts(e->message); return 1; } ppp_camera_set_rotation(cam, 1); const double secs = atof(argv[1]); int shots = 0; guint last = 0;
	for (int part = 0; part < 2; part++) {
		nl = nd = nb = 0; stop = FALSE; GThread *w = NULL; const gint64 warm = g_get_monotonic_time() + (part ? 0 : 3000000), end = warm + (part ? secs : 8) * 1e6; gint64 next = g_get_monotonic_time(), was = 0; guint first = 0;
		while (g_get_monotonic_time() < end || (left && g_get_monotonic_time() < end + 30000000)) {
			next += 16667; gint64 now = g_get_monotonic_time(); if (now < next) g_usleep(next - now); else next = now; if (!w && now >= warm) { w = g_thread_new("watch", watch, NULL); first = ppp_camera_get_sequence(cam); }
			while (g_main_context_iteration(NULL, FALSE)); if (part && !left && g_get_monotonic_time() < end) { left++; g_autofree char *p = g_strdup_printf("%s/pace-%d.jpg", argv[2], shots++); ppp_camera_shoot(cam, p, 1, PPP_MODE_PHOTO, FALSE, done, NULL); }
			const guint s = ppp_camera_get_sequence(cam); if (s == last) continue; last = s; const gint64 t0 = g_get_monotonic_time(); glBindFramebuffer(GL_FRAMEBUFFER, f); if (!ppp_camera_render(cam, W, H, &e)) { puts(e->message); return 1; } const gint64 t1 = g_get_monotonic_time(); glFinish(); const gint64 t2 = g_get_monotonic_time();
			if (w && nd < 6000) { cpu[nd] = (t1 - t0) / 1e3; gpu[nd] = (t2 - t1) / 1e3; age[nd++] = (t2 - cam->last) / 1e3; if (was) beat[nb++] = (t2 - was) / 1e3; } was = t2;
		}
		stop = TRUE; g_thread_join(w); int over = 0; double sum = 0; for (int i = 0; i < nb; i++) { over += beat[i] > 60; sum += beat[i]; } printf("%s: %.1f pictures a second, camera %.1f, %d times more than 60 ms without a new one\n", part ? "photos" : "at rest", nb / sum * 1e3, (last - first) * nb / sum * 1e3 / nd, over);
		say("end of readout to program", lag, nl); say("drawing, processor", cpu, nd); say("drawing, GPU", gpu, nd); say("end of readout to drawn", age, nd); say("from picture to picture", beat, nb);
	}
	puts(ppp_camera_describe(cam)); ppp_camera_release_gl(cam); ppp_camera_free(cam); return 0;
}
