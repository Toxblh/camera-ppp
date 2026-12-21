/* Video: the ISP does the picture in hardware (black level, lens, white balance,
 * demosaic, matrix, tone curve), scaled to a canvas larger than the film. The
 * 1920x1080 window moves inside it against hand shake; the hardware encoder
 * takes it from there. */
#include "camera-private.h"
#include "calib.h"
#include <linux/rkisp1-config.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>

#define FW 1920
#define FH 1080
#define NB 8
#define NP 3
#define META V4L2_BUF_TYPE_META_OUTPUT
#define K_TONE 1.5f              /* raw value 1/K_TONE is display white */

struct Video {
	struct { guint8 *map; size_t len; int fd; float x, y; } b[NB]; int nb, held[2], nheld;
	struct rkisp1_params_cfg *par[NP]; size_t plen; gboolean pbusy[NP]; gboolean pon;
	guint8 lin[256]; float linf[256];
	guint16 pc[640], pr[640]; gboolean pvalid; float x, y; /* window offset from the centre, canvas px */
	/* contrast focus */
	float sharp, best; int bestpos, step, left; int wait;
	/* recording */
	GstElement *pipe, *src; gint64 rec0; guint64 frames, lost; char *path; PppDone done; gpointer data; int orient;
	/* GL */
	guint ty[NB], tuv[NB], prog, vao; EGLImage iy[NB], iuv[NB]; gboolean gl;
};

static float curve(float x)
{
	float l = MAX(x * K_TONE, 1e-4f), t = CLAMP((log2f(l) + 12) * 10, 0, 159.9f); int i = t; t -= i; float v = exp2f(CAL_TONE[i] + t * (CAL_TONE[i + 1] - CAL_TONE[i]) + .25f * (log2f(l) + 1));
	v = v > .8f ? .8f + .2f * (1 - expf((.8f - v) * 4)) : v; return CLAMP(v <= .0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - .055f, 0, 1);
}

/* ---- ISP parameters ---- */
static void params(PppCamera *c, gboolean all)
{
	Video *v = c->v; if (c->pfd < 0) return;
	for (;;) { struct v4l2_buffer b = { .type = META, .memory = V4L2_MEMORY_MMAP }; if (!v->pon || ioctl(c->pfd, VIDIOC_DQBUF, &b)) break; v->pbusy[b.index] = FALSE; }
	int i = 0; while (i < NP && v->pbusy[i]) i++; if (i == NP) return;
	struct rkisp1_params_cfg *p = v->par[i]; memset(p, 0, sizeof *p); float m[9], g[3]; c->m->eng->color(c->rg, c->bg, m, g);
	guint32 mods = RKISP1_CIF_ISP_MODULE_AWB_GAIN | RKISP1_CIF_ISP_MODULE_CTK;
	p->others.awb_gain_config = (struct rkisp1_cif_isp_awb_gain_config) { .gain_red = MIN(lrintf(g[0] * 256), 1023), .gain_green_r = 256, .gain_green_b = 256, .gain_blue = MIN(lrintf(g[2] * 256), 1023) };
	for (int k = 0; k < 9; k++) p->others.ctk_config.coeff[k / 3][k % 3] = (guint16) (lrintf(CLAMP(m[k], -7.9f, 7.9f) * 128)) & 0x7ff;
	if (all) {
		mods |= RKISP1_CIF_ISP_MODULE_BLS | RKISP1_CIF_ISP_MODULE_LSC | RKISP1_CIF_ISP_MODULE_GOC | RKISP1_CIF_ISP_MODULE_FLT | RKISP1_CIF_ISP_MODULE_DPCC;
		const int bl = lrintf(c->m->eng->black * 16); p->others.bls_config.fixed_val = (struct rkisp1_cif_isp_bls_fixed_val) { bl, bl, bl, bl };
		struct rkisp1_cif_isp_lsc_config *l = &p->others.lsc_config; l->config_width = c->w; l->config_height = c->h;
		for (int y = 0; y < 17; y++) for (int x = 0; x < 17; x++) { l->r_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(0)[y * 17 + x] * 1024), 4095); l->gr_data_tbl[y][x] = l->gb_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(1)[y * 17 + x] * 1024), 4095); l->b_data_tbl[y][x] = MIN(lrintf(c->m->eng->lens_table(2)[y * 17 + x] * 1024), 4095); }
		for (int k = 0; k < 8; k++) { l->x_size_tbl[k] = c->w * (k + 1) / 16 - c->w * k / 16; l->y_size_tbl[k] = c->h * (k + 1) / 16 - c->h * k / 16; l->x_grad_tbl[k] = lrint(32768. / l->x_size_tbl[k]); l->y_grad_tbl[k] = lrint(32768. / l->y_size_tbl[k]); }
		static const int seg[16] = { 64, 64, 64, 64, 128, 128, 128, 128, 256, 256, 256, 512, 512, 512, 512, 512 }; int x = 0; p->others.goc_config.mode = 0;
		for (int k = 0; k < 17; k++) { p->others.goc_config.gamma_y[k] = lrintf(curve(MIN(x / 4095.f, 1)) * 1023); if (k < 16) x += seg[k]; }
		p->others.flt_config = (struct rkisp1_cif_isp_flt_config) { .mode = 1, .grn_stage1 = 4, .chr_h_mode = 3, .chr_v_mode = 3, .thresh_bl0 = 18, .thresh_bl1 = 32, .thresh_sh0 = 40, .thresh_sh1 = 60, .lum_weight = 0x00022040, .fac_sh1 = 0x12, .fac_sh0 = 0x0f, .fac_mid = 0x0b, .fac_bl0 = 0x06, .fac_bl1 = 0x02 };
		struct rkisp1_cif_isp_dpcc_config *d = &p->others.dpcc_config; d->mode = RKISP1_CIF_ISP_DPCC_MODE_STAGE1_ENABLE; d->output_mode = 3; d->set_use = 3;
		/* a pixel is bad when any of the sets says so: a careful one with all tests, a sharp one for lone bright dots */
		d->methods[0] = (struct rkisp1_cif_isp_dpcc_methods_config) { .method = 0x1f1f, .line_thresh = 0x0808, .line_mad_fac = 0x0404, .pg_fac = 0x0808, .rnd_thresh = 0x0a0a, .rg_fac = 0x2020 };
		d->methods[1] = (struct rkisp1_cif_isp_dpcc_methods_config) { .method = 0x0707, .line_thresh = 0x0c0c, .line_mad_fac = 0x0606, .pg_fac = 0x0505, .rnd_thresh = 0x0808, .rg_fac = 0x2020 }; d->ro_limits = 0x5; d->rnd_offs = 0xa;
	}
	p->module_en_update = p->module_ens = p->module_cfg_update = mods;
	struct v4l2_buffer b = { .index = i, .type = META, .memory = V4L2_MEMORY_MMAP, .bytesused = sizeof *p }; if (!ioctl(c->pfd, VIDIOC_QBUF, &b)) v->pbusy[i] = TRUE; else g_warning("isp parameters: %s", g_strerror(errno));
}

static gboolean give(PppCamera *c, int i) { struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; return ioctl(c->vfd, VIDIOC_QBUF, &b) == 0; }

gboolean ppp_video_start(PppCamera *c, GError **error)
{
	Video *v = c->v = g_new0(Video, 1); v->orient = 1;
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
/* 2x2 decimated luma of the middle, as column and row profiles: camera movement in canvas pixels */
static void steady(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; enum { CW = 1536, CH = 1024 }; guint32 col[CW / 4] = { 0 }; guint16 pc[CW / 4], pr[CH / 4]; guint8 row[CW]; const int x0 = (c->m->sw - CW) / 2, y0 = (c->m->sh - CH) / 2;
	for (int j = 0; j < CH / 4; j++) { memcpy(row, y + (size_t) (y0 + j * 4) * stride + x0, CW); guint32 s = 0; for (int i = 0; i < CW / 4; i++) { guint32 a = row[4 * i] + row[4 * i + 1] + row[4 * i + 2] + row[4 * i + 3]; col[i] += a; s += a; } pr[j] = s / (CW / 64); }
	for (int i = 0; i < CW / 4; i++) pc[i] = col[i] / 8;
	if (v->pvalid) { int p, q; float dx = ppp_slide(v->pc, pc, CW / 4, 24, &p) * 4, dy = ppp_slide(v->pr, pr, CH / 4, 24, &q) * 4; if (p) c->px += dx; if (q) c->py += dy; float s = hypotf(p ? dx : 0, q ? dy : 0) / 33; c->speed += .2f * (s - c->speed); }
	memcpy(v->pc, pc, sizeof pc); memcpy(v->pr, pr, sizeof pr); v->pvalid = TRUE;
	/* The camera path is smoothed; the window makes up the difference. Content moves by +p,
	 * so the window follows it. The closer to the border, the faster the smooth path gives way. */
	const float mx = (c->m->sw - FW) / 2 - 2, my = (c->m->sh - FH) / 2 - 2; float ex = c->px - c->sx, ey = c->py - c->sy, fx = fabsf(ex) / mx, fy = fabsf(ey) / my; gboolean land = c->rot != 1; (void) land;
	c->sx += ex * (.03f + .5f * MIN(fx * fx * fx, 1)); c->sy += ey * (.03f + .5f * MIN(fy * fy * fy, 1)); v->x = CLAMP(c->px - c->sx, -mx, mx); v->y = CLAMP(c->py - c->sy, -my, my);
}
static void measure(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; int hist[256] = { 0 }, n = 0; double roi = 0; int rn = 0; const int w = c->m->sw, h = c->m->sh, rx = c->roix * w, ry = c->roiy * h; guint8 row[2304]; const guint8 *uv = y + (size_t) h * stride; const gboolean light = c->seq % 12 == 1;
	float cells[48 * 64][3]; if (light) memset(cells, 0, sizeof cells);
	for (int j = 24; j < h - 24; j += 32) { memcpy(row, y + (size_t) j * stride, w); for (int i = 24; i < w - 24; i += 8) { hist[row[i]]++; n++; if (ABS(i - rx) < w / 10 && ABS(j - ry) < h / 10) { roi += v->linf[row[i]]; rn++; } } }
	int a = 0, q = 255; while (q > 17 && (a += hist[q]) < n / 50) q--;
	if (light) {
		/* undo tone curve, matrix and gains: back to what the sensor saw */
		float m[9], g[3], d, I[9]; c->m->eng->color(c->rg, c->bg, m, g); d = m[0]*(m[4]*m[8]-m[5]*m[7])-m[1]*(m[3]*m[8]-m[5]*m[6])+m[2]*(m[3]*m[7]-m[4]*m[6]);
		I[0]=(m[4]*m[8]-m[5]*m[7])/d; I[1]=(m[2]*m[7]-m[1]*m[8])/d; I[2]=(m[1]*m[5]-m[2]*m[4])/d; I[3]=(m[5]*m[6]-m[3]*m[8])/d; I[4]=(m[0]*m[8]-m[2]*m[6])/d; I[5]=(m[2]*m[3]-m[0]*m[5])/d; I[6]=(m[3]*m[7]-m[4]*m[6])/d; I[7]=(m[1]*m[6]-m[0]*m[7])/d; I[8]=(m[0]*m[4]-m[1]*m[3])/d;
		for (int cy = 1; cy < 48; cy++) { guint8 ruv[2304]; int j = cy * h / 48 & ~1; memcpy(row, y + (size_t) j * stride, w); memcpy(ruv, uv + (size_t) (j / 2) * stride, w);
			for (int cx = 1; cx < 64; cx++) { int i = cx * w / 64 & ~1; float Y = 0, U = 0, V = 0; for (int k = 0; k < 8; k += 2) { Y += row[i + k]; U += ruv[i + k]; V += ruv[i + k + 1]; } Y = (Y / 4 - 16) / 219; U = (U / 4 - 128) / 224; V = (V / 4 - 128) / 224;
				float rgb[3] = { Y + 1.5748f * V, Y - .1873f * U - .4681f * V, Y + 1.8556f * U }; if (rgb[0] > .93f || rgb[1] > .93f || rgb[2] > .93f || Y < .06f) continue; for (int k = 0; k < 3; k++) rgb[k] = v->linf[CLAMP(lrintf(rgb[k] * 219 + 16), 0, 255)];
				float *o = cells[cy * 64 + cx]; int li = cy * 16 / 48 * 17 + cx * 16 / 64; for (int k = 0; k < 3; k++) o[k] = MAX((I[3*k] * rgb[0] + I[3*k+1] * rgb[1] + I[3*k+2] * rgb[2]) / g[k] / c->m->eng->lens_table(k)[li] * 239, 0); } }
		float rg, bg, s = c->seq < 40 ? .7f : .12f; c->m->eng->light_from_cells(cells, &rg, &bg); if (fabsf(rg - c->rg) + fabsf(bg - c->bg) > .01f) { c->rg += s * (rg - c->rg); c->bg += s * (bg - c->bg); params(c, FALSE); }
	}
	if (c->settle) return;
	float top = v->linf[MIN(q, 255)], f = q >= 232 ? .6f : .52f / MAX(top, .01f); if (c->tapped && rn) f = CLAMP(.2f / MAX(roi / rn, .004f), f * .4f, f * 2.5f);
	if (f > .85f && f < 1.18f) return; f = powf(CLAMP(f, .3f, 4.f), .6f); /* no visible jumps on film */
	float us, gain, ev = CLAMP(c->tev * f, 40.f, 480000.f); ppp_program(ev, 20000, &us, &gain); us = MIN(us, 30000); gain = CLAMP(ev / us, 1, 16); if (fabsf(us * gain / (c->tus * c->tgain) - 1) > .04f) { c->tev = us * gain; ppp_expose(c, us, gain); c->settle = 3; }
}
/* No phase pixels behind the binning: climb the contrast hill. */
static float contrast(PppCamera *c, const guint8 *y, int stride)
{
	const int w = c->m->sw, h = c->m->sh, x0 = CLAMP((int) (c->roix * w) - 200, 8, w - 408), y0 = CLAMP((int) (c->roiy * h) - 160, 8, h - 328); guint8 row[404]; double s = 0; for (int j = 0; j < 320; j += 4) { memcpy(row, y + (size_t) (y0 + j) * stride + x0, sizeof row); for (int i = 2; i < 402; i++) { int d = 2 * row[i] - row[i - 2] - row[i + 2]; s += d * d; } } return s / (80 * 400);
}
void ppp_video_focus(PppCamera *c) { Video *v = c->v; if (!v || c->lfd < 0) return; v->best = -1; v->bestpos = c->fpos; v->step = 14; v->left = 11; ppp_lens(c, c->fpos - 5 * 14); v->wait = 3; c->fstate = PPP_FOCUS_SEEKING; }
static void focus(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; if (c->lfd < 0) return; if (v->wait) { v->wait--; return; } float s = contrast(c, y, stride);
	if (c->tapped && g_get_monotonic_time() > c->tap_until && !v->left) { c->tapped = FALSE; c->roix = c->roiy = .5f; v->sharp = 0; return; }
	if (!v->left) { /* idle: remember how sharp it was, look again when it has dropped for a while */
		if (v->sharp <= 0) v->sharp = s; if (s > v->sharp) v->sharp += .1f * (s - v->sharp); if (s < v->sharp * .55f && c->speed < .1f) { if (++c->foff > 20) { c->foff = 0; ppp_video_focus(c); } } else c->foff = 0; return;
	}
	if (s > v->best) { v->best = s; v->bestpos = c->fpos; }
	if (--v->left > 0 && !(s < v->best * .6f && v->best > 0 && v->left < 7)) { ppp_lens(c, c->fpos + v->step); v->wait = 2; return; }
	v->left = 0; ppp_lens(c, v->bestpos); v->wait = 3; v->sharp = 0; c->fstate = PPP_FOCUS_LOCKED;
}

static void film(PppCamera *c, const guint8 *y, int stride)
{
	Video *v = c->v; GstClock *k = gst_element_get_clock(v->pipe); if (!k) return; /* not running yet */
	GstClockTime now = gst_clock_get_time(k), base = gst_element_get_base_time(v->pipe); gst_object_unref(k); if (!base || now <= base) return;
	GstBuffer *b = gst_buffer_new_allocate(NULL, FW * FH * 3 / 2, NULL); GstMapInfo m; if (!b || !gst_buffer_map(b, &m, GST_MAP_WRITE)) { if (b) gst_buffer_unref(b); v->lost++; return; }
	int x0 = (int) lrintf((c->m->sw - FW) / 2 + v->x) & ~1, y0 = (int) lrintf((c->m->sh - FH) / 2 + v->y) & ~1; const guint8 *uv = y + (size_t) c->m->sh * stride;
	for (int j = 0; j < FH; j++) memcpy(m.data + j * FW, y + (size_t) (y0 + j) * stride + x0, FW);
	for (int j = 0; j < FH / 2; j++) memcpy(m.data + (FH + j) * FW, uv + (size_t) (y0 / 2 + j) * stride + x0, FW);
	gst_buffer_unmap(b, &m); if (gst_app_src_get_current_level_buffers(GST_APP_SRC(v->src)) > 12) { gst_buffer_unref(b); v->lost++; return; }
	/* the picture is one frame time older than its arrival */
	GST_BUFFER_PTS(b) = now - base > 33 * GST_MSECOND ? now - base - 33 * GST_MSECOND : 0; GST_BUFFER_DURATION(b) = GST_SECOND / 30; v->frames++; gst_app_src_push_buffer(GST_APP_SRC(v->src), b);
}

gpointer ppp_video_run(gpointer p)
{
	PppCamera *c = p; Video *v = c->v; int misses = 0;
	while (!g_atomic_int_get(&c->quit)) {
		struct pollfd f = { c->vfd, POLLIN, 0 }; if (poll(&f, 1, 500) <= 0) { if (++misses >= 6) { g_mutex_lock(&c->lock); if (!c->failure) c->failure = g_strdup("Камера перестала присылать кадры"); g_mutex_unlock(&c->lock); } continue; }
		misses = 0; struct v4l2_plane pl = { 0 }; struct v4l2_buffer b = { .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &pl };
		if (ioctl(c->vfd, VIDIOC_DQBUF, &b)) { if (errno == EAGAIN || errno == EINTR) continue; g_mutex_lock(&c->lock); c->failure = g_strdup_printf("Ошибка камеры: %s", g_strerror(errno)); g_mutex_unlock(&c->lock); break; }
		if (b.flags & V4L2_BUF_FLAG_ERROR) { give(c, b.index); continue; }
		const guint8 *y = v->b[b.index].map; g_mutex_lock(&c->lock); c->seq++; gint64 t = b.timestamp.tv_sec * G_USEC_PER_SEC + b.timestamp.tv_usec; if (c->last && t > c->last) c->fps += .1 * (1e6 / (t - c->last) - c->fps); c->last = t;
		if (c->settle && --c->settle == 0) { c->us = c->tus; c->gain = c->tgain; }
		steady(c, y, c->stride); v->b[b.index].x = v->x; v->b[b.index].y = v->y;
		if (v->src) film(c, y, c->stride);
		if (c->seq % 2) measure(c, y, c->stride); focus(c, y, c->stride);
		if (v->nheld == 2) { give(c, v->held[0]); v->held[0] = v->held[1]; v->nheld = 1; } v->held[v->nheld++] = b.index; g_mutex_unlock(&c->lock);
	}
	return NULL;
}

/* ---- recording ---- */
gboolean ppp_camera_record(PppCamera *c, const char *path, int orient, GError **error)
{
	Video *v = c->v; if (!v || v->pipe) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Запись уже идёт"); return FALSE; } if (!gst_init_check(NULL, NULL, error)) return FALSE;
	/* EXIF orientation -> container rotation */
	const char *turn = orient == 6 ? "rotate-90" : orient == 3 ? "rotate-180" : orient == 8 ? "rotate-270" : "rotate-0";
	g_autofree char *d = g_strdup_printf("appsrc name=v is-live=true do-timestamp=false format=time caps=\"video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1,colorimetry=bt709\" ! v4l2h264enc extra-controls=\"controls,video_bitrate=17000000,video_gop_size=30\" ! video/x-h264,level=(string)4 ! h264parse ! queue ! mux. "
		"pulsesrc do-timestamp=true ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! queue ! fdkaacenc bitrate=128000 ! aacparse ! queue ! mux. mp4mux name=mux ! filesink name=out async=false", FW, FH);
	GstElement *p = gst_parse_launch(d, error); if (!p) return FALSE; if (error && *error) { gst_object_unref(p); return FALSE; } GstElement *o = gst_bin_get_by_name(GST_BIN(p), "out"); g_object_set(o, "location", path, NULL); gst_object_unref(o);
	/* picture and sound against one clock that never starts from zero */
	GstClock *sys = gst_system_clock_obtain(); gst_pipeline_use_clock(GST_PIPELINE(p), sys); gst_object_unref(sys);
	if (gst_element_set_state(p, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) { gst_element_set_state(p, GST_STATE_NULL); gst_object_unref(p); g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Кодер видео не запустился"); return FALSE; }
	GstElement *s = gst_bin_get_by_name(GST_BIN(p), "v"); gst_element_send_event(s, gst_event_new_tag(gst_tag_list_new(GST_TAG_IMAGE_ORIENTATION, turn, NULL))); g_mutex_lock(&c->lock); v->path = g_strdup(path); v->pipe = p; v->frames = v->lost = 0; v->rec0 = g_get_monotonic_time(); v->src = s; g_mutex_unlock(&c->lock); return TRUE;
}
typedef struct { GstElement *pipe, *src; char *path, *error; PppDone done; gpointer data; double secs; int frames; } End;
static gboolean ended(gpointer p) { End *e = p; if (e->done) e->done(e->path, e->error, e->secs, e->frames, e->data); g_free(e->path); g_free(e->error); g_free(e); return G_SOURCE_REMOVE; }
static gpointer finish(gpointer p)
{
	End *e = p; gst_app_src_end_of_stream(GST_APP_SRC(e->src)); gst_element_send_event(e->pipe, gst_event_new_eos());
	GstBus *bus = gst_element_get_bus(e->pipe); GstMessage *m = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
	if (!m) e->error = g_strdup("Видео не удалось завершить"); else if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) { GError *x = NULL; char *dbg = NULL; gst_message_parse_error(m, &x, &dbg); g_message("recording: %s: %s", x->message, dbg); g_free(dbg); e->error = g_strdup_printf("Запись прервалась: %s", x->message); g_error_free(x); }
	if (m) gst_message_unref(m); gst_object_unref(bus); gst_element_set_state(e->pipe, GST_STATE_NULL); gst_object_unref(e->src); gst_object_unref(e->pipe); g_idle_add(ended, e); return NULL;
}
void ppp_camera_stop_recording(PppCamera *c, PppDone done, gpointer data)
{
	Video *v = c->v; End *e = g_new0(End, 1); e->done = done; e->data = data; if (!v || !v->pipe) { e->error = g_strdup("Запись не идёт"); g_idle_add(ended, e); return; }
	g_mutex_lock(&c->lock); e->pipe = v->pipe; e->src = v->src; e->path = v->path; e->secs = (g_get_monotonic_time() - v->rec0) / 1e6; e->frames = v->frames; v->src = v->pipe = NULL; v->path = NULL; guint64 lost = v->lost; g_mutex_unlock(&c->lock);
	g_message("video: %.1f s, %d frames, %" G_GUINT64_FORMAT " dropped", e->secs, e->frames, lost); g_thread_unref(g_thread_new("finish", finish, e));
}
double ppp_camera_get_recorded(PppCamera *c) { return c->v && c->v->pipe ? (g_get_monotonic_time() - c->v->rec0) / 1e6 : -1; }

/* ---- preview: the same window that is filmed ---- */
static const char *VFS = "#version 300 es\nprecision highp float;in vec2 p;out vec4 o;uniform sampler2D ty,tuv;uniform mat3x2 map;uniform vec2 win,at;"
	"void main(){vec2 s=map*vec3(p.x,1.-p.y,1.);s=.5+at+(s-.5)*win;float y=(texture(ty,s).r*255.-16.)/219.;vec2 c=(texture(tuv,s).rg*255.-128.)/224.;o=vec4(y+1.5748*c.y,y-.1873*c.x-.4681*c.y,y+1.8556*c.x,1.);}";
static gboolean plane(EGLDisplay d, int fd, int fourcc, int w, int h, int stride, int off, guint *t, EGLImage *im)
{
	EGLint a[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, fourcc, EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, off, EGL_DMA_BUF_PLANE0_PITCH_EXT, stride, EGL_NONE }; if (!(*im = eglCreateImageKHR(d, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a))) return FALSE;
	glGenTextures(1, t); glBindTexture(GL_TEXTURE_2D, *t); glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, *im); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); return TRUE;
}
gboolean ppp_video_render(PppCamera *c, int w, int h, GError **error)
{
	Video *v = c->v; if (!v->gl) { if (!(v->prog = ppp_program_gl(PPP_VS, VFS, error))) return FALSE; glGenVertexArrays(1, &v->vao); v->gl = TRUE; }
	g_mutex_lock(&c->lock); int i = v->nheld ? v->held[v->nheld - 1] : -1; float ax = i >= 0 ? v->b[i].x / c->m->sw : 0, ay = i >= 0 ? v->b[i].y / c->m->sh : 0; int rot = c->rot; g_mutex_unlock(&c->lock);
	glViewport(0, 0, w, h); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); if (i < 0) return TRUE; glActiveTexture(GL_TEXTURE0);
	if (!v->ty[i]) { EGLDisplay d = eglGetCurrentDisplay(); if (!plane(d, v->b[i].fd, 0x20203852 /* R8 */, c->m->sw, c->m->sh, c->stride, 0, &v->ty[i], &v->iy[i]) || !plane(d, v->b[i].fd, 0x38385247 /* GR88 */, c->m->sw / 2, c->m->sh / 2, c->stride, c->stride * c->m->sh, &v->tuv[i], &v->iuv[i])) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Видеоядро не приняло буфер камеры"); return FALSE; } }
	static const float R[2][3][6] = { { { 1,0, 0,1, 0,0 }, { 0,-1, 1,0, 0,1 }, { -1,0, 0,-1, 1,1 } }, { { -1,0, 0,1, 1,0 }, { 0,-1, -1,0, 1,1 }, { 1,0, 0,-1, 0,1 } } };
	glUseProgram(v->prog); glBindVertexArray(v->vao); glBindTexture(GL_TEXTURE_2D, v->ty[i]); glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, v->tuv[i]);
	glUniform1i(glGetUniformLocation(v->prog, "ty"), 0); glUniform1i(glGetUniformLocation(v->prog, "tuv"), 1); glUniformMatrix3x2fv(glGetUniformLocation(v->prog, "map"), 1, GL_FALSE, R[c->m->front][CLAMP(rot, 0, 2)]); glUniform2f(glGetUniformLocation(v->prog, "win"), FW / (float) c->m->sw, FH / (float) c->m->sh); glUniform2f(glGetUniformLocation(v->prog, "at"), ax, ay);
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDrawArrays(GL_TRIANGLES, 0, 3); glBindVertexArray(0); glUseProgram(0); glActiveTexture(GL_TEXTURE0); return TRUE;
}
void ppp_video_release_gl(PppCamera *c)
{
	Video *v = c->v; if (!v || !v->gl) return; EGLDisplay d = eglGetCurrentDisplay(); for (int i = 0; i < NB; i++) { if (v->ty[i]) { glDeleteTextures(1, &v->ty[i]); glDeleteTextures(1, &v->tuv[i]); eglDestroyImageKHR(d, v->iy[i]); eglDestroyImageKHR(d, v->iuv[i]); } v->ty[i] = v->tuv[i] = 0; } glDeleteProgram(v->prog); glDeleteVertexArrays(1, &v->vao); v->gl = FALSE;
}
void ppp_video_free(PppCamera *c)
{
	Video *v = c->v; if (!v) return; if (v->pipe) ppp_camera_stop_recording(c, NULL, NULL);
	int t = CAPTURE; ioctl(c->vfd, VIDIOC_STREAMOFF, &t); t = META; if (c->pfd >= 0) ioctl(c->pfd, VIDIOC_STREAMOFF, &t);
	for (int i = 0; i < NB; i++) if (v->b[i].map) { munmap(v->b[i].map, v->b[i].len); close(v->b[i].fd); } for (int i = 0; i < NP; i++) if (v->par[i]) munmap(v->par[i], v->plen); g_free(v); c->v = NULL;
}
