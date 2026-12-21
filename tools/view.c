/* The photo or video viewfinder drawn off screen: time per frame, noise, flicker between frames, and a picture. view photo|video OUT.ppm [SLIDE: feign hand movement, 2 SLIDE sensor px per frame [untold]] */
#include "../src/camera-private.h"
int main(int argc, char **argv)
{
	enum { W = 720, H = 960 }; GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); gboolean video = !strcmp(argv[1], "video");
	EGLDisplay d = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, 0, 0); eglInitialize(d, NULL, NULL); eglBindAPI(EGL_OPENGL_ES_API); EGLint a[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE }; EGLContext x = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, a); if (!eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x)) { puts("no GL"); return 1; } puts((const char *) glGetString(GL_RENDERER));
	GLuint t, f; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H); glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	PppCamera *c = ppp_camera_new(FALSE, video, &e); if (!c) { puts(e->message); return 1; } ppp_camera_set_rotation(c, 1); static Model md; md = *c->m; int slide = argc > 3 ? atoi(argv[3]) : 0, told = argc < 5, step = 0, ox0 = md.ox;
	static guint8 p[2][W * H * 4]; guint last = 0, lost = 0; static double lums[400], wj; int nl = 0; double ms = 0, worst = 0; int n = 0; gint64 start = g_get_monotonic_time();
	while (g_get_monotonic_time() - start < 5000000) {
		guint s = ppp_camera_get_sequence(c); if (s == last) { g_usleep(1000); continue; } if (slide) { static const int saw[8] = { 0, 1, 2, 3, 4, 3, 2, 1 }; int was = md.ox; step++; md.ox = ox0 + 2 * slide * saw[step & 7]; g_mutex_lock(&c->lock); c->m = &md; if (told) c->px -= md.ox - was; g_mutex_unlock(&c->lock); }
		gint64 t0 = g_get_monotonic_time(); glBindFramebuffer(GL_FRAMEBUFFER, f); if (!ppp_camera_render(c, W, H, &e)) { puts(e->message); return 1; }
		glFinish(); double q = (g_get_monotonic_time() - t0) / 1e3; if (n > 40) { ms += q; worst = MAX(worst, q); lost += s - last - 1; } last = s; n++; glBindFramebuffer(GL_FRAMEBUFFER, f); if (n > 60) { glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p[n & 1]); double m = 0; int k = 0; for (int q = 1; q < W * H * 4; q += 404, k++) m += p[n & 1][q]; if (nl < 400) { lums[nl] = m / k; if (nl) wj = MAX(wj, fabs(lums[nl] - lums[nl - 1])); nl++; } }
	}
	/* SHOWN: how much the brightness of the whole picture jumps between frames */
	double jump = 0; for (int q = 1; q < nl; q++) jump += fabs(lums[q] - lums[q - 1]); printf("brightness jumps %.2f a frame, worst %.2f\n", jump / MAX(nl - 1, 1), wj);
	double sp = 0, tm = 0; int k = 0; for (int y = 8; y < H - 8; y += 3) for (int x = 8; x < W - 8; x += 3) { int i = 4 * (y * W + x) + 1; double v = 0, u = 0; for (int j = -2; j <= 2; j++) for (int l = -2; l <= 2; l++) { double g = p[0][i + 4 * (j * W + l)]; v += g; u += g * g; } sp += sqrt(MAX(u / 25 - v * v / 625, 0)); tm += abs(p[0][i] - p[1][i]); k++; }
	printf("%s: %.1f ms per frame, worst %.1f, %u of %d frames missed, grain %.2f, change between frames %.2f\n%s\n", argv[1], ms / MAX(n - 41, 1), worst, lost, n, sp / k, tm / k, ppp_camera_describe(c));
	FILE *o = fopen(argv[2], "wb"); fprintf(o, "P6 %d %d 255\n", W, H); for (int y = H - 1; y >= 0; y--) for (int x = 0; x < W; x++) fwrite(p[n & 1] + 4 * (y * W + x), 1, 3, o); fclose(o);
	ppp_camera_release_gl(c); ppp_camera_free(c); return 0;
}
