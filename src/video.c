/* Video: the ISP does the picture in hardware (black level, lens, white balance,
 * demosaic, matrix, tone curve), scaled to a canvas larger than the film.
 *
 * Stabilisation: movement between frames is measured on a grid of blocks (shift and
 * roll). The sensor needs nearly the whole frame time to read its rows, so every row
 * has its own camera position; the GPU undoes it row by row ("jelly") together with
 * the shake and writes the 1920x1080 film frame for the hardware encoder.
 *
 * While filming the gyroscope says how the phone turned, at any moment and in the dark; what it does not feel, the shift of the
 * phone and its own drift, is slow and comes from the picture. Without it, or when it contradicts the picture, the picture does alone. */
#include "camera-private.h"
#include "calib.h"
#include "steady.h"
#include "gyro.h"
#include <linux/rkisp1-config.h>
#include <sys/statvfs.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>

#define FW 1920
#define FH 1080
#define NB 22
#define AHEAD 12                 /* frames the film looks into the future: 0.4 s */
#define HIST 64
#define NP 3
#define ROWS 9                   /* the camera's pose is known at so many heights of the canvas */
#define GYRO_LATE 5500           /* us: the gyroscope's own filter; measured with both cameras, at 20 and 30 ms of exposure */
#define META V4L2_BUF_TYPE_META_OUTPUT
#define K_TONE 2.f               /* raw value 1/K_TONE is what the photo calls white; the stop above it rolls off softly, a burnt out lamp is just about white */
#define BRIGHT .48f              /* raw value the lights of the scene, its 98th percentile, are exposed for: as bright as the photo */

struct Video {
	int flat, pedestal, noflt, dpf, sum, summed, skip; guint32 *acc; char *sumto; /* experiment: averages of many frames under other ISP settings, tools/isp-sum.c */
	int dump, dumped; guint8 *shot[16]; /* experiment: full ISP frames for tools/isp-photo.c */
	struct { guint8 *map; size_t len; int fd; guint n; } b[NB]; int nb, held[2], nheld;
	/* camera path: x, y in canvas px, roll in radians; index is the frame number % HIST */
	float bright[HIST]; /* the same for brightness: log of all that exposure, gain and lamps did to it since the start */
	float path[HIST][3], soft[3]; gint64 stamp[HIST]; guint n; float rho; int level; float left_over; /* of the noise, for the film filter */
	/* the gyroscope, while filming: how the phone had turned at the middle of a frame (when), averaged over its rows as the picture's
	 * measure is, for the frames gy0..gy1; the rest is what the picture saw besides; cam: path with both */
	Gyro *gyro; gint64 boot; long long when[HIST]; float turn[HIST][3], rest[HIST][3], cam[HIST][3], drift[3], trust, was[2][2], kk[2], bb[2], ee[2]; guint gy0, gy1, guided; int agreed; float hold[4]; gboolean steered; float blocks;
	guint8 *lum[2][2]; float vel[3]; int fifo[NB], nfifo, lent; /* 1 + the viewfinder's buffer that the film thread returns */ gboolean stopping; gint ending; GAsyncQueue *jobs; struct Encoder *enc; GThread *filmer, *film_thread;
	struct rkisp1_params_cfg *par[NP]; size_t plen; gboolean pbusy[NP]; gboolean pon;
	guint8 lin[256]; float linf[256];
	gboolean pvalid; float blackgain;   /* the gain the ISP's black level was set for */ float trg, tbg; /* the light as it is measured, averaged; c->rg and bg follow it, see whiten() */
	/* contrast focus: sharpness to be kept and as it is, for how many frames a loss must last, the picture's place then; the glide:
	 * its way (0: none), the second one, the target (0: not known yet), where it began, what it has seen; the lens in the last two frames */
	float sharp, now, best, plain, spot[2]; int patience, seek, target, from, steps, lens[2], nseen; gboolean back, astray; struct { float s; int at; } seen[192];
	/* recording */
	GstElement *pipe, *src; gint64 rec0; guint64 frames, lost; char *file; PppDone done; gpointer data; int orient;
	/* GL */
	guint ty[NB], tuv[NB], prog, vao; EGLImage iy[NB], iuv[NB]; gboolean gl;
};

static float curve(float x)
{
	float l = MAX(x * K_TONE, 1e-4f), t = CLAMP((log2f(l) + 12) * 10, 0, 159.9f); int i = t; t -= i; float v = exp2f(CAL_TONE[i] + t * (CAL_TONE[i + 1] - CAL_TONE[i]) + .25f * (log2f(l) + 1));
	v = v > .8f ? .8f + .2f * (1 - expf((.8f - v) * 4)) : v; return CLAMP(v <= .0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - .055f, 0, 1);
}

/* The curve works on red, green and blue apart and makes colours stronger already, some 10 to 30 % over the photo: enough of that by
 * day. At high gain the noise has more colour than the scene, so there it is held back. */
static void film_color(PppCamera *c, float m[9], float g[3])
{
	float a[9]; static const float Y[3] = { .2126f, .7152f, .0722f }; const float s = 1 - .3f * CLAMP((c->gain - 4) / 12, 0.f, 1.f); c->m->eng->color(c->rg, c->bg, a, g);
	for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) { float l = Y[0] * a[k] + Y[1] * a[3 + k] + Y[2] * a[6 + k]; m[3 * i + k] = l + s * (a[3 * i + k] - l); }
}
/* ---- ISP parameters ---- */
static void params(PppCamera *c, gboolean all)
{
	Video *v = c->v; if (c->pfd < 0) return;
	for (;;) { struct v4l2_buffer b = { .type = META, .memory = V4L2_MEMORY_MMAP }; if (!v->pon || ioctl(c->pfd, VIDIOC_DQBUF, &b)) break; v->pbusy[b.index] = FALSE; }
	int i = 0; while (i < NP && v->pbusy[i]) i++; if (i == NP) return;
	struct rkisp1_params_cfg *p = v->par[i]; memset(p, 0, sizeof *p); float m[9], g[3]; film_color(c, m, g);
	if (v->flat) { g[0] = g[1] = g[2] = 1; for (int k = 0; k < 9; k++) m[k] = k % 4 == 0; }
	guint32 mods = RKISP1_CIF_ISP_MODULE_AWB_GAIN | RKISP1_CIF_ISP_MODULE_CTK | RKISP1_CIF_ISP_MODULE_BLS;
	{ float o[4]; int b[4]; c->m->eng->black_sites(c->gain, o); for (int k = 0; k < 4; k++) b[k] = lrintf((c->m->eng->black10 + o[k]) * 4) - v->pedestal; p->others.bls_config.fixed_val = (struct rkisp1_cif_isp_bls_fixed_val) { .r = b[0], .gr = b[1], .gb = b[2], .b = b[3] }; v->blackgain = c->gain; }
	p->others.awb_gain_config = (struct rkisp1_cif_isp_awb_gain_config) { .gain_red = MIN(lrintf(g[0] * 256), 1023), .gain_green_r = 256, .gain_green_b = 256, .gain_blue = MIN(lrintf(g[2] * 256), 1023) };
	for (int k = 0; k < 9; k++) p->others.ctk_config.coeff[k / 3][k % 3] = (guint16) (lrintf(CLAMP(m[k], -7.9f, 7.9f) * 128)) & 0x7ff;
	if (all) {
		mods |= RKISP1_CIF_ISP_MODULE_LSC | RKISP1_CIF_ISP_MODULE_GOC | RKISP1_CIF_ISP_MODULE_FLT | RKISP1_CIF_ISP_MODULE_DPCC;
		struct rkisp1_cif_isp_lsc_config *l = &p->others.lsc_config; l->config_width = c->w; l->config_height = c->h;
		for (int y = 0; y < 17; y++) for (int x = 0; x < 17; x++) { l->r_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(0)[y * 17 + x] * 1024), 4095); l->gr_data_tbl[y][x] = l->gb_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(1)[y * 17 + x] * 1024), 4095); l->b_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(2)[y * 17 + x] * 1024), 4095); }
		for (int k = 0; k < 8; k++) { l->x_size_tbl[k] = c->w * (k + 1) / 16 - c->w * k / 16; l->y_size_tbl[k] = c->h * (k + 1) / 16 - c->h * k / 16; l->x_grad_tbl[k] = lrint(32768. / l->x_size_tbl[k]); l->y_grad_tbl[k] = lrint(32768. / l->y_size_tbl[k]); }
		const gboolean plain = v->flat || g_getenv("PPP_ISP_PLAIN") != NULL;
		static const int seg[16] = { 64, 64, 64, 64, 128, 128, 128, 128, 256, 256, 256, 512, 512, 512, 512, 512 }; int x = 0; p->others.goc_config.mode = 0;
		for (int k = 0; k < 17; k++) { p->others.goc_config.gamma_y[k] = lrintf((v->flat ? sqrtf(MIN(x / 4095.f, 1)) : curve(MIN(x / 4095.f, 1))) * 1023); if (k < 16) x += seg[k]; }
		p->others.flt_config = (struct rkisp1_cif_isp_flt_config) { .mode = 1, .grn_stage1 = 4, .chr_h_mode = 3, .chr_v_mode = 3, .thresh_bl0 = 18, .thresh_bl1 = 32, .thresh_sh0 = 40, .thresh_sh1 = 60, .lum_weight = 0x00022040, .fac_sh1 = 0x12, .fac_sh0 = 0x0f, .fac_mid = 0x0b, .fac_bl0 = 0x06, .fac_bl1 = 0x02 };
		if (plain) { struct rkisp1_cif_isp_flt_config *f = &p->others.flt_config; f->thresh_bl0 = f->thresh_bl1 = f->thresh_sh0 = f->thresh_sh1 = 0; f->fac_sh1 = f->fac_sh0 = f->fac_mid = f->fac_bl0 = f->fac_bl1 = 0x10; f->grn_stage1 = 0; f->chr_h_mode = f->chr_v_mode = 0; }
		struct rkisp1_cif_isp_dpcc_config *d = &p->others.dpcc_config; d->mode = RKISP1_CIF_ISP_DPCC_MODE_STAGE1_ENABLE; d->output_mode = 3;
		/* a pixel is bad when any of the sets says so: a careful one with all tests, and two sharp ones for lone dots. Their green
		 * halves use a single test each, lines and peaks: that finds the phase detection pixels, which all tests together miss (tools/dpcc.c) */
		d->methods[0] = (struct rkisp1_cif_isp_dpcc_methods_config) { .method = 0x1f1f, .line_thresh = 0x0808, .line_mad_fac = 0x0404, .pg_fac = 0x0808, .rnd_thresh = 0x0a0a, .rg_fac = 0x2020 };
		d->methods[1] = (struct rkisp1_cif_isp_dpcc_methods_config) { .method = 0x0702, .line_thresh = 0x0c04, .line_mad_fac = 0x0602, .pg_fac = 0x0505, .rnd_thresh = 0x0808, .rg_fac = 0x2020 };
		d->methods[2] = d->methods[1]; d->methods[2].method = 0x0701; d->methods[2].pg_fac = 0x0504; d->set_use = 7; d->ro_limits = 0x5; d->rnd_offs = 0xa;
		const char *t = g_getenv("PPP_DPCC"); /* mode of the third set for the scorer: green line/mad, peak */
		unsigned q[8]; if (t && sscanf(t, "%x %x %x %x %x %x %x %x", q, q + 1, q + 2, q + 3, q + 4, q + 5, q + 6, q + 7) == 8) {
			d->set_use = q[0]; d->methods[1].method = q[1]; d->methods[1].line_thresh = q[2]; d->methods[1].line_mad_fac = q[3]; d->methods[1].pg_fac = q[4];
			d->methods[2] = d->methods[1]; d->methods[2].method = q[5]; d->methods[2].pg_fac = q[6]; d->methods[2].rg_fac = q[7];
		}
	}
	if (all && v->dpf) { /* the prefilter on the mosaic: v->dpf is its inverse strength, 64 being libcamera's plain */
		mods |= RKISP1_CIF_ISP_MODULE_DPF | RKISP1_CIF_ISP_MODULE_DPF_STRENGTH; struct rkisp1_cif_isp_dpf_config *d = &p->others.dpf_config; d->gain.mode = RKISP1_CIF_ISP_DPF_GAIN_USAGE_LSC_GAINS;
		memset(d->g_flt.spatial_coeff, 16, 6); memset(d->rb_flt.spatial_coeff, 16, 6); d->g_flt.gr_enable = d->g_flt.gb_enable = d->rb_flt.r_enable = d->rb_flt.b_enable = 1; d->rb_flt.fltsize = RKISP1_CIF_ISP_DPF_RB_FILTERSIZE_13x9;
		for (int k = 0; k < RKISP1_CIF_ISP_DPF_MAX_NLF_COEFFS; k++) d->nll.coeff[k] = 1023; d->nll.scale_mode = RKISP1_CIF_ISP_NLL_SCALE_LINEAR; p->others.dpf_strength_config = (struct rkisp1_cif_isp_dpf_strength_config) { v->dpf, v->dpf, v->dpf };
	}
	p->module_en_update = p->module_ens = p->module_cfg_update = mods;
	if (all && v->acc) { p->module_en_update |= RKISP1_CIF_ISP_MODULE_FLT | RKISP1_CIF_ISP_MODULE_DPF; if (v->noflt) { p->module_ens &= ~RKISP1_CIF_ISP_MODULE_FLT; p->module_cfg_update &= ~RKISP1_CIF_ISP_MODULE_FLT; } }
	struct v4l2_buffer b = { .index = i, .type = META, .memory = V4L2_MEMORY_MMAP, .bytesused = sizeof *p }; if (!ioctl(c->pfd, VIDIOC_QBUF, &b)) v->pbusy[i] = TRUE; else g_warning("isp parameters: %s", g_strerror(errno));
}

static gboolean give(PppCamera *c, int i)
{ struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; return ioctl(c->vfd, VIDIOC_QBUF, &b) == 0; }

gboolean ppp_video_start(PppCamera *c, GError **error)
{
	Video *v = c->v = g_new0(Video, 1); v->orient = 1; v->level = c->steadiness; v->rho = c->line_us * c->h * (c->rate ? c->rate : 30) / 1e6f; for (int i = 0; i < 4; i++) v->lum[i / 2][i % 2] = g_malloc0((size_t) c->m->sw * c->m->sh / 16);
	for (int i = 0; i < 256; i++) { float y = CLAMP((i - 16) / 219.f, 0, 1), lo = 0, hi = 1; for (int k = 0; k < 18; k++) { float mid = (lo + hi) / 2; if (curve(mid) < y) lo = mid; else hi = mid; } v->linf[i] = lo; }
	struct v4l2_format f = { .type = CAPTURE }; f.fmt.pix_mp.width = c->m->sw; f.fmt.pix_mp.height = c->m->sh; f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12; f.fmt.pix_mp.num_planes = 1;
	if (ioctl(c->vfd, VIDIOC_S_FMT, &f)) FAIL("Камера занята другим приложением");
	if ((int) f.fmt.pix_mp.width != c->m->sw || f.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_NV12) { errno = EINVAL; FAIL("ISP не даёт кадр %dx%d", c->m->sw, c->m->sh); }
	c->stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
	if (c->pfd >= 0) {
		/* libcamera may have left the node in its extensible format */
		struct v4l2_format mf = { .type = META }; mf.fmt.meta.dataformat = V4L2_META_FMT_RK_ISP1_PARAMS; if (ioctl(c->pfd, VIDIOC_S_FMT, &mf)) FAIL("ISP не принимает настройки");
		struct v4l2_requestbuffers r = { .count = NP, .type = META, .memory = V4L2_MEMORY_MMAP }; if (ioctl(c->pfd, VIDIOC_REQBUFS, &r)) FAIL("ISP не принимает настройки");
		for (int i = 0; i < NP; i++) { struct v4l2_buffer b = { .index = i, .type = META, .memory = V4L2_MEMORY_MMAP }; if (ioctl(c->pfd, VIDIOC_QUERYBUF, &b)) FAIL("ISP не принимает настройки"); v->plen = b.length; v->par[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->pfd, b.m.offset); if (v->par[i] == MAP_FAILED) { v->par[i] = NULL; FAIL("ISP не принимает настройки"); } }
		params(c, TRUE); int t = META; if (ioctl(c->pfd, VIDIOC_STREAMON, &t)) FAIL("ISP не принимает настройки"); v->pon = TRUE; fcntl(c->pfd, F_SETFL, O_NONBLOCK);
	}
	struct v4l2_requestbuffers r = { .count = NB, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP }; if (ioctl(c->vfd, VIDIOC_REQBUFS, &r)) FAIL("Не хватило памяти для буферов камеры"); v->nb = MIN(r.count, NB);
	for (int i = 0; i < v->nb; i++) {
		struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; struct v4l2_exportbuffer e = { .type = CAPTURE, .index = i, .flags = O_RDWR | O_CLOEXEC };
		if (ioctl(c->vfd, VIDIOC_QUERYBUF, &b) || ioctl(c->vfd, VIDIOC_EXPBUF, &e)) FAIL("Буферы камеры недоступны");
		v->b[i].len = p.length; v->b[i].fd = e.fd; v->b[i].map = mmap(NULL, p.length, PROT_READ, MAP_SHARED, c->vfd, p.m.mem_offset); if (v->b[i].map == MAP_FAILED) { v->b[i].map = NULL; FAIL("Буферы камеры недоступны"); } if (!give(c, i)) FAIL("Буферы камеры недоступны");
	}
	int t = CAPTURE; if (ioctl(c->vfd, VIDIOC_STREAMON, &t)) FAIL("Поток камеры не запустился"); return TRUE;
}

/* ---- per frame ---- */
typedef struct { float p[ROWS][3], win[2]; } Warp;             /* camera against film at ROWS heights of the canvas, top to bottom; window, canvas px */
static const float CROP[3] = { 1, .90f, .80f };                /* part of the canvas that is filmed: off, standard, strong */

/* the sensor's noise at film brightness i, of 255 */
static float rough(const PppCamera *c, float gain, int i)
{
	const float *l = c->v->linf; i = CLAMP(i, 20, 212); /* the tone curve ends at 220, beyond it any difference would pass for noise */ return 8 / MAX(l[i + 4] - l[i - 4], 1e-5f) * sqrtf(c->m->eng->noise * (c->plain ? 2 : 1) * gain * l[i] * 239 + NOISE_FLOOR(c, gain)) / 239;
}
/* How much of that is left in averages of 4x4 pixels depends on the ISP, the scaler and the sensor's own filter: it is measured.
 * The middle one of many differences between two frames, so people walking by do not count. 2.1: to the scale the film filter wants */
static void leftover(PppCamera *c, const guint8 *p, const guint8 *q, int w, int h, const float d[3])
{
	Video *v = c->v; int hist[256] = { 0 }, n = 0, a = 0, k = 0; const int dx = lrintf(d[0] / 4), dy = lrintf(d[1] / 4); float inv[256]; for (int i = 0; i < 256; i++) inv[i] = 100 / rough(c, c->gain, i);
	for (int y = MAX(4, 4 - dy); y < MIN(h, h - dy) - 4; y += 8) for (int x = MAX(4, 4 - dx); x < MIN(w, w - dx) - 4; x += 8) { int o = p[y * w + x], e = ABS(q[(y + dy) * w + x + dx] - o); if (o < 20 || o > 212) continue; int b = e * inv[o]; hist[MIN(b, 255)]++; n++; }
	if (n < 200) return; while (k < 255 && (a += hist[k]) < n / 2) k++;
	float now = CLAMP((k + .5f) / 100 * 1.4826f * 2.1f, .1f, 3.f); v->left_over += (v->left_over ? .1f : 1) * (now - v->left_over);
}
/* By how much all has become brighter since the last frame, log: exposure and gain move in steps and sometimes reach the sensor a
 * frame apart, lamps pulse. Things that moved or are burnt out do not count. */
static float brighter(const Video *v, const guint8 *p, const guint8 *q, int w, int h, const float d[3])
{
	int hist[256] = { 0 }, n = 0, a = 0, k = 0; const int dx = lrintf(d[0] / 4), dy = lrintf(d[1] / 4); float sum[2] = { 0 }, l[256]; for (int i = 0; i < 256; i++) l[i] = log2f(MAX(v->linf[i], 1e-4f));
	for (int pass = 0; pass < 2; pass++) {
		for (int y = MAX(4, 4 - dy); y < MIN(h, h - dy) - 4; y += 8) for (int x = MAX(4, 4 - dx); x < MIN(w, w - dx) - 4; x += 8) {
			const int o = p[y * w + x], e = q[(y + dy) * w + x + dx]; if (o < 28 || o > 215 || e < 28 || e > 215) continue; const int b = CLAMP(lrintf(128 + 32 * (l[e] - l[o])), 0, 255);
			if (!pass) { hist[b]++; n++; } else if (ABS(b - k) <= 6) { sum[0] += v->linf[o]; sum[1] += v->linf[e]; }
		}
		if (n < 150) return 0; if (!pass) while (k < 255 && (a += hist[k]) < n / 2) k++;
	}
	return sum[0] > 0 ? logf(sum[1] / sum[0]) : 0;
}
/* the phone's turning up to the time t (boottime, ns) as movement of the picture: canvas px and roll. 1.12 um: a pixel of either sensor */
static gboolean turned(const PppCamera *c, gint64 t, float r[3])
{
	const Model *m = c->m; const float f = m->focal * 10 / 1.12f * m->sw / m->w, s = m->front ? 1 : -1; float a[3];
	if (!c->v->gyro || c->v->trust <= 0 || !gyro_angle(c->v->gyro, t, a)) return FALSE; r[0] = -f * a[0]; r[1] = s * f * a[1]; r[2] = s * a[2]; return TRUE;
}
/* Does the gyroscope speak of the same movement as the picture? Compared is how the speed changes from frame to frame, so its drift
 * and the phone's shift do not matter: b by the gyroscope, a by the picture, a = b if all is right. Next to nothing or the opposite over a
 * second, more than the picture's errors explain, and in a hand, not on a table: other signs or other time than on our phone, it is left alone for this film. */
static void agree(Video *v, const float d[3], const float g[3], float t)
{
	for (int i = 0; i < 2; i++) { const float a = d[i] / t - v->was[0][i], b = g[i] / t - v->was[1][i]; v->was[0][i] = d[i] / t; v->was[1][i] = g[i] / t; if (!v->agreed) continue; v->kk[i] += (a * b - v->kk[i]) / 30; v->bb[i] += (b * b - v->bb[i]) / 30; v->ee[i] += ((a - b) * (a - b) - v->ee[i]) / 30; }
	if (++v->agreed > 15 && v->trust == 1) for (int i = 0; i < 2; i++) { const float o = v->bb[i] - v->kk[i]; if (v->bb[i] > .1f && v->kk[i] < .25f * v->bb[i] && o * o * 60 > 16 * v->ee[i] * v->bb[i]) { v->trust = .9f; g_message("gyroscope: not what the picture shows (%c: %.2f of %.2f), not used", 'x' + i, v->kk[i], v->bb[i]); break; } }
}
/* shift and roll of the picture since the last frame */
static void steady(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; const int W4 = c->m->sw / 4, H4 = c->m->sh / 4, W8 = W4 / 2, H8 = H4 / 2; guint8 row[4352]; int cur = v->n & 1; guint8 *q4 = v->lum[cur][0], *q8 = v->lum[cur][1], *p4 = v->lum[!cur][0], *p8 = v->lum[!cur][1];
	for (int j = 0; j < H4; j++) { memcpy(row, y + (size_t) (j * 4 + 1) * stride, W4 * 4); guint8 *o = q4 + j * W4; for (int i = 0; i < W4; i++) o[i] = (row[4 * i] + row[4 * i + 1] + row[4 * i + 2] + row[4 * i + 3] + 2) >> 2; }
	for (int j = 0; j < H8; j++) { const guint8 *s = q4 + 2 * j * W4, *t = s + W4; guint8 *o = q8 + j * W8; for (int i = 0; i < W8; i++) o[i] = (s[2 * i] + s[2 * i + 1] + t[2 * i] + t[2 * i + 1] + 2) >> 2; }
	guint n = ++v->n; float d[3] = { 0 }, up = 0, g0[3], g[3]; v->when[n % HIST] = c->last * 1000 + v->boot - (gint64) ((c->line_us * c->h + c->us) / 2 - GYRO_LATE) * 1000;
	const gboolean known = v->pvalid && turned(c, v->when[(n - 1) % HIST], g0) && turned(c, v->when[n % HIST], g); if (known) for (int a = 0; a < 3; a++) { g[a] -= g0[a]; if (!v->steered) v->drift[a] = v->vel[a] - g[a]; v->vel[a] = g[a] + v->drift[a]; } v->steered |= known;
	if (v->pvalid) {
		const int seen = steady_motion(p4, p8, q4, q8, W4, H4, v->vel, known, d); v->blocks += .1f * (seen - v->blocks); if (known && seen) agree(v, d, g, MAX((v->when[n % HIST] - v->when[(n - 1) % HIST]) / 33.3e6f, .3f)); /* a dropped frame doubles the drift */
		if (known && seen) for (int a = 0; a < 3; a++) v->drift[a] += .3f * (d[a] - v->vel[a]);
		/* nothing to see: the gyroscope's drift, up to 5 px a frame, must not pass for a movement, so of it only what is quicker than a second */
		if (known && !seen) for (int a = 0; a < 3; a++) v->drift[a] -= .05f * (g[a] + v->drift[a]);
		leftover(c, p4, q4, W4, H4, d); up = brighter(v, p4, q4, W4, H4, d);
	}
	v->bright[n % HIST] = v->bright[(n - 1) % HIST] + up; if (g_getenv("PPP_LEVELS")) g_message("level %u: %+.4f, exposure %.0f x%.2f, set %.0f x%.2f, settle %d", n, up, c->us, c->gain, c->tus, c->tgain, c->settle); if (g_getenv("PPP_MOTION")) printf("f %" G_GINT64_FORMAT " %.0f %.3f %.3f %.6f\n", c->last, c->us, d[0], d[1], d[2]);
	v->pvalid = TRUE; const float *old = v->path[(n - 1) % HIST]; float *P = v->path[n % HIST]; for (int a = 0; a < 3; a++) { v->vel[a] = d[a]; P[a] = old[a] + d[a]; }
	c->speed += .2f * (hypotf(d[0], d[1]) / 33 - c->speed);
}
static void room(const PppCamera *c, float r[3])
{
	float k = CROP[c->v->level]; r[0] = c->m->sw * (1 - k) / 2 - 3; r[2] = MIN(.035f, (1 - k) * .16f); r[1] = (c->m->sh - c->m->sw * k * FH / FW) / 2 - 3; r[0] = MAX(r[0] - r[2] * c->m->sw * k * .28f, 1); r[1] = MAX(r[1] - r[2] * c->m->sw * k * .5f, 1); r[1] = MIN(r[1], r[0] * 1.6f);
}
/* the pose down the rows of frame n on a path that is known frame by frame */
static void warp(const PppCamera *c, const float (*path)[3], guint n, const float S[3], gboolean next, Warp *w)
{
	const Video *v = c->v; float k = CROP[v->level]; w->win[0] = c->m->sw * k; w->win[1] = w->win[0] * FH / FW; memset(w->p, 0, sizeof w->p); if (!v->level) return;
	const float *p = path[(n - 1) % HIST], *q = path[n % HIST], *r = path[(n + 1) % HIST];
	for (int i = 0; i < ROWS; i++) { const float t = ((float) i / (ROWS - 1) - .5f) * v->rho; for (int a = 0; a < 3; a++) w->p[i][a] = q[a] + (t < 0 ? (q[a] - p[a]) * t : ((next ? r[a] : 2 * q[a] - p[a]) - q[a]) * t) - S[a]; }
}
/* the frames that the gyroscope has covered by now, and the path of picture and gyroscope together */
static void fuse(PppCamera *c, guint first)
{
	Video *v = c->v; const gint64 read = c->line_us * c->h * 1000; if (v->trust > 0 && v->trust < 1) v->trust = MAX(v->trust - .1f, 0);
	while (v->gyro && v->gy1 < v->n) {
		const guint m = v->gy1 + 1; float s[3] = { 0 }, g[3]; int k = 0; for (; k < ROWS; k++) { if (!turned(c, v->when[m % HIST] + (k - ROWS / 2) * read * 21 / 200, g)) break; for (int a = 0; a < 3; a++) s[a] += g[a] / ROWS; } /* blocks lie within the middle .84 */
		if (k == ROWS) memcpy(v->turn[m % HIST], s, sizeof s); else if (v->n - m > 6) v->gy0 = m + 1; else break; /* it is late, or was not there */
		v->gy1 = m;
	}
	/* slower than so many frames the picture is right, faster the gyroscope. In good light both are equally good at 6 Hz: a hand
	 * shifts the phone as well as it turns it. Where the picture finds little to hold on to it errs more, up to 3 frames */
	const float slow = CLAMP(40 / (v->blocks + 1), 1, 3);
	for (guint m = first; m <= v->n; m++) {
		const float *p = v->path[m % HIST], *t = v->turn[m % HIST]; float *r = v->rest[m % HIST], *o = v->cam[m % HIST]; memcpy(o, p, sizeof v->cam[0]); if (v->trust <= 0 || m < v->gy0 || m > v->gy1) continue;
		steady_rest((const float (*)[3]) v->path, (const float (*)[3]) v->turn, v->when, HIST, m, MAX(first, v->gy0), v->gy1, slow, r); for (int a = 0; a < 3; a++) o[a] += v->trust * (t[a] + r[a] - p[a]);
	}
}
/* the same as warp for a frame that the gyroscope has seen: the true pose of every row */
static void rows(PppCamera *c, guint n, const float S[3], Warp *w)
{
	Video *v = c->v; if (!v->level || v->trust <= 0 || n <= v->gy0 || n >= v->gy1) return; float g[ROWS][3]; const gint64 read = c->line_us * c->h * 1000;
	for (int i = 0; i < ROWS; i++) if (!turned(c, v->when[n % HIST] + (i - ROWS / 2) * read / (ROWS - 1), g[i])) return; v->guided++;
	const float *p = v->rest[(n - 1) % HIST], *q = v->rest[n % HIST], *r = v->rest[(n + 1) % HIST];
	const float up = (float) read / (v->when[n % HIST] - v->when[(n - 1) % HIST]), down = (float) read / (v->when[(n + 1) % HIST] - v->when[n % HIST]);
	for (int i = 0; i < ROWS; i++) { const float t = (float) i / (ROWS - 1) - .5f; for (int a = 0; a < 3; a++) w->p[i][a] += v->trust * (g[i][a] + q[a] + (t < 0 ? (q[a] - p[a]) * up : (r[a] - q[a]) * down) * t - S[a] - w->p[i][a]); }
}
static void smooth(PppCamera *c, guint n, guint first, guint last, float S[3]) { float lim[3]; room(c, lim); steady_smooth((const float (*)[3]) c->v->cam, HIST, n, first, last, AHEAD, c->v->level == 2 ? 11 : 6, lim, c->v->hold, S); }
/* the viewfinder cannot wait for the future */
static void follow(PppCamera *c)
{
	Video *v = c->v; float lim[3]; room(c, lim); const float *P = v->path[v->n % HIST], g = v->level == 2 ? .035f : .07f;
	for (int a = 0; a < 3; a++) { float e = P[a] - v->soft[a], f = fabsf(e) / lim[a]; v->soft[a] += e * MIN(g + .5f * f * f * f, 1); v->soft[a] = CLAMP(v->soft[a], P[a] - lim[a], P[a] + lim[a]); }
}

/* White balance glides. What is measured wanders with what stands in the frame, by some hundredths, more on a coloured thing; the light
 * itself seldom changes. So a small difference is made up over many seconds, a large one that lasts in some five, in steps nobody sees. */
static void whiten(PppCamera *c)
{
	Video *v = c->v; if (v->trg <= 0) return; const float r = logf(v->trg / c->rg), b = logf(v->tbg / c->bg), d = hypotf(r, b), k = (.004f + .036f * CLAMP((d - .05f) / .05f, 0.f, 1.f)) * (v->filmer ? 1 : 3);
	const gboolean black = fabsf(c->gain / MAX(v->blackgain, .1f) - 1) > .1f; if (d < .01f && !black) return; c->rg *= expf(k * r); c->bg *= expf(k * b); params(c, FALSE);
}
static void measure(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; int hist[256] = { 0 }, n = 0; double roi = 0, mid = 0; int rn = 0, mn = 0; const int w = c->m->sw, h = c->m->sh, rx = c->roix * w, ry = c->roiy * h; guint8 row[4352]; const guint8 *uv = y + (size_t) h * stride; const gboolean light = c->seq % 12 == 1;
	float cells[48 * 64][3]; if (light) memset(cells, 0, sizeof cells);
	for (int j = 24; j < h - 24; j += 32) { memcpy(row, y + (size_t) j * stride, w); for (int i = 24; i < w - 24; i += 8) { hist[row[i]]++; n++; if (ABS(i - rx) < w / 10 && ABS(j - ry) < h / 10) { roi += v->linf[row[i]]; rn++; } if (ABS(2 * i - w) < w / 2 && ABS(2 * j - h) < h / 2) { mid += v->linf[row[i]]; mn++; } } }
	int a = 0, q = 255; while (q > 17 && (a += hist[q]) < n / 50) q--;
	if (light) {
		/* undo tone curve, matrix and gains: back to what the sensor saw */
		float m[9], g[3], d, I[9]; film_color(c, m, g); d = m[0]*(m[4]*m[8]-m[5]*m[7])-m[1]*(m[3]*m[8]-m[5]*m[6])+m[2]*(m[3]*m[7]-m[4]*m[6]);
		I[0]=(m[4]*m[8]-m[5]*m[7])/d; I[1]=(m[2]*m[7]-m[1]*m[8])/d; I[2]=(m[1]*m[5]-m[2]*m[4])/d; I[3]=(m[5]*m[6]-m[3]*m[8])/d; I[4]=(m[0]*m[8]-m[2]*m[6])/d; I[5]=(m[2]*m[3]-m[0]*m[5])/d; I[6]=(m[3]*m[7]-m[4]*m[6])/d; I[7]=(m[1]*m[6]-m[0]*m[7])/d; I[8]=(m[0]*m[4]-m[1]*m[3])/d;
		for (int cy = 1; cy < 48; cy++) { guint8 ruv[4352]; int j = cy * h / 48 & ~1; memcpy(row, y + (size_t) j * stride, w); memcpy(ruv, uv + (size_t) (j / 2) * stride, w);
			for (int cx = 1; cx < 64; cx++) { int i = cx * w / 64 & ~1; float Y = 0, U = 0, V = 0; for (int k = 0; k < 8; k += 2) { Y += row[i + k]; U += ruv[i + k]; V += ruv[i + k + 1]; } Y = (Y / 4 - 16) / 219; U = (U / 4 - 128) / 224; V = (V / 4 - 128) / 224;
				float rgb[3] = { Y + 1.5748f * V, Y - .1873f * U - .4681f * V, Y + 1.8556f * U }; if (rgb[0] > .93f || rgb[1] > .93f || rgb[2] > .93f || Y < .06f) continue; for (int k = 0; k < 3; k++) rgb[k] = v->linf[CLAMP(lrintf(rgb[k] * 219 + 16), 0, 255)];
				float *o = cells[cy * 64 + cx]; int li = cy * 16 / 48 * 17 + cx * 16 / 64; for (int k = 0; k < 3; k++) o[k] = MAX((I[3*k] * rgb[0] + I[3*k+1] * rgb[1] + I[3*k+2] * rgb[2]) / g[k] / c->m->eng->lens_table(k)[li] * 239, 0); } }
		float rg, bg; c->m->eng->scene(c->gain, c->tev); c->m->eng->light_from_cells(cells, &rg, &bg); const gboolean start = c->seq < 60 && !v->filmer; const float s = v->trg <= 0 ? 1 : start ? .7f : .2f; v->trg += s * (rg - v->trg); v->tbg += s * (bg - v->tbg);
		if (start) { c->rg = v->trg; c->bg = v->tbg; params(c, FALSE); } if (g_getenv("PPP_LEVELS")) g_message("light %u: %.4f %.4f, taken %.4f %.4f, centre %.3f of %.3f", v->n, rg, bg, c->rg, c->bg, mid / mn, v->linf[q]);
	}
	if (c->seq >= 60 || v->filmer) whiten(c);
	if (c->settle) return;
	float top = v->linf[MIN(q, 255)], f = BRIGHT / MAX(top, .01f); if (c->tapped && rn) f = CLAMP(.15f / MAX(roi / rn, .004f), f * .4f, f * 2.5f);
	/* against a window: what stands in the middle gets more light, as much as the roll-off of the lights has room for */
	else f = CLAMP(.06f / MAX(mid / mn, .004f), f, f * 1.5f);
	if (f > .85f && f < 1.18f) return; f = powf(CLAMP(f, .3f, 4.f), .6f); if (v->filmer) f = CLAMP(f, .84f, 1.19f); /* so much the film makes a glide of, see glide() */
	float us, gain, ev = CLAMP(c->tev * f, 40.f, 480000.f); ppp_program(c, ev, 30000, &us, &gain); us = MIN(us, 30000); gain = CLAMP(ev / us, PPP_LEAST_GAIN(c), 16); if (fabsf(us * gain / (c->tus * c->tgain) - 1) > .04f) { c->tev = us * gain; ppp_expose(c, us, gain); c->settle = 3; }
}
/* No phase pixels behind the binning: contrast has to do, across and down. In a dim room more than half of it is noise, and a film
 * far out of focus passed for a sharp one: what the plainest of 8x10 cells show is taken off. On the fourth root of light lamps
 * and windows don't outshout the rest, and against its mean exposure may move meanwhile. */
static float contrast(PppCamera *c, const guint8 *y, int stride)
{
	enum { N = 200 }; Video *v = c->v; const int w = c->m->sw, h = c->m->sh, x0 = CLAMP((int) (c->roix * w) - N, 8, w - 2 * N - 8), y0 = CLAMP((int) (c->roiy * h) - 160, 8, h - 328); guint8 row[2 * N]; int l[3][N], root[256]; float cell[80] = { 0 }, s = 0, m = 0, plain = 0; for (int i = 0; i < 256; i++) root[i] = lrintf(1000 * sqrtf(sqrtf(MAX(v->linf[i], v->linf[17]))));
	for (int j = 0; j < 80; j++) {
		int *q = l[j % 3], *q1 = l[(j + 2) % 3], *q2 = l[(j + 1) % 3]; memcpy(row, y + (size_t) (y0 + 4 * j) * stride + x0, sizeof row); for (int i = 0; i < N; i++) m += q[i] = root[row[2 * i]] + root[row[2 * i + 1]];
		if (j > 1) for (int i = 1; i < N - 1; i++) { const int a = 2 * q[i] - q[i - 1] - q[i + 1], b = 2 * q1[i] - q[i] - q2[i]; cell[j / 10 * 10 + i / 20] += a * a + b * b; }
	}
	m /= 80 * N; for (int k = 0; k < 80; k++) s += cell[k] /= (k < 10 ? 8 : 10) * (k % 10 % 9 ? 20 : 19) * m * m * 1e-6f;
	for (int n = 0; n < 9; n++) { int i = 0; for (int k = 1; k < 80; k++) if (cell[k] < cell[i]) i = k; plain = cell[i]; cell[i] = G_MAXFLOAT; }
	s /= 80; v->plain += (v->plain ? .2f : 1) * (plain - v->plain); return MAX(s - v->plain, .05f * s);
}
/* The film shows every move of the lens, so it glides: off one way, back when it gets worse, over the top and a little down behind
 * it, then home to the middle of the top. dir: which way first */
static void seek(PppCamera *c, int dir) { Video *v = c->v; v->seek = dir; v->from = c->fpos; v->target = v->nseen = v->steps = v->best = 0; v->back = v->astray = FALSE; memcpy(v->spot, v->path[v->n % HIST], sizeof v->spot); c->foff = 0; c->fstate = PPP_FOCUS_SEEKING; }
void ppp_video_focus(PppCamera *c) { if (c->v && c->lfd >= 0) { c->v->patience = 20; c->v->plain = 0; seek(c, c->fpos < 280 ? 1 : -1); } }
static void focus(PppCamera *c, const guint8 *y, int stride)
{
	enum { NEAR = 560, FAR = 120, LEG = 120 };
	/* a frame shows the lens where it was sent the frame before (tools/film-focus.c), and the average is another one behind */
	Video *v = c->v; if (c->lfd < 0) return; const int at = v->lens[1] ? v->lens[1] : c->fpos; v->lens[1] = v->lens[0]; v->lens[0] = c->fpos;
	const float s = contrast(c, y, stride), *P = v->path[v->n % HIST]; const gboolean quick = c->tapped || !v->filmer; v->now += ((v->seek ? v->nseen : v->sharp > 0) ? .5f : 1) * (s - v->now);
	if (!v->seek) {
		if (c->tapped && g_get_monotonic_time() > c->tap_until) { c->tapped = FALSE; c->roix = c->roiy = .5f; v->sharp = 0; return; }
		if (v->sharp <= 0) { v->sharp = v->now; v->spot[0] = P[0]; v->spot[1] = P[1]; if (v->patience) return; v->astray = TRUE; v->patience = 6; } /* a camera just opened knows nothing of its focus */
		if (v->now > v->sharp) v->sharp += .1f * (v->now - v->sharp);
		/* Something else in front of the camera, or the same no longer sharp: when that has lasted, and with a quiet hand. */
		if (hypotf(P[0] - v->spot[0], P[1] - v->spot[1]) > c->m->sw / 4) v->astray = TRUE;
		if ((v->astray || v->now < v->sharp * .6f) && c->speed < .1f && !c->settle) c->foff++; else c->foff = MAX(c->foff - 2, 0);
		if (c->foff > v->patience) seek(c, c->fpos < 280 ? 1 : -1); return;
	}
	if (c->speed > .4f && !c->tapped) { v->seek = 0; v->sharp = v->now; v->astray = TRUE; c->fstate = PPP_FOCUS_IDLE; return; }
	const int most = quick ? 12 : 5; if (v->target) {
		const int d = v->target - c->fpos; if (d) { ppp_lens(c, c->fpos + CLAMP(d, -most, most)); return; } if (at != v->target) return;
		/* found again where it was: look less often, do not pump */
		v->patience = abs(v->target - v->from) < 15 ? CLAMP(v->patience * 2, 20, 60) : 20; v->seek = 0; v->astray = v->sharp > 0 && v->now < v->best * .8f; /* somebody only walked by: look again */ if (c->fstate != PPP_FOCUS_FAILED) c->fstate = PPP_FOCUS_LOCKED; return;
	}
	if (!quick && v->nseen && s > 1.8f * v->seen[v->nseen - 1].s && s > v->best) { seek(c, c->fpos < 280 ? 1 : -1); return; } /* so much no lens does: somebody has gone out of the way */
	if (v->nseen < 192) { v->seen[v->nseen].s = v->now; v->seen[v->nseen++].at = at; } v->best = MAX(v->best, v->now);
	const int gone = (at - v->from) * v->seek; const gboolean worse = gone > 0 && v->now < v->best * .85f, dull = !c->tapped && gone > LEG && v->best < v->seen[0].s * 1.15f, end = v->seek > 0 ? c->fpos >= NEAR : c->fpos <= FAR;
	if (!worse && !dull && !end) { ppp_lens(c, CLAMP(c->fpos + v->seek * MIN(2 + v->steps++ / 2, most), FAR, NEAR)); return; }
	float sum = 0, mid = 0, low = v->best; int top = 0; for (int i = 0; i < v->nseen; i++) { low = MIN(low, v->seen[i].s); if (v->seen[i].s >= v->best) top = v->seen[i].at; }
	for (int i = 0; i < v->nseen; i++) if (abs(v->seen[i].at - top) < 40) { const float w = MAX(v->seen[i].s - .8f * v->best, 0); sum += w; mid += w * v->seen[i].at; } /* only this hill: what is behind may be sharp too */
	if (!v->back && (mid / sum - v->from) * v->seek < 15) { v->back = TRUE; v->seek = -v->seek; v->steps = 0; return; }
	const gboolean found = low < .85f * v->best; v->target = found ? lrintf(mid / sum) : v->from; v->sharp = found ? v->best : 0; if (!found && c->tapped) c->fstate = PPP_FOCUS_FAILED;
}

/* Common to viewfinder and film: canvas position of a film pixel, with its row's own camera pose. */
#define WARP_GLSL "uniform vec3 pose[9];uniform vec2 win,size;" \
	"vec2 at(vec2 u){vec2 o=(u-.5)*win;float t=clamp((o.y+pose[4].y)/size.y+.5,0.,1.)*8.;int i=int(min(t,7.));vec3 q=mix(pose[i],pose[i+1],t-float(i));float s=sin(q.z),c=cos(q.z);return (vec2(c*o.x-s*o.y,s*o.x+c*o.y)+q.xy)/size+.5;}"
static void warp_uniforms(guint p, const PppCamera *c, const Warp *w)
{
	glUniform3fv(glGetUniformLocation(p, "pose"), ROWS, w->p[0]); glUniform2fv(glGetUniformLocation(p, "win"), 1, w->win); glUniform2f(glGetUniformLocation(p, "size"), c->m->sw, c->m->sh);
}
static gboolean plane(EGLDisplay d, int fd, int fourcc, int w, int h, int stride, int off, guint *t, EGLImage *im);
/* The film also remembers. The film frame before this one, still lying in its encoder buffer, is moved to where this one
 * looks and mixed in wherever both show the same, judged by averages against the noise expected at that brightness; towards the
 * corners the lens correction makes it twice as large. A place mixed with the share w of its past holds the noise of 1 - w
 * frames, so its next share is 1 / (2 - w): half for a place seen the second time, then 2/3, 3/4 and on up to KEEP, and from the
 * start again where something has moved. Little noise gets a smaller share: with 8 bits a small step to the new frame rounds to none.
 * First pass, half size: colour, and for brightness its share, the average of the past around and how much there is to sharpen:
 * plain interpolation of the past, frame after frame, wears detail off, the more the further from whole pixels. A Catmull-Rom
 * filter is hardly better (error 1.8 and 1.7 instead of 1.9 and 2.0 of 4.2 and 3.0) and takes up to 11 ms more, this 1.3 with all
 * the rest. What enters the past is worked out in highp: with half floats the colour drifts by half a level towards green. */
#define KEEP .9f
#define CLEAN (1.2f / 255)       /* in good light there is nothing to clean: no filter, less heat */
/* The camera's pose changes slowly down the rows: it is worked out at the corners of 32 stripes, not for every pixel. */
#define STRIPES 32
static const char *FVS = "#version 300 es\nprecision highp float;out vec2 u,s,h;uniform vec3 mr,mt;" WARP_GLSL
	"void main(){u=vec2(gl_VertexID&1,float(gl_InstanceID+(gl_VertexID>>1))/32.);s=at(u);vec2 o=(u-.5)*win;h=vec2(mr.x*o.x-mr.y*o.y+mt.x,mr.y*o.x+mr.x*o.y+mt.y)/win+.5;gl_Position=vec4(u*2.-1.,0.,1.);}";
#define TRUST "#version 300 es\nprecision mediump float;in highp vec2 u,s,h;uniform highp sampler2D ty,tuv,py,puv,trust;uniform highp vec2 full,win,size;uniform float keep,glide;uniform float sn[9],lift[9];layout(location=0) out vec4 o;" \
	"float li(float y){float i=min(y*8.,7.99);int n=int(i);return mix(lift[n],lift[n+1],i-float(n));}"
static const char *CFS = TRUST "uniform sampler2D was;layout(location=1) out vec4 t;"
	"void main(){highp vec2 e=.75/full,k=e*win/size,f=vec2(e.x,-e.y),g=vec2(k.x,-k.y);highp vec2 c=keep>0.?(texture(tuv,s+k).rg+texture(tuv,s-k).rg)*.5:texture(tuv,s).rg;"
	"float l=1.;if(glide>0.){l=li(texture(ty,s).r);c=.502+(c-.502)*l;}t=vec4(0.);o=vec4(c,0.,1.);if(keep<=0.||h!=clamp(h,0.,1.))return;"
	"float a=texture(ty,s+k).r+texture(ty,s-k).r+(texture(ty,s+g).r+texture(ty,s-g).r);vec4 b=vec4(texture(py,h+e).r,texture(py,h-e).r,texture(py,h+f).r,texture(py,h-f).r);"
	"a*=l;highp vec2 q=texture(puv,h).rg;vec2 z=abs(c-q);float i=min(a*2.,7.99);int n=int(i);float v=mix(sn[n],sn[n+1],i-float(n))*(1.+2.*dot(s-.5,s-.5));"
	"float m=(b.x+b.y+b.z+b.w)*.25,d=max(abs(a*.25-m),max(z.x,z.y)*.35)/v,w=clamp((1.4-d)/.9,0.,1.)*min(min(keep,1.-.0016/v),1./(2.-texture(was,h).r));"
	"float r=clamp((abs(b.x-b.y)+abs(b.z-b.w))/v-.5,0.,1.);highp vec2 x=h*full*2.;vec2 p=fract(x);t=vec4(w,min(w,.875-.075*r),m,r*(p.x*(1.-p.x)+p.y*(1.-p.y)));o=vec4(mix(c,q,w),0.,1.);}";
static const char *YFS = TRUST
	"void main(){highp float y=texture(ty,s).r;if(glide>0.)y*=li(y);if(keep>0.){highp vec4 w=texture(trust,u);"
	"highp float p=texture(py,h).r;y=mix(y,p+.25*w.a*(p-w.b),w.g);}"
	"o=vec4(y,0.,0.,1.);}";
/* where the film frame before looked: turn and shift from this frame's film to it, canvas px. P: camera path, S: film path */
static void past(const float P[3], const float S[3], const float P0[3], const float S0[3], gboolean steady, float r[3], float t[3])
{
	float q[3], q0[3], d[3]; for (int a = 0; a < 3; a++) { d[a] = P[a] - P0[a]; q[a] = steady ? P[a] - S[a] : 0; q0[a] = steady ? P0[a] - S0[a] : 0; }
	float a = q[2] - d[2] - q0[2], x = q[0] - d[0], y = q[1] - d[1], c = cosf(d[2]), s = sinf(d[2]), u = c * x + s * y - q0[0], w = c * y - s * x - q0[1]; c = cosf(q0[2]); s = sinf(q0[2]);
	r[0] = cosf(a); r[1] = sinf(a); r[2] = 0; t[0] = c * u + s * w; t[1] = c * w - s * u; t[2] = 0;
}
/* What the film frame n lacks to a brightness that glides: the path of brightness smoothed over the frames before and after, log */
static float glide(const Video *v, guint n)
{
	float a = 0, b = 0; for (int k = -18; k <= AHEAD; k++) { if ((k < 0 && (guint) -k >= n) || n + k > v->n) continue; const float w = expf(-k * k / (2 * 5.5f * 5.5f)); a += w * v->bright[(n + k) % HIST]; b += w; }
	return CLAMP(a / b - v->bright[n % HIST], -.3f, .3f);
}
/* the same as factors at nine levels of film brightness; what is burnt out stays white */
static void lift(const Video *v, float g, float f[9])
{
	const float k = expf(g); for (int i = 0; i < 9; i++) { const int y = CLAMP(i * 32, 17, 235); f[i] = i > 7 ? 1 : (16 + 219 * curve(v->linf[y] * k)) / (16 + 219 * curve(v->linf[y])); }
}
/* What noise makes of averages at nine levels of film brightness, 0..1: the sensor's own, through the tone curve, times what is
 * left of it here, see leftover() */
static void grain(const PppCamera *c, float gain, float left, float sn[9])
{
	for (int k = 0; k < 9; k++) sn[k] = MAX(left * rough(c, gain, CLAMP(k * 32, 20, 230)), .6f) / 255;
}
/* The H.264 encoder, driven directly. The GPU draws into its input buffers, nothing is copied. */
#define NF 6
#define NC 6
#define OUT V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
typedef struct Encoder { int fd; int dma[NF]; gboolean busy[NF]; int stride; guint size; guint8 *coded[NC]; size_t clen[NC]; int inside; gboolean on; float share, over, load; int qp; } Encoder;
static void enc_free(Encoder *e)
{
	if (!e) return; int t = OUT; if (e->on) { ioctl(e->fd, VIDIOC_STREAMOFF, &t); t = CAPTURE; ioctl(e->fd, VIDIOC_STREAMOFF, &t); }
	for (int i = 0; i < NC; i++) if (e->coded[i]) munmap(e->coded[i], e->clen[i]); for (int i = 0; i < NF; i++) if (e->dma[i] >= 0) close(e->dma[i]); if (e->fd >= 0) close(e->fd); g_free(e);
}
static gboolean enc_queue_coded(Encoder *e, int i) { struct v4l2_plane p = { .length = e->clen[i] }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; return ioctl(e->fd, VIDIOC_QBUF, &b) == 0; }
/* How coarse the next frame is (QP), after one of so many bytes. The driver's own control makes the frames that begin a group the
 * coarsest: once a second flat walls lost their grain at a blow and got it back within half a second. Here they are finer than the rest,
 * and what needs less than the bit rate at FINEST gets less. bits * 2^(QP / 6) is what a frame asks for, whatever its QP. */
#define BITRATE 17000000
#define FINEST 18
#define FIRST 6                 /* so much finer are the first frames of a group */
static void enc_rate(Encoder *e, gsize bytes, gboolean key)
{
	const float bits = bytes * 8.f; e->over = CLAMP(e->over + bits - e->share, -2 * e->share, 10 * e->share);
	if (!key) { const float c = bits * exp2f(e->qp / 6.f); e->load = e->load > 0 ? (e->load + c) / 2 : c; e->qp = CLAMP(lrintf(6 * log2f(e->load / MAX(e->share - e->over / 15, e->share / 4))), MAX(e->qp - 4, FINEST), MIN(e->qp + 4, 51)); }
	ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_H264_P_FRAME_QP, e->qp); ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_H264_I_FRAME_QP, e->qp - FIRST);
}
static Encoder *enc_new(int bitrate)
{
	Encoder *e = g_new0(Encoder, 1); e->fd = -1; for (int i = 0; i < NF; i++) e->dma[i] = -1; const char *step = "open";
	for (int i = 0; i < 40 && e->fd < 0; i++) { g_autofree char *p = g_strdup_printf("/sys/class/video4linux/video%d/name", i), *n = NULL, *d = g_strdup_printf("/dev/video%d", i); if (g_file_get_contents(p, &n, NULL, NULL) && strstr(n, "enc-h264")) e->fd = open(d, O_RDWR | O_CLOEXEC | O_NONBLOCK); }
	if (e->fd < 0) goto bad;
	struct v4l2_format f = { .type = CAPTURE }; f.fmt.pix_mp.width = FW; f.fmt.pix_mp.height = FH; f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264; f.fmt.pix_mp.num_planes = 1; f.fmt.pix_mp.plane_fmt[0].sizeimage = 2 << 20; step = "coded format"; if (ioctl(e->fd, VIDIOC_S_FMT, &f)) goto bad;
	memset(&f, 0, sizeof f); f.type = OUT; f.fmt.pix_mp.width = FW; f.fmt.pix_mp.height = FH; f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12; f.fmt.pix_mp.num_planes = 1; f.fmt.pix_mp.colorspace = V4L2_COLORSPACE_REC709; f.fmt.pix_mp.ycbcr_enc = V4L2_YCBCR_ENC_709; f.fmt.pix_mp.xfer_func = V4L2_XFER_FUNC_709; f.fmt.pix_mp.quantization = V4L2_QUANTIZATION_LIM_RANGE;
	step = "raw format"; if (ioctl(e->fd, VIDIOC_S_FMT, &f) || f.fmt.pix_mp.height < FH) goto bad; e->stride = f.fmt.pix_mp.plane_fmt[0].bytesperline; e->size = f.fmt.pix_mp.plane_fmt[0].sizeimage;
	struct v4l2_streamparm sp = { .type = OUT }; sp.parm.output.timeperframe = (struct v4l2_fract) { 1, 30 }; ioctl(e->fd, VIDIOC_S_PARM, &sp);
	ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_BITRATE, bitrate); ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 0); ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_GOP_SIZE, 60); ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_H264_LEVEL, V4L2_MPEG_VIDEO_H264_LEVEL_4_0); ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_PREPEND_SPSPPS_TO_IDR, 1);
	e->share = bitrate / 30.f; e->qp = 22; enc_rate(e, 0, TRUE); e->over = 0;
	struct v4l2_requestbuffers q = { .count = NF, .type = OUT, .memory = V4L2_MEMORY_MMAP }; step = "raw buffers"; if (ioctl(e->fd, VIDIOC_REQBUFS, &q) || q.count < NF) goto bad;
	for (int i = 0; i < NF; i++) { struct v4l2_exportbuffer x = { .type = OUT, .index = i, .flags = O_RDWR | O_CLOEXEC }; if (ioctl(e->fd, VIDIOC_EXPBUF, &x)) goto bad; e->dma[i] = x.fd; }
	q = (struct v4l2_requestbuffers) { .count = NC, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP }; step = "coded buffers"; if (ioctl(e->fd, VIDIOC_REQBUFS, &q) || q.count < NC) goto bad;
	for (int i = 0; i < NC; i++) { struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; if (ioctl(e->fd, VIDIOC_QUERYBUF, &b)) goto bad; e->clen[i] = p.length; void *m = mmap(NULL, p.length, PROT_READ, MAP_SHARED, e->fd, p.m.mem_offset); if (m == MAP_FAILED) goto bad; e->coded[i] = m; if (!enc_queue_coded(e, i)) goto bad; }
	int t = OUT; step = "start"; if (ioctl(e->fd, VIDIOC_STREAMON, &t)) goto bad; t = CAPTURE; if (ioctl(e->fd, VIDIOC_STREAMON, &t)) goto bad; e->on = TRUE; return e;
bad:	g_warning("encoder: %s: %s", step, g_strerror(errno)); enc_free(e); return NULL;
}
/* fetch finished pictures and free input buffers; wait up to ms for the first event */
static void enc_drain(Encoder *e, GstAppSrc *src, int ms)
{
	struct pollfd f = { e->fd, POLLIN | POLLOUT, 0 }; if (e->inside) poll(&f, 1, ms);
	for (;;) { struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .type = OUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; if (ioctl(e->fd, VIDIOC_DQBUF, &b)) break; e->busy[b.index] = FALSE; }
	for (;;) {
		struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; if (ioctl(e->fd, VIDIOC_DQBUF, &b)) break; e->inside--;
		if (p.bytesused > p.data_offset && !(b.flags & V4L2_BUF_FLAG_ERROR)) { gsize n = p.bytesused - p.data_offset; GstBuffer *g = gst_buffer_new_allocate(NULL, n, NULL); gst_buffer_fill(g, 0, e->coded[b.index] + p.data_offset, n); GST_BUFFER_PTS(g) = GST_BUFFER_DTS(g) = b.timestamp.tv_sec * GST_SECOND + b.timestamp.tv_usec * GST_USECOND; GST_BUFFER_DURATION(g) = GST_SECOND / 30; if (!(b.flags & V4L2_BUF_FLAG_KEYFRAME)) GST_BUFFER_FLAG_SET(g, GST_BUFFER_FLAG_DELTA_UNIT); gst_app_src_push_buffer(src, g); enc_rate(e, n, b.flags & V4L2_BUF_FLAG_KEYFRAME); }
		else if (b.flags & V4L2_BUF_FLAG_ERROR) enc_rate(e, e->clen[b.index], FALSE); /* did not fit: the next one, a key frame again, must be coarser or none ever fits */
		enc_queue_coded(e, b.index);
	}
}
typedef struct { int buf; Warp w; float P[3], S[3], gain, left, glide; gint64 ts; gboolean end, last; /* end: taken before the stop, nobody waits for a buffer behind it */ } Job;
static gpointer film(gpointer p)
{
	PppCamera *c = p; Video *v = c->v; EGLDisplay d = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL); eglInitialize(d, NULL, NULL); eglBindAPI(EGL_OPENGL_ES_API);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE }; EGLContext cx = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, cx);
	GError *e = NULL; guint cp = ppp_program_gl(FVS, CFS, &e), yp = cp ? ppp_program_gl(FVS, YFS, &e) : 0, trust[2], turn = 0, vao, fb[NF][2] = { { 0 } }, tg[NF][2] = { { 0 } }, ty[NB] = { 0 }, tuv[NB] = { 0 }; EGLImage iy[NB], iuv[NB], ig[NF][2]; Encoder *r = v->enc; v->enc = NULL; if (!yp) { g_warning("film: %s", e->message); g_clear_error(&e); }
	glGenVertexArrays(1, &vao); glBindVertexArray(vao); double busy = 0; int old = -1; float P0[3], S0[3]; const char *kt = g_getenv("PPP_KEEP"); const float keep = kt ? g_ascii_strtod(kt, NULL) : KEEP;
	for (int k = 0; k < 2; k++) { static const char *N[] = { "ty", "tuv", "py", "puv", "trust", "was" }; guint p = k ? cp : yp; glUseProgram(p); for (int i = 0; i < 6; i++) glUniform1i(glGetUniformLocation(p, N[i]), i); glUniform2f(glGetUniformLocation(p, "full"), FW >> k, FH >> k); }
	glGenTextures(2, trust); for (int i = 0; i < 2; i++) { glBindTexture(GL_TEXTURE_2D, trust[i]); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, FW / 2, FH / 2); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); }
	gboolean ready = yp && r; for (int i = 0; i < NF && ready; i++) for (int k = 0; k < 2; k++) {
		ready = ready && plane(d, r->dma[i], k ? 0x38385247 : 0x20203852, FW >> k, FH >> k, r->stride, k ? r->stride * FH : 0, &tg[i][k], &ig[i][k]); if (!ready) break;
		glGenFramebuffers(1, &fb[i][k]); glBindFramebuffer(GL_FRAMEBUFFER, fb[i][k]); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tg[i][k], 0); if (k) { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, trust[0], 0); glDrawBuffers(2, (GLenum[]) { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 }); } ready = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE; }
	if (!ready) g_warning("film: the GPU cannot draw into encoder memory");
	for (;;) {
		Job *j = g_async_queue_pop(v->jobs); if (j->last) { g_free(j); break; } int i = j->buf, o = 0; gint64 t0 = g_get_monotonic_time(); glActiveTexture(GL_TEXTURE0);
		if (ready) for (int k = 0; k < 3; k++) { enc_drain(r, GST_APP_SRC(v->src), k ? 20 : 0); for (o = 0; o < NF && (r->busy[o] || o == old); o++); if (o < NF) break; }
		gboolean ok = ready && o < NF && (ty[i] || (plane(d, v->b[i].fd, 0x20203852, c->m->sw, c->m->sh, c->stride, 0, &ty[i], &iy[i]) && plane(d, v->b[i].fd, 0x38385247, c->m->sw / 2, c->m->sh / 2, c->stride, c->stride * c->m->sh, &tuv[i], &iuv[i])));
		GstClockTime base = gst_element_get_base_time(v->pipe), now = (GstClockTime) j->ts * 1000;
		if (ok && base && now > base) {
			turn ^= 1; const guint in[6] = { ty[i], tuv[i], old < 0 ? 0 : tg[old][0], old < 0 ? 0 : tg[old][1], trust[turn], trust[!turn] }; float r3[3] = { 1 }, t3[3] = { 0 }, sn[9], lf[9]; lift(v, j->glide, lf); grain(c, j->gain, j->left, sn); const gboolean clean = sn[4] < CLEAN || (!j->end && g_async_queue_length(v->jobs) > 2); /* too warm to keep up: rather a noisy frame than none */ if (old >= 0) past(j->P, j->S, P0, S0, v->level > 0, r3, t3);
			for (int k = 1; k >= 0; k--) {
				guint p = k ? cp : yp; glUseProgram(p); for (int q = 0; q < 6; q++) { glActiveTexture(GL_TEXTURE0 + q); glBindTexture(GL_TEXTURE_2D, k && q == 4 ? 0 : in[q]); } warp_uniforms(p, c, &j->w);
				glUniform3fv(glGetUniformLocation(p, "mr"), 1, r3); glUniform3fv(glGetUniformLocation(p, "mt"), 1, t3); glUniform1f(glGetUniformLocation(p, "keep"), old < 0 || clean ? 0 : keep); glUniform1fv(glGetUniformLocation(p, "sn"), 9, sn); glUniform1f(glGetUniformLocation(p, "glide"), fabsf(j->glide) > .002f); glUniform1fv(glGetUniformLocation(p, "lift"), 9, lf);
				glBindFramebuffer(GL_FRAMEBUFFER, fb[o][k]); if (k) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, trust[turn], 0); glViewport(0, 0, FW >> k, FH >> k); glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, STRIPES);
			}
			old = o; memcpy(P0, j->P, sizeof P0); memcpy(S0, j->S, sizeof S0);
			glFinish();
			struct v4l2_plane q = { .bytesused = r->size, .length = r->size }; struct v4l2_buffer b = { .index = o, .type = OUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &q, .flags = V4L2_BUF_FLAG_TIMESTAMP_COPY }; b.timestamp.tv_sec = (now - base) / GST_SECOND; b.timestamp.tv_usec = (now - base) % GST_SECOND / 1000;
			if (ioctl(r->fd, VIDIOC_QBUF, &b)) { if (!v->lost++) g_warning("encoder: %s", g_strerror(errno)); } else { r->busy[o] = TRUE; r->inside++; v->frames++; } busy += (g_get_monotonic_time() - t0) / 1e3;
		} else if (ok || !ready || o == NF) { if (base && now > base) v->lost++; }
		g_mutex_lock(&c->lock); give(c, i); g_mutex_unlock(&c->lock); g_free(j);
	}
	if (r) for (int k = 0; k < 40 && r->inside > 0; k++) enc_drain(r, GST_APP_SRC(v->src), 50);
	g_message("film: %.1f ms per frame, %d frames left in the encoder, gain %.1f, %.2f of the noise left", busy / MAX(v->frames, 1), r ? r->inside : 0, c->gain, v->left_over);
	for (int i = 0; i < NB; i++) if (ty[i]) { glDeleteTextures(1, &ty[i]); glDeleteTextures(1, &tuv[i]); eglDestroyImageKHR(d, iy[i]); eglDestroyImageKHR(d, iuv[i]); } for (int i = 0; i < NF; i++) for (int k = 0; k < 2; k++) if (tg[i][k]) { glDeleteFramebuffers(1, &fb[i][k]); glDeleteTextures(1, &tg[i][k]); eglDestroyImageKHR(d, ig[i][k]); }
	enc_free(r); eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(d, cx); return NULL;
}
/* hand frames with enough future behind them to the film thread */
static void feed(PppCamera *c)
{
	Video *v = c->v; int keep = v->stopping ? 0 : AHEAD;
	const guint first = v->n > HIST - 4 ? v->n - (HIST - 4) : 0; fuse(c, first);
	while (v->nfifo > keep) {
		int i = v->fifo[0]; memmove(v->fifo, v->fifo + 1, --v->nfifo * sizeof *v->fifo); guint n = v->b[i].n; Job *j = g_new0(Job, 1); float S[3]; j->buf = i; j->ts = v->stamp[n % HIST]; j->gain = c->gain; j->left = v->left_over; j->end = v->stopping;
		if (!v->stopping && g_async_queue_length(v->jobs) > 4) { v->lost++; give(c, i); g_free(j); continue; }
		smooth(c, n, first, v->n, S); warp(c, (const float (*)[3]) v->cam, n, S, n < v->n, &j->w); rows(c, n, S, &j->w); memcpy(j->P, v->cam[n % HIST], sizeof j->P); memcpy(j->S, S, sizeof S); j->glide = g_getenv("PPP_NO_GLIDE") ? 0 : glide(v, n); g_async_queue_push(v->jobs, j);
	}
	if (v->stopping) { Job *j = g_new0(Job, 1); j->last = TRUE; g_async_queue_push(v->jobs, j); v->stopping = FALSE; v->filmer = NULL; v->lent = v->nheld ? v->held[0] + 1 : 0; }
}

gpointer ppp_video_run(gpointer p)
{
	PppCamera *c = p; Video *v = c->v; int misses = 0;
	while (!g_atomic_int_get(&c->quit)) {
		struct pollfd f = { c->vfd, POLLIN, 0 }; if (poll(&f, 1, 500) <= 0) { if (++misses >= 6) { g_mutex_lock(&c->lock); if (!c->failure) c->failure = g_strdup("Камера перестала присылать кадры"); if (v->stopping) feed(c); g_mutex_unlock(&c->lock); } continue; }
		misses = 0; struct v4l2_plane pl = { 0 }; struct v4l2_buffer b = { .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &pl };
		if (ioctl(c->vfd, VIDIOC_DQBUF, &b)) { if (errno == EAGAIN || errno == EINTR) continue; g_mutex_lock(&c->lock); c->failure = g_strdup_printf("Ошибка камеры: %s", g_strerror(errno)); if (v->stopping) feed(c); g_mutex_unlock(&c->lock); break; }
		if (b.flags & V4L2_BUF_FLAG_ERROR) { give(c, b.index); continue; }
		const guint8 *y = v->b[b.index].map; g_mutex_lock(&c->lock); c->seq++; gint64 t = ppp_stamp(&b); if (c->last && t > c->last) c->fps += .1 * (1e6 / (t - c->last) - c->fps); c->last = t;
		if (c->settle && c->last > c->set_at && --c->settle == 0) { c->us = c->tus; c->gain = c->tgain; }
		if (v->dump && !c->settle && !v->seek) { size_t z = (size_t) c->stride * c->m->sh * 3 / 2; v->shot[v->dumped] = g_malloc(z); memcpy(v->shot[v->dumped], y, z); if (++v->dumped == v->dump) v->dump = 0; }
		if (v->sum) { /* everything stays frozen meanwhile; the middle half of the frame is added up */
			if (v->skip) v->skip--; else {
				const int W = 2080, H = 1560, x0 = (c->m->sw - W) / 2 & ~1, y0 = (c->m->sh - H) / 2 & ~1; guint32 *a = v->acc;
				for (int j = 0; j < H * 3 / 2; j++, a += W) { const guint8 *q = y + (size_t) c->stride * (j < H ? y0 + j : c->m->sh + y0 / 2 + j - H) + x0; for (int i = 0; i < W; i++) a[i] += q[i]; }
				v->summed++; if (v->summed == 1 || (v->summed >= 8 && !(v->summed & (v->summed - 1)))) { g_autofree char *p = g_strdup_printf("%s-%d.u32", v->sumto, v->summed); FILE *f = fopen(p, "wb"); if (f) { fwrite(v->acc, 4, W * H * 3 / 2, f); fclose(f); } }
				if (v->summed == v->sum) v->sum = 0; }
			give(c, b.index); g_mutex_unlock(&c->lock); continue; }
		steady(c, y, c->stride); follow(c); v->b[b.index].n = v->n; v->stamp[v->n % HIST] = t;
		if (c->seq % 2 && !v->acc) measure(c, y, c->stride); if (!v->acc) focus(c, y, c->stride);
		/* while filming a buffer goes back only after its film frame is done */
		if (v->filmer) { v->fifo[v->nfifo++] = b.index; v->held[0] = b.index; v->nheld = 1; feed(c); }
		else { if (v->nheld == 2) { if (v->held[0] + 1 != v->lent) give(c, v->held[0]); v->lent = 0; v->held[0] = v->held[1]; v->nheld = 1; } v->held[v->nheld++] = b.index; }
		g_mutex_unlock(&c->lock);
	}
	return NULL;
}

void ppp_camera_sum(PppCamera *c, const char *path, int n, int flat, int pedestal, int noflt, int dpf)
{
	Video *v = c->v; g_mutex_lock(&c->lock); v->flat = flat; v->pedestal = pedestal; v->noflt = noflt; v->dpf = dpf; g_free(v->sumto); v->sumto = g_strdup(path); if (!v->acc) v->acc = g_new(guint32, 2080 * 1560 * 3 / 2); memset(v->acc, 0, 2080 * 1560 * 6); params(c, TRUE); v->skip = 10; v->summed = 0; v->sum = n; g_mutex_unlock(&c->lock);
	for (int i = 0; i < 400; i++) { g_usleep(50000); g_mutex_lock(&c->lock); int d = v->sum; g_mutex_unlock(&c->lock); if (!d) break; }
	float m[9], g[3]; c->m->eng->color(c->rg, c->bg, m, g); printf("%s frames %d flat %d pedestal %d us %.0f gain %.2f wb %.4f %.4f ccm", path, v->summed, flat, pedestal, c->us, c->gain, g[0], g[2]); for (int k = 0; k < 9; k++) printf(" %.4f", m[k]); printf("\n"); fflush(stdout);
}
gboolean ppp_camera_dump(PppCamera *c, const char *path, int n)
{
	Video *v = c->v; g_mutex_lock(&c->lock); v->dumped = 0; v->dump = n; g_mutex_unlock(&c->lock); for (int i = 0; i < 100; i++) { g_usleep(50000); g_mutex_lock(&c->lock); int d = v->dump; g_mutex_unlock(&c->lock); if (!d) break; }
	FILE *f = fopen(path, "wb"); if (!f) return FALSE; for (int i = 0; i < v->dumped; i++) { fwrite(v->shot[i], c->stride, c->m->sh * 3 / 2, f); g_free(v->shot[i]); } fclose(f); printf("%s: %d frames %dx%d stride %d, %.0f us x%.1f, light %.3f %.3f, %.1f fps\n", path, v->dumped, c->m->sw, c->m->sh, c->stride, c->us, c->gain, c->rg, c->bg, c->fps); return v->dumped == n;
}

/* ---- recording ---- */
/* The microphone thumps when the codec wakes up for it (.15 of full scale, 60 ms in): the first tenth of a second stays out */
static gint heard; /* sound flows; a file whose sound never came cannot be opened */
static GstPadProbeReturn wake(GstPad *pad, GstPadProbeInfo *i, gpointer p) { GstClockTime *t = p, now = GST_BUFFER_PTS(GST_PAD_PROBE_INFO_BUFFER(i)); if (!*t) *t = now + 1; if (now < *t + 100 * GST_MSECOND) return GST_PAD_PROBE_DROP; g_atomic_int_set(&heard, 1); return GST_PAD_PROBE_REMOVE; }
/* mp4mux leaves out the size of a lone last sound frame that is as big as the first of its part, and players refuse the whole broken-off
 * film: such an entry becomes free space. In a finished film none of these tables is left */
static GstPadProbeReturn mend(GstPad *pad, GstPadProbeInfo *i, gpointer p)
{
	guint8 *a, t[4]; GstMapInfo m; if (gst_buffer_extract(GST_PAD_PROBE_INFO_BUFFER(i), 4, t, 4) < 4 || memcmp(t, "moof", 4)) return GST_PAD_PROBE_OK;
	GstBuffer *b = i->data = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(i)); if (!gst_buffer_map(b, &m, GST_MAP_READWRITE)) return GST_PAD_PROBE_OK;
	while ((a = memmem(m.data, m.size, "\0\0\0\24trun\0\0\0\1", 12))) memcpy(a + 4, "free", 4); gst_buffer_unmap(b, &m); return GST_PAD_PROBE_OK;
}
#define ROOM (100ull << 20)    /* disk that a film leaves free: with less the phone itself gets into trouble */
static gboolean disk(const char *path) { g_autofree char *d = g_path_get_dirname(path); struct statvfs s; return statvfs(d, &s) || (guint64) s.f_bavail * s.f_frsize > ROOM; }
/* Why the film has to be stopped now, or NULL. What went wrong stays on the bus, for finish() */
const char *ppp_camera_get_trouble(PppCamera *c)
{
	Video *v = c->v; if (ppp_camera_get_recorded(c) < 0) return NULL; if (!disk(v->file)) return "Место кончается: запись остановлена";
	GstBus *b = gst_element_get_bus(v->pipe); GstMessage *m = gst_bus_pop_filtered(b, GST_MESSAGE_ERROR); if (m) gst_bus_post(b, m); gst_object_unref(b); return m ? "Запись прервалась" : NULL;
}
/* the last film may still be drawing what it had seen when it was stopped */
static void settle(PppCamera *c) { while (c->v && g_atomic_int_get(&c->v->ending)) g_usleep(5000); }
gboolean ppp_camera_record(PppCamera *c, const char *path, int orient, GError **error)
{
	Video *v = c->v; settle(c); if (!v || v->pipe) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Запись уже идёт"); return FALSE; } if (!disk(path)) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Нет места для записи"); return FALSE; } if (!gst_init_check(NULL, NULL, error)) return FALSE;
	Encoder *enc = enc_new(BITRATE); if (!enc) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Аппаратный кодер H.264 недоступен"); return FALSE; }
	/* EXIF orientation -> container rotation */
	const char *turn = orient == 6 ? "rotate-90" : orient == 3 ? "rotate-180" : orient == 8 ? "rotate-270" : "rotate-0";
	/* the file is a film from its first second on, whatever happens to the phone; at the end the parts become one, as if they had never been */
	g_autofree char *d = g_strdup("appsrc name=v is-live=true do-timestamp=false format=time caps=\"video/x-h264,stream-format=byte-stream,alignment=au,width=1920,height=1080,framerate=30/1\" ! h264parse ! queue max-size-time=4000000000 max-size-bytes=0 ! mux. "
		"pulsesrc name=mic do-timestamp=true ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! queue ! fdkaacenc bitrate=128000 ! aacparse ! queue max-size-time=4000000000 ! mux. mp4mux name=mux fragment-duration=1000 fragment-mode=first-moov-then-finalise ! filesink name=out async=false");
	GstElement *p = gst_parse_launch(d, error); if (!p) { enc_free(enc); return FALSE; } if (error && *error) { enc_free(enc); gst_object_unref(p); return FALSE; } GstElement *o = gst_bin_get_by_name(GST_BIN(p), "out"); g_object_set(o, "location", path, NULL); gst_object_unref(o);
	g_atomic_int_set(&heard, 0); GstElement *mic = gst_bin_get_by_name(GST_BIN(p), "mic"); GstPad *pad = gst_element_get_static_pad(mic, "src"); gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, wake, g_new0(GstClockTime, 1), g_free); gst_object_unref(pad); gst_object_unref(mic);
	GstElement *mux = gst_bin_get_by_name(GST_BIN(p), "mux"); pad = gst_element_get_static_pad(mux, "src"); gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, mend, NULL, NULL); gst_object_unref(pad); gst_object_unref(mux);
	/* picture and sound against one clock that never starts from zero */
	GstClock *sys = gst_system_clock_obtain(); gst_pipeline_use_clock(GST_PIPELINE(p), sys); gst_object_unref(sys);
	if (gst_element_set_state(p, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) { enc_free(enc); gst_element_set_state(p, GST_STATE_NULL); gst_object_unref(p); g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Кодер видео не запустился"); return FALSE; }
	Gyro *gyro = v->level ? gyro_open() : NULL; struct timespec mono, boot; clock_gettime(CLOCK_MONOTONIC, &mono); clock_gettime(CLOCK_BOOTTIME, &boot);
	GstElement *s = gst_bin_get_by_name(GST_BIN(p), "v"); gst_app_src_set_latency(GST_APP_SRC(s), 700 * GST_MSECOND, GST_CLOCK_TIME_NONE); gst_element_send_event(s, gst_event_new_tag(gst_tag_list_new(GST_TAG_IMAGE_ORIENTATION, turn, NULL))); g_mutex_lock(&c->lock); v->file = g_strdup(path); v->pipe = p; v->frames = v->lost = 0; v->rec0 = g_get_monotonic_time(); v->src = s; v->nfifo = v->lent = 0; v->stopping = FALSE;
	v->gyro = gyro; v->boot = (boot.tv_sec - mono.tv_sec) * 1000000000ll + boot.tv_nsec - mono.tv_nsec; v->trust = 1; v->agreed = v->guided = 0; v->gy1 = v->n; v->gy0 = v->n + 1; v->hold[3] = 0; v->steered = FALSE; memset(v->kk, 0, sizeof v->kk); memset(v->bb, 0, sizeof v->bb); memset(v->ee, 0, sizeof v->ee);
	/* the held viewfinder buffers go back now; from here on the film thread returns them */
	for (int i = 0; i < v->nheld; i++) give(c, v->held[i]); v->nheld = 0; if (!v->jobs) v->jobs = g_async_queue_new(); v->enc = enc; v->filmer = g_thread_new("film", film, c); v->film_thread = v->filmer; g_mutex_unlock(&c->lock); return TRUE;
}
typedef struct { PppCamera *c; GstElement *pipe, *src; char *path, *error; PppDone done; gpointer data; double secs; int frames; } End;
static gboolean ended(gpointer p) { End *e = p; if (e->done) e->done(e->path, e->error, e->secs, e->frames, e->data); g_free(e->path); g_free(e->error); g_free(e); return G_SOURCE_REMOVE; }
static gpointer finish(gpointer p)
{
	/* sound ends now, the picture once the frames that looked into the future are drawn: a quarter of a second */
	End *e = p; PppCamera *c = e->c; Video *v = c->v; for (int i = 0; i < 100 && !g_atomic_int_get(&heard); i++) g_usleep(10000);
	GstElement *mic = gst_bin_get_by_name(GST_BIN(e->pipe), "mic"); gst_element_send_event(mic, gst_event_new_eos()); gst_object_unref(mic);
	g_thread_join(v->film_thread); g_mutex_lock(&c->lock); v->film_thread = NULL; v->pipe = v->src = NULL; v->level = c->steadiness; e->frames = v->frames; Gyro *gyro = v->gyro; v->gyro = NULL; g_message("video: %.1f s, %d frames, %" G_GUINT64_FORMAT " dropped, %u with the gyroscope", e->secs, e->frames, v->lost, v->guided); g_mutex_unlock(&c->lock); gyro_close(gyro);
	g_atomic_int_set(&v->ending, 0); /* from here on the camera may go or film again */ gst_app_src_end_of_stream(GST_APP_SRC(e->src)); gst_element_send_event(e->pipe, gst_event_new_eos());
	GstBus *bus = gst_element_get_bus(e->pipe); GstMessage *m = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
	if (!m) e->error = g_strdup("Видео не удалось завершить"); else if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) { GError *x = NULL; char *dbg = NULL; gst_message_parse_error(m, &x, &dbg); g_message("recording: %s: %s", x->message, dbg); g_free(dbg); e->error = g_strdup_printf("Запись прервалась: %s", x->message); g_error_free(x); }
	if (m) gst_message_unref(m); gst_object_unref(bus); gst_element_set_state(e->pipe, GST_STATE_NULL); gst_object_unref(e->src); gst_object_unref(e->pipe); g_idle_add(ended, e); return NULL;
}
void ppp_camera_stop_recording(PppCamera *c, PppDone done, gpointer data)
{
	Video *v = c->v; End *e = g_new0(End, 1); e->done = done; e->data = data; if (!v || !v->pipe || g_atomic_int_get(&v->ending)) { e->error = g_strdup("Запись не идёт"); g_idle_add(ended, e); return; }
	g_mutex_lock(&c->lock); e->c = c; e->pipe = v->pipe; e->src = v->src; e->path = v->file; e->secs = (g_get_monotonic_time() - v->rec0) / 1e6; v->file = NULL; v->stopping = TRUE; g_atomic_int_set(&v->ending, 1);
	if (g_atomic_int_get(&c->quit) || c->failure) feed(c); /* the camera thread is gone: flush here */
	g_mutex_unlock(&c->lock); g_thread_unref(g_thread_new("finish", finish, e));
}
void ppp_camera_set_steadiness(PppCamera *c, int level) { g_mutex_lock(&c->lock); c->steadiness = CLAMP(level, 0, 2); if (c->v && !c->v->pipe) c->v->level = c->steadiness; g_mutex_unlock(&c->lock); }
double ppp_camera_get_recorded(PppCamera *c) { return c->v && c->v->pipe && !g_atomic_int_get(&c->v->ending) ? (g_get_monotonic_time() - c->v->rec0) / 1e6 : -1; }

/* ---- preview: the same window that is filmed ---- */
static const char *VFS = "#version 300 es\nprecision highp float;in vec2 p;out vec4 o;uniform sampler2D ty,tuv;uniform mat3x2 map;" WARP_GLSL
	"void main(){vec2 s=at(map*vec3(p.x,1.-p.y,1.));float y=(texture(ty,s).r*255.-16.)/219.;vec2 c=(texture(tuv,s).rg*255.-128.)/224.;float t=max(abs(c.x),abs(c.y))*2.;c*=1.12+.45*(1.-t)*smoothstep(0.,.08,t);o=vec4(y+1.5748*c.y,y-.1873*c.x-.4681*c.y,y+1.8556*c.x,1.);}";
static gboolean plane(EGLDisplay d, int fd, int fourcc, int w, int h, int stride, int off, guint *t, EGLImage *im)
{
	EGLint a[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, fourcc, EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, off, EGL_DMA_BUF_PLANE0_PITCH_EXT, stride, EGL_NONE }; if (!(*im = eglCreateImageKHR(d, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a))) return FALSE;
	glGenTextures(1, t); glBindTexture(GL_TEXTURE_2D, *t); glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, *im); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); return TRUE;
}
gboolean ppp_video_render(PppCamera *c, int w, int h, GError **error)
{
	Video *v = c->v; if (!v->gl) { if (!(v->prog = ppp_program_gl(PPP_VS, VFS, error))) return FALSE; glGenVertexArrays(1, &v->vao); v->gl = TRUE; }
	g_mutex_lock(&c->lock); int i = v->nheld ? v->held[v->nheld - 1] : -1; Warp wp; if (i >= 0) warp(c, (const float (*)[3]) v->path, v->b[i].n, v->soft, FALSE, &wp); int rot = c->rot; g_mutex_unlock(&c->lock);
	glViewport(0, 0, w, h); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); if (i < 0) return TRUE; glActiveTexture(GL_TEXTURE0);
	if (!v->ty[i]) { EGLDisplay d = eglGetCurrentDisplay(); if (!plane(d, v->b[i].fd, 0x20203852 /* R8 */, c->m->sw, c->m->sh, c->stride, 0, &v->ty[i], &v->iy[i]) || !plane(d, v->b[i].fd, 0x38385247 /* GR88 */, c->m->sw / 2, c->m->sh / 2, c->stride, c->stride * c->m->sh, &v->tuv[i], &v->iuv[i])) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Видеоядро не приняло буфер камеры"); return FALSE; } }
	static const float R[2][3][6] = { { { 1,0, 0,1, 0,0 }, { 0,-1, 1,0, 0,1 }, { -1,0, 0,-1, 1,1 } }, { { -1,0, 0,1, 1,0 }, { 0,-1, -1,0, 1,1 }, { 1,0, 0,-1, 0,1 } } };
	glUseProgram(v->prog); glBindVertexArray(v->vao); glBindTexture(GL_TEXTURE_2D, v->ty[i]); glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, v->tuv[i]);
	glUniform1i(glGetUniformLocation(v->prog, "ty"), 0); glUniform1i(glGetUniformLocation(v->prog, "tuv"), 1); glUniformMatrix3x2fv(glGetUniformLocation(v->prog, "map"), 1, GL_FALSE, R[c->m->front][CLAMP(rot, 0, 2)]); warp_uniforms(v->prog, c, &wp);
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDrawArrays(GL_TRIANGLES, 0, 3); glBindVertexArray(0); glUseProgram(0); glActiveTexture(GL_TEXTURE0); return TRUE;
}
void ppp_video_release_gl(PppCamera *c)
{
	Video *v = c->v; if (!v || !v->gl) return; EGLDisplay d = eglGetCurrentDisplay(); for (int i = 0; i < NB; i++) { if (v->ty[i]) { glDeleteTextures(1, &v->ty[i]); glDeleteTextures(1, &v->tuv[i]); eglDestroyImageKHR(d, v->iy[i]); eglDestroyImageKHR(d, v->iuv[i]); } v->ty[i] = v->tuv[i] = 0; } glDeleteProgram(v->prog); glDeleteVertexArrays(1, &v->vao); v->gl = FALSE;
}
void ppp_video_free(PppCamera *c)
{
	Video *v = c->v; if (!v) return; if (ppp_camera_get_recorded(c) >= 0) ppp_camera_stop_recording(c, NULL, NULL); g_mutex_lock(&c->lock); if (v->stopping) feed(c); g_mutex_unlock(&c->lock); settle(c);
	int t = CAPTURE; ioctl(c->vfd, VIDIOC_STREAMOFF, &t); t = META; if (c->pfd >= 0) ioctl(c->pfd, VIDIOC_STREAMOFF, &t);
	for (int i = 0; i < NB; i++) if (v->b[i].map) { munmap(v->b[i].map, v->b[i].len); close(v->b[i].fd); } for (int i = 0; i < NP; i++) if (v->par[i]) munmap(v->par[i], v->plen); for (int i = 0; i < 4; i++) g_free(v->lum[i / 2][i % 2]); if (v->jobs) g_async_queue_unref(v->jobs); g_free(v); c->v = NULL;
}
