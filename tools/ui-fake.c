/* tools/ui-shots.sh: a camera that is not there. The interface gets a drawn scene that
 * follows the zoom, focus that settles, and long shots that take their time. */
#include "camera.h"
#include <epoxy/gl.h>
#include <math.h>
#include <stdio.h>
struct _PppCamera { gboolean front, video; double zoom, ev, x, y; gint64 born, focused, shot, rec; int rot; double took; PppDone done; gpointer data; char *path; PppQuick quick; gpointer quick_data; };
static gboolean finish(gpointer p) { PppCamera *c = p; if (c->done) c->done(c->path, NULL, c->took, 8, c->data); c->done = NULL; return G_SOURCE_REMOVE; }
PppCamera *ppp_camera_new(gboolean front, gboolean video, GError **error) { (void) error; PppCamera *c = g_new0(PppCamera, 1); c->front = front; c->video = video; c->zoom = 1; c->x = c->y = .5; c->born = g_get_monotonic_time(); c->rec = -1; return c; }
void ppp_camera_free(PppCamera *c) { g_free(c->path); g_free(c); }
void ppp_camera_set_quick(PppCamera *c, PppQuick fn, gpointer data) { c->quick = fn; c->quick_data = data; }
void ppp_camera_set_drafted(PppCamera *c, PppDrafted fn, gpointer data) { (void) c; (void) fn; (void) data; }
guint ppp_camera_get_sequence(PppCamera *c) { return (g_get_monotonic_time() - c->born) / 33333; }
char *ppp_camera_get_failure(PppCamera *c) { (void) c; return NULL; }
static void box(int w, int h, double z, double x, double y, double s, float r, float g, float b)
{
	int x0 = w / 2 + (x - s) * z * h, y0 = h / 2 + (y - s) * z * h, n = 2 * s * z * h; if (x0 + n < 0 || y0 + n < 0 || x0 > w || y0 > h) return;
	glScissor(MAX(x0, 0), MAX(y0, 0), MIN(x0 + n, w) - MAX(x0, 0), MIN(y0 + n, h) - MAX(y0, 0)); glClearColor(r, g, b, 1); glClear(GL_COLOR_BUFFER_BIT);
}
/* PPP_UI_PICTURE: a P6 file to show instead of the drawn scene */
static gboolean picture(int w, int h, double z)
{
	static GLuint fbo; static int pw, ph; static gboolean tried; GLint into; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &into);
	if (!tried) {
		tried = TRUE; const char *f = g_getenv("PPP_UI_PICTURE"); g_autofree char *d = NULL; gsize n; int at = 0;
		if (!f || !g_file_get_contents(f, &d, &n, NULL) || sscanf(d, "P6 %d %d 255%n", &pw, &ph, &at) < 2 || n < at + 1 + (gsize) pw * ph * 3) return FALSE;
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pw, ph, 0, GL_RGB, GL_UNSIGNED_BYTE, d + at + 1); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0); glBindTexture(GL_TEXTURE_2D, 0);
	}
	if (!fbo) return FALSE;
	double k = MIN((double) pw / w, (double) ph / h) / z; int cw = w * k, ch = h * k, x = (pw - cw) / 2, y = (ph - ch) / 2;
	glDisable(GL_SCISSOR_TEST); glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glBlitFramebuffer(x, y + ch, x + cw, y, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR); glBindFramebuffer(GL_READ_FRAMEBUFFER, into); return TRUE;
}
gboolean ppp_camera_render(PppCamera *c, int w, int h, GError **error)
{
	(void) error; float k = exp2(c->ev) * (c->video ? .9f : 1); double z = c->video ? 1 : c->zoom; if (picture(w, h, z)) return TRUE; glViewport(0, 0, w, h); glDisable(GL_SCISSOR_TEST); glClearColor(.33f * k, .42f * k, .5f * k, 1); glClear(GL_COLOR_BUFFER_BIT); glEnable(GL_SCISSOR_TEST);
	box(w, h, z, 0, -.9, .65, .2f * k, .3f * k, .22f * k);                                /* ground */
	for (int i = -3; i <= 3; i++) box(w, h, z, i * .22, -.12 + .03 * (i & 1), .07, (.5f + .1f * i) * k, .45f * k, (.55f - .1f * i) * k);
	box(w, h, z, 0, .02, .1, .95f * k, .8f * k, .55f * k); box(w, h, z, 0, .02, .035, .15f * k, .15f * k, .2f * k);   /* the subject, in the middle */
	glDisable(GL_SCISSOR_TEST); return TRUE;
}
void ppp_camera_release_gl(PppCamera *c) { (void) c; }
void ppp_camera_focus_at(PppCamera *c, double x, double y) { c->x = x; c->y = y; c->focused = g_get_monotonic_time(); }
void ppp_camera_set_rotation(PppCamera *c, int q) { c->rot = q; }
void ppp_camera_move_lens(PppCamera *c, int p) { (void) c; (void) p; }
PppFocus ppp_camera_get_focus(PppCamera *c) { return g_get_monotonic_time() - c->focused < 400000 ? PPP_FOCUS_SEEKING : PPP_FOCUS_LOCKED; }
void ppp_camera_set_zoom(PppCamera *c, double z) { c->zoom = CLAMP(z, 1, 8); }
void ppp_camera_set_brightness(PppCamera *c, double ev) { c->ev = ev; }
double ppp_camera_get_progress(PppCamera *c) { if (!c->shot) return -1; double p = (g_get_monotonic_time() - c->shot) / 1e6 / c->took; if (p < 1) return p; c->shot = 0; g_idle_add(finish, c); return -1; }
char *ppp_camera_describe(PppCamera *c) { return g_strdup_printf("29 к/с  1/50  ISO 200  фокус 240  рука 0.3  зум %.2f", c->zoom); }
void ppp_camera_shoot(PppCamera *c, const char *path, int orientation, PppMode mode, gboolean raw, PppDone done, gpointer data)
{
	(void) orientation; (void) raw; g_free(c->path); c->path = g_strdup(path); c->done = done; c->data = data; c->took = mode == PPP_MODE_ASTRO ? 70 : mode == PPP_MODE_TRIPOD ? 9 : mode == PPP_MODE_NIGHT ? 6 : 0;
	if (mode == PPP_MODE_PHOTO) g_idle_add(finish, c); else c->shot = g_get_monotonic_time();
}
void ppp_camera_calibrate(PppCamera *c, PppDone done, gpointer data) { g_free(c->path); c->path = g_strdup("готово"); c->done = done; c->data = data; c->took = 3; c->shot = g_get_monotonic_time(); }
int ppp_get_pending(void) { return 0; }
gboolean ppp_camera_record(PppCamera *c, const char *path, int orientation, GError **error) { (void) orientation; (void) error; g_free(c->path); c->path = g_strdup(path); c->rec = g_get_monotonic_time(); return TRUE; }
void ppp_camera_stop_recording(PppCamera *c, PppDone done, gpointer data) { c->rec = -1; c->done = done; c->data = data; g_idle_add(finish, c); }
void ppp_camera_set_steadiness(PppCamera *c, int level) { (void) c; (void) level; }
double ppp_camera_get_recorded(PppCamera *c) { return c->rec < 0 ? -1 : (g_get_monotonic_time() - c->rec) / 1e6; }
const char *ppp_camera_get_trouble(PppCamera *c) { return NULL; }
