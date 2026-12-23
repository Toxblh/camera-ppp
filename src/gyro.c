#include "gyro.h"
#include <glib-unix.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#define RING 1024                      /* 5 s */
#define RATE 200                       /* Hz: a hand shakes at up to 20, and a frame's rows are read over 33 ms */
#define BATCH 4                        /* samples a wake-up */

struct Gyro { GMutex lock; GThread *t; char *dir; int fd, stop[2]; float scale; guint n; double sum[3]; struct { gint64 t; double a[3]; } r[RING]; };

static gboolean put(const Gyro *g, const char *file, const char *value)
{
	g_autofree char *p = g_build_filename(g->dir, file, NULL); int fd = open(p, O_WRONLY | O_CLOEXEC); if (fd < 0) return FALSE;
	const gboolean ok = write(fd, value, strlen(value)) == (ssize_t) strlen(value); close(fd); return ok;
}
static char *get(const char *dir, const char *file) { g_autofree char *p = g_build_filename(dir, file, NULL); char *s = NULL; return g_file_get_contents(p, &s, NULL, NULL) ? g_strstrip(s) : NULL; }

static gpointer reader(gpointer p)
{
	Gyro *g = p; struct { guint8 v[6], pad[2]; gint64 t; } s[32]; gint64 last = 0; float w0[3] = { 0 };
	for (;;) {
		struct pollfd f[2] = { { g->fd, POLLIN, 0 }, { g->stop[0], POLLIN, 0 } }; if (poll(f, 2, -1) < 0 && errno != EINTR) break; if (f[1].revents) break;
		const ssize_t got = read(g->fd, s, sizeof s); if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue; if (got <= 0) break;
		g_mutex_lock(&g->lock);
		for (int i = 0; i < got / (int) sizeof *s; i++) {
			float w[3]; for (int a = 0; a < 3; a++) w[a] = (gint16) (s[i].v[2 * a] << 8 | s[i].v[2 * a + 1]) * g->scale;
			if (last && s[i].t <= last) continue;
			if (last) for (int a = 0; a < 3; a++) g->sum[a] += (w0[a] + w[a]) / 2 * (s[i].t - last) * 1e-9;
			last = s[i].t; memcpy(w0, w, sizeof w); const guint k = g->n++ % RING; g->r[k].t = last; memcpy(g->r[k].a, g->sum, sizeof g->sum);
		}
		g_mutex_unlock(&g->lock);
	}
	return NULL;
}

Gyro *gyro_open(void)
{
	g_autoptr(GDir) d = g_dir_open("/sys/bus/iio/devices", 0, NULL); const char *n; if (!d) return NULL;
	while ((n = g_dir_read_name(d))) {
		g_autofree char *dir = g_build_filename("/sys/bus/iio/devices", n, NULL), *scale = get(dir, "in_anglvel_scale"); if (!scale) continue;
		Gyro *g = g_new0(Gyro, 1); g->dir = g_steal_pointer(&dir); g->scale = g_ascii_strtod(scale, NULL); g->fd = g->stop[0] = g->stop[1] = -1; g_mutex_init(&g->lock);
		g_autofree char *dev = g_build_filename("/dev", n, NULL), *on = get(g->dir, "buffer/enable"), *rate = g_strdup_printf("%d", RATE), *batch = g_strdup_printf("%d", BATCH), *name = get(g->dir, "name"), *trigger = g_strdup_printf("%s-dev%s", name ? name : "", n + strcspn(n, "0123456789"));
		/* a camera that was killed leaves the buffer on, and screen rotation without an answer; the device opens only for one at a time, so then nobody reads it */
		if (!g_strcmp0(on, "1")) { const int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC); if (fd >= 0) { if (put(g, "buffer/enable", "0")) on[0] = '0'; close(fd); } }
		if (g_strcmp0(on, "0")) { g_message("gyroscope: %s", on ? "in use by another program" : "no buffer"); gyro_close(g); return NULL; }
		gboolean ok = put(g, "current_timestamp_clock", "boottime") && put(g, "sampling_frequency", rate) && put(g, "trigger/current_trigger", trigger);
		static const char *off[] = { "accel_x", "accel_y", "accel_z", "temp" }, *use[] = { "anglvel_x", "anglvel_y", "anglvel_z" }; char f[64];
		for (guint i = 0; i < G_N_ELEMENTS(off); i++) { g_snprintf(f, sizeof f, "scan_elements/in_%s_en", off[i]); put(g, f, "0"); }
		for (guint i = 0; i < G_N_ELEMENTS(use); i++) { g_snprintf(f, sizeof f, "scan_elements/in_%s_en", use[i]); ok = ok && put(g, f, "1"); }
		ok = ok && put(g, "scan_elements/in_timestamp_en", "1") && put(g, "buffer/length", "128") && put(g, "buffer/watermark", batch);
		if (ok) { g->fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC); ok = g->fd >= 0 && g_unix_open_pipe(g->stop, O_CLOEXEC, NULL) && put(g, "buffer/enable", "1"); }
		if (!ok) { g_message("gyroscope: %s", g_strerror(errno)); gyro_close(g); return NULL; }
		g->t = g_thread_new("gyro", reader, g); return g;
	}
	return NULL;
}

void gyro_close(Gyro *g)
{
	if (!g) return;
	if (g->t) { if (write(g->stop[1], "", 1) != 1) g_warning("gyroscope: %s", g_strerror(errno)); g_thread_join(g->t); put(g, "buffer/enable", "0"); }
	for (int i = 0; i < 2; i++) if (g->stop[i] >= 0) close(g->stop[i]);
	if (g->fd >= 0) close(g->fd); g_mutex_clear(&g->lock); g_free(g->dir); g_free(g);
}

gboolean gyro_angle(Gyro *g, gint64 t, float a[3])
{
	gboolean ok = FALSE; g_mutex_lock(&g->lock); const guint have = MIN(g->n, RING);
	if (have > 1 && t <= g->r[(g->n - 1) % RING].t && t >= g->r[(g->n - have) % RING].t) {
		guint lo = g->n - have, hi = g->n - 1; while (hi - lo > 1) { const guint m = lo + (hi - lo) / 2; if (g->r[m % RING].t <= t) lo = m; else hi = m; }
		const float k = (double) (t - g->r[lo % RING].t) / (g->r[hi % RING].t - g->r[lo % RING].t);
		for (int i = 0; i < 3; i++) a[i] = g->r[lo % RING].a[i] + k * (g->r[hi % RING].a[i] - g->r[lo % RING].a[i]); ok = TRUE;
	}
	g_mutex_unlock(&g->lock); return ok;
}
