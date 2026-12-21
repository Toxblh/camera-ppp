/* The photo viewfinder over recorded frames (tools/record.c, full). replay DIR OUT DARK [ref]: DARK is how many times less light to feign (1: as recorded); ref: no averaging and no feigned noise, the truth to compare with */
#include "../src/camera.c"
#ifdef OLD
#define STEP
#else
#define STEP c->step = k ? hypotf(x - c->px, y - c->py) : 0;
#endif
static float gauss(void) { static guint32 s = 1; float a = 0; for (int i = 0; i < 6; i++) { s = s * 1664525u + 1013904223u; a += (s >> 8) / 16777216.f; } return (a - 3) * 1.4142f; }
int main(int argc, char **argv)
{
	enum { W = 720, H = 960 }; float dark = atof(argv[3]); gboolean ref = argc > 4; GError *e = NULL; g_autofree char *q = g_strdup_printf("%s/full.txt", argv[1]), *r = g_strdup_printf("%s/full.raw", argv[1]); FILE *t = fopen(q, "r"), *f = fopen(r, "rb");
	EGLDisplay d = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, 0, 0); eglInitialize(d, NULL, NULL); eglBindAPI(EGL_OPENGL_ES_API); EGLint a[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE }; eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, a));
	GLuint tx, fb, raw; glGenTextures(1, &tx); glBindTexture(GL_TEXTURE_2D, tx); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H); glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tx, 0);
	PppCamera *c = g_new0(PppCamera, 1); g_mutex_init(&c->lock); c->m = &MODELS[0]; c->w = 4208; c->h = 3120; c->rot = 1; c->zoom = 1; c->nheld = 1; c->vfd = c->sfd = c->lfd = c->pfd = -1;
	glGenTextures(1, &raw); glBindTexture(GL_TEXTURE_2D, raw); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG8, c->w, c->h); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); c->tex[0] = raw;
	size_t n = (size_t) c->w * c->h; guint16 *in = g_malloc(n * 2); guint8 *up = g_malloc(n * 2), *px = g_malloc(W * H * 4); char line[400]; if (!fgets(line, sizeof line, t)) return 1; float rg = 0, bg = 0, white = 0, level = 0;
	for (int k = 0; fgets(line, sizeof line, t) && fread(in, 2, n, f) == n; k++) {
		float us, gain, x, y, sp, l[2], w, lv, mean; sscanf(line, "%*u us %f gain %f settle %*d px %f %f speed %f light %f %f white %f level %f mean %f", &us, &gain, &x, &y, &sp, l, l + 1, &w, &lv, &mean);
		float g = dark > 1 ? 16 : gain, k8 = dark > 1 ? 16 / gain / dark : 1; for (size_t i = 0; i < n; i++) { float v = (in[i] - 62.8f) * .25f * k8; if (dark > 1 && !ref) v += gauss() * sqrtf(MAX(.045f * g * v, 0) + .3f + .02f * g * g); int z = CLAMP(lrintf((v + 15.7f) * 4), 0, 1023); up[2 * i] = z >> 2; up[2 * i + 1] = z << 6; }
		if (!k) { rg = l[0]; bg = l[1]; white = w; level = lv; } c->rg = rg; c->bg = bg; c->white = white * k8; c->level = mean * k8; c->b[0].mean = mean * k8; c->b[0].gain = g; STEP c->px = x; c->py = y; c->speed = sp; if (ref) c->hw = 0; (void) level;
		glBindTexture(GL_TEXTURE_2D, raw); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->w, c->h, GL_RG, GL_UNSIGNED_BYTE, up); glBindFramebuffer(GL_FRAMEBUFFER, fb); if (!ppp_camera_render(c, W, H, &e)) { puts(e->message); return 1; } glFinish(); glBindFramebuffer(GL_FRAMEBUFFER, fb); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
		g_autofree char *o = g_strdup_printf("%s-%02d.ppm", argv[2], k); FILE *h = fopen(o, "wb"); fprintf(h, "P6 %d %d 255\n", W, H); for (int j = H - 1; j >= 0; j--) for (int i = 0; i < W; i++) fwrite(px + 4 * (j * W + i), 1, 3, h); fclose(h);
	}
	return 0;
}
