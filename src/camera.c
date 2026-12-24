#include "camera-private.h"
#include "astro.h"
#include "ultrahdr.h"
#include "calib.h"
#include "gyro.h"
#include <jpeglib.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
int ppp_set_ctrl(int fd, guint id, int v) { struct v4l2_control c = { id, v }; return ioctl(fd, VIDIOC_S_CTRL, &c); }
int ppp_get_ctrl(int fd, guint id) { struct v4l2_control c = { id, 0 }; return ioctl(fd, VIDIOC_G_CTRL, &c) ? -1 : c.value; }

/* ---- device setup ---- */
static struct media_entity_desc *find(struct media_entity_desc *e, int n, const char *name) { for (int i = 0; i < n; i++) if (g_str_has_prefix(e[i].name, name)) return &e[i]; return NULL; }
static int node(const struct media_entity_desc *e) { char p[64]; g_snprintf(p, sizeof p, "/dev/char/%u:%u", e->dev.major, e->dev.minor); return open(p, O_RDWR | O_CLOEXEC); }
static gboolean link_set(int m, guint se, int sp, guint de, int dp, gboolean on)
{
	struct media_link_desc l = { .source = { .entity = se, .index = sp, .flags = MEDIA_PAD_FL_SOURCE }, .sink = { .entity = de, .index = dp, .flags = MEDIA_PAD_FL_SINK }, .flags = on ? MEDIA_LNK_FL_ENABLED : 0 };
	return ioctl(m, MEDIA_IOC_SETUP_LINK, &l) == 0;
}
static gboolean fmt_set(int fd, int pad, guint32 code, int w, int h)
{
	struct v4l2_subdev_format f = { .which = V4L2_SUBDEV_FORMAT_ACTIVE, .pad = pad, .format = { .width = w, .height = h, .code = code, .field = V4L2_FIELD_NONE } };
	if ((code & 0xf000) == 0x2000) { f.format.colorspace = V4L2_COLORSPACE_REC709; f.format.xfer_func = V4L2_XFER_FUNC_709; f.format.ycbcr_enc = V4L2_YCBCR_ENC_709; f.format.quantization = V4L2_QUANTIZATION_LIM_RANGE; f.format.flags = V4L2_MBUS_FRAMEFMT_SET_CSC; }
	int r = ioctl(fd, VIDIOC_SUBDEV_S_FMT, &f); if (!r && (int) f.format.width == w && f.format.code == code) return TRUE;
	g_debug("format refused: pad %d wants %dx%d code %x, got %ux%u code %x (%s)", pad, w, h, code, f.format.width, f.format.height, f.format.code, r ? g_strerror(errno) : "adjusted"); return FALSE;
}
static void crop_set(int fd, int pad, int w, int h) { struct v4l2_subdev_selection s = { .which = V4L2_SUBDEV_FORMAT_ACTIVE, .pad = pad, .target = V4L2_SEL_TGT_CROP, .r = { 0, 0, w, h } }; ioctl(fd, VIDIOC_SUBDEV_S_SELECTION, &s); }

static const Model MODELS[2] = {
	{ "imx258", &ppp_rear, FALSE, 4208, 3120, 0, 0, MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_SRGGB10, 32, 16, 2104, 1560, 2048, 1518, 364, 22 },
	{ "ov8858", &ppp_front, TRUE, 3264, 2448, 17, 9, MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_SBGGR10, 24, 8, 3264, 2448, 2176, 1632, 294, 24 },
};
gboolean ppp_setup(PppCamera *c, GError **error)
{
	const Model *k = c->m; c->w = c->video ? k->vw : k->w; c->h = c->video ? k->vh : k->h;
	for (int i = 0; i < 16; i++) {
		char p[32]; g_snprintf(p, sizeof p, "/dev/media%d", i); int m = open(p, O_RDWR | O_CLOEXEC); if (m < 0) continue;
		struct media_entity_desc e[32]; int n = 0; memset(e, 0, sizeof e); __u32 id = 0;
		for (; n < 32; n++) { e[n].id = id | MEDIA_ENT_ID_FLAG_NEXT; if (ioctl(m, MEDIA_IOC_ENUM_ENTITIES, &e[n])) break; id = e[n].id; }
		struct media_entity_desc *s = find(e, n, k->sensor), *csi = find(e, n, "rkisp1_csi"), *isp = find(e, n, "rkisp1_isp"), *rs = find(e, n, "rkisp1_resizer_mainpath"), *v = find(e, n, "rkisp1_mainpath"), *self = find(e, n, "rkisp1_resizer_selfpath"), *vcm = find(e, n, "dw9714"), *par = find(e, n, "rkisp1_params");
		if (!s || !csi || !isp || !rs || !v) { close(m); continue; }
		gboolean ok = link_set(m, s->id, 0, csi->id, 0, TRUE); if (self) link_set(m, isp->id, 2, self->id, 0, FALSE);
		ok = ok && link_set(m, csi->id, 1, isp->id, 0, TRUE) /* on from the start, but libcamera programs switch it off behind them */ && link_set(m, isp->id, 2, rs->id, 0, TRUE); int err = errno; close(m);
		if (!ok) { errno = err; FAIL(err == EBUSY ? "Камера занята другим приложением" : "Не удалось соединить блоки камеры"); }
		int fc = node(csi), fi = node(isp), fr = node(rs); c->sfd = node(s); c->vfd = node(v); c->lfd = vcm ? node(vcm) : -1; c->pfd = c->video && par ? node(par) : -1;
		if (fc < 0 || fi < 0 || fr < 0 || c->sfd < 0 || c->vfd < 0) FAIL("Нет доступа к камере");
		int w = c->w, h = c->h; guint32 in = k->mbus, mid = c->video ? MEDIA_BUS_FMT_YUYV8_2X8 : in, out = c->video ? MEDIA_BUS_FMT_YUYV8_1_5X8 : in;
		ok = fmt_set(c->sfd, 0, in, w, h) && fmt_set(fc, 0, in, w, h) && fmt_set(fc, 1, in, w, h) && fmt_set(fi, 0, in, w, h); crop_set(fi, 0, w, h);
		fmt_set(fi, 2, mid, w, h); crop_set(fi, 2, w, h); /* the crop limits the format, the format carries the code */ ok = ok && fmt_set(fi, 2, mid, w, h); ok = ok && fmt_set(fr, 0, mid, w, h); crop_set(fr, 0, c->video && k->sw > w - 64 && k->sw < w ? k->sw : w, h); /* near full size: cut, do not rescale */
		ok = ok && fmt_set(fr, 1, out, c->video ? k->sw : w, c->video ? k->sh : h); err = errno;
		close(fc); close(fi); close(fr); if (!ok) { errno = err ? err : EINVAL; g_message("%dx%d refused for %s", w, h, k->sensor); FAIL("Камера не приняла режим %dx%d", w, h); }
		return TRUE;
	}
	errno = ENODEV; FAIL("Камера %s не найдена", k->sensor);
}
static gboolean queue(PppCamera *c, int i) { struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; return ioctl(c->vfd, VIDIOC_QBUF, &b) == 0; }
static gboolean stream(PppCamera *c, GError **error)
{
	struct v4l2_format f = { .type = CAPTURE }; f.fmt.pix_mp.width = c->w; f.fmt.pix_mp.height = c->h; f.fmt.pix_mp.pixelformat = c->m->fourcc; f.fmt.pix_mp.num_planes = 1;
	if (ioctl(c->vfd, VIDIOC_S_FMT, &f)) FAIL("Камера занята другим приложением");
	c->stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
	struct v4l2_ext_control x = { .id = V4L2_CID_PIXEL_RATE }; struct v4l2_ext_controls xs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &x };
	if (ioctl(c->sfd, VIDIOC_G_EXT_CTRLS, &xs)) FAIL("Сенсор не отвечает"); c->line_us = (c->w + ppp_get_ctrl(c->sfd, V4L2_CID_HBLANK)) * 1e6 / x.value64;
	struct v4l2_requestbuffers r = { .count = NBUF, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP }; if (ioctl(c->vfd, VIDIOC_REQBUFS, &r)) FAIL("Не хватило памяти для буферов камеры");
	c->nb = MIN(r.count, NBUF); if (c->nb < HOLD + 6) { errno = ENOMEM; FAIL("Не хватило памяти для буферов камеры"); }
	for (int i = 0; i < c->nb; i++) {
		struct v4l2_plane p = { 0 }; struct v4l2_buffer b = { .index = i, .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; struct v4l2_exportbuffer e = { .type = CAPTURE, .index = i, .flags = O_RDWR | O_CLOEXEC };
		if (ioctl(c->vfd, VIDIOC_QUERYBUF, &b) || ioctl(c->vfd, VIDIOC_EXPBUF, &e)) FAIL("Буферы камеры недоступны");
		c->b[i].len = p.length; c->b[i].fd = e.fd; c->b[i].map = mmap(NULL, p.length, PROT_READ, MAP_SHARED, c->vfd, p.m.mem_offset); if (c->b[i].map == MAP_FAILED) { c->b[i].map = NULL; FAIL("Буферы камеры недоступны"); }
		if (!queue(c, i)) FAIL("Буферы камеры недоступны");
	}
	int t = CAPTURE; if (ioctl(c->vfd, VIDIOC_STREAMON, &t)) FAIL("Поток камеры не запустился"); return TRUE;
}

/* When the frame was taken, by the clock of g_get_monotonic_time. The ISP driver stamps frames with the clock that also counts
 * sleep: after the phone had slept, films began that much later than their sound. */
gint64 ppp_stamp(const struct v4l2_buffer *b)
{
	gint64 t = b->timestamp.tv_sec * G_USEC_PER_SEC + b->timestamp.tv_usec; struct timespec m, s; clock_gettime(CLOCK_MONOTONIC, &m); clock_gettime(CLOCK_BOOTTIME, &s);
	const gint64 now = m.tv_sec * G_USEC_PER_SEC + m.tv_nsec / 1000, slept = s.tv_sec * G_USEC_PER_SEC + s.tv_nsec / 1000 - now; return t > now ? t - slept : t;
}
/* ---- exposure ---- */
void ppp_expose(PppCamera *c, float us, float gain)
{
	int lines = CLAMP(lrint(us / c->line_us), 4, 65515), /* 0.717 s at most: what the driver takes */ vb = MAX(lines + c->m->margin - c->h, c->rate ? lrint(1e6 / c->rate / c->line_us) - c->h : c->video ? ppp_get_ctrl(c->sfd, V4L2_CID_VBLANK) * 0 + (c->m->front ? 24 : c->h > 2000 ? 120 : 44) : c->m->vblank_min), code;
	/* Both sensor drivers start with a digital gain above one: 1024 (4 times) for IMX258, 512 (twice) for OV8858, the unit being
	 * 256. That left the low bits of the 10 empty and cut the lights. `gain` still counts from there; now the analogue part does as
	 * much of it as it can (up to 16) and the digital part only the rest. */
	const int d0 = PPP_DIGITAL(c); float all = CLAMP(gain, PPP_LEAST_GAIN(c), 16) * d0 / 256, an;
	if (c->m->front) { code = CLAMP(lrintf(128 * MIN(all, 15.9f)), 128, 2047); an = code / 128.f; } else { code = CLAMP(lrintf(512 - 512 / MIN(all, 16)), 0, 480); an = 512.f / (512 - code); }
	int d = CLAMP(lrintf(256 * all / an), 256, 1024); ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, d); c->tgain = an * d / d0;
	ppp_set_ctrl(c->sfd, V4L2_CID_VBLANK, vb); ppp_set_ctrl(c->sfd, V4L2_CID_EXPOSURE, lines); ppp_set_ctrl(c->sfd, V4L2_CID_ANALOGUE_GAIN, code);
	c->tus = lines * c->line_us; c->settle = 4; c->set_at = g_get_monotonic_time();
}
/* One line more or less: no change to the picture, but the front sensor sets its black level again. It does so after every change of
 * exposure, from a few noisy lines, and then keeps what it found, right or wrong, for as long as the exposure stays. A burst with one
 * level had one error, as large as the light of a dark room; one with a level for every frame has their mean. */
static void nudge(PppCamera *c)
{
#ifdef PPP_BURST
	if (g_getenv("NO_NUDGE")) return;
#endif
	const int lines = lrintf(c->tus / c->line_us); c->nudged ^= 1; ppp_set_ctrl(c->sfd, V4L2_CID_EXPOSURE, lines + c->nudged * (lines > 8 ? -1 : 1));
}
/* Short times first for hand-held use; whole 10 ms steps avoid lamp flicker.
 * tmax follows the measured hand movement. */
void ppp_program(PppCamera *c, float ev, float tmax, float *us, float *gain)
{
	const float least = PPP_LEAST_GAIN(c);
	/* in daylight take more light at a lower gain, as long as the time stays short: before a fast hand or subject shorter still */
	if (ev < 10000) *us = MAX(MIN(ev / least, (tmax < 10000 ? 40 : 100) * sqrtf(ev)), 40); else { *us = 10000; while (*us < tmax && ev / *us > 6) *us += 10000; if (ev / *us > 28) *us = MIN(ceilf(ev / 28 / 10000) * 10000, 60000); }
	*gain = CLAMP(ev / *us, least, 16);
}
float ppp_slide(const guint16 *a, const guint16 *b, int n, int R, int *sure)
{ /* shift between two brightness profiles, in bins */
	double c[129], best = 1e18; int bi = R; R = MIN(R, 64); long ma = 0; for (int i = 0; i < n; i++) ma += a[i];
	for (int s = -R; s <= R; s++) { double e = 0; int k = 0; for (int i = MAX(0, -s) + 1; i < MIN(n, n - s) - 1; i++) { double d = (a[i + 1] - a[i - 1]) - (double) (b[i + s + 1] - b[i + s - 1]); e += d * d; k++; } c[s + R] = e / k; if (c[s + R] < best) { best = c[s + R]; bi = s + R; } }
	double m = 0; for (int i = 0; i <= 2 * R; i++) m += c[i] / (2 * R + 1); *sure = m > best * 1.6 && ma > n * 4;
	/* noise always finds some shift that fits a little better: believe one only when it beats standing still by more than chance */
	if (*sure && bi != R && c[R] < best * (1 + 6 / sqrtf(MAX(n - 2 * R, 16)))) return 0; if (bi == 0 || bi == 2 * R) { *sure = 0; return 0; }
	double d = c[bi - 1] - 2 * c[bi] + c[bi + 1]; return bi - R + (d > 0 ? .5 * (c[bi - 1] - c[bi + 1]) / d : 0);
}
/* touch /tmp/ppp-cells: every third frame leaves 64x48 mean colours in sensor units (tools/chart) */
static void cells_probe(PppCamera *c, const Buf *b)
{
	static int fd = -2; if (fd == -2) fd = open("/tmp/ppp-cells", O_WRONLY | O_APPEND); if (fd < 0 || c->seq % 3) return;
	const PppEngine *e = c->m->eng; static float o[48][64][3]; const int w = e->w / 64 & ~1, h = e->h / 48 & ~1; guint8 r[2][160];
	for (int j = 0; j < 48; j++) for (int i = 0; i < 64; i++) { guint32 s[3] = { 0 }; int n = 0; for (int y = 2; y < h - 2; y += 6) { for (int k = 0; k < 2; k++) memcpy(r[k], b->map + (size_t) (c->m->oy + j * h + (y & ~1) + k) * c->stride + (size_t) (c->m->ox + i * w) * 2, w * 2); for (int x = 0; x < w; x += 2) { s[0] += r[0][2 * x]; s[1] += r[0][2 * x + 2] + r[1][2 * x]; s[2] += r[1][2 * x + 2]; n++; } } o[j][i][0] = s[0] / (float) n - e->black; o[j][i][1] = s[1] / (2.f * n) - e->black; o[j][i][2] = s[2] / (float) n - e->black; }
	struct { gint64 t; float us, gain, settle, front; } hd = { g_get_real_time(), c->us, c->gain, c->settle, c->m->front }; if (write(fd, &hd, sizeof hd) < 0 || write(fd, o, sizeof o) < 0) fd = -1;
}
/* A cat or a child before a quiet phone: the picture in 12 parts of 512 px, each asked for itself how far it went. The second fastest
 * counts, and only when it leaves the whole by more than noise, parallax and the turning of the hand do: 8 px a frame. */
static float subject(const guint16 (*pc)[256], const guint16 (*pr)[192], const guint16 (*c)[256], const guint16 (*r)[192], float dx, float dy)
{
	float a = 0, b = 0;
	for (int j = 0; j < 3; j++) for (int i = 0; i < 4; i++) { int p, q; const float x = ppp_slide(pc[j] + i * 64, c[j] + i * 64, 64, 8, &p) - dx, y = ppp_slide(pr[i] + j * 64, r[i] + j * 64, 64, 8, &q) - dy, d = hypotf(p ? x : 0, q ? y : 0); if (d > a) { b = a; a = d; } else b = MAX(b, d); }
	return b > 1 ? b : 0;
}
static void movement(PppCamera *c, const Buf *b, double ms)
{
	guint16 r[192] = { 0 }, k[256], pc[3][256] = { { 0 } }, pr[4][192] = { { 0 } }; guint32 col[256] = { 0 }; guint8 row[4096]; const int x0 = (c->w - 2048) / 2 & ~1, y0 = (c->h - 1536) / 2 & ~1;
	for (int i = 0; i < 192; i++) { memcpy(row, b->map + (size_t) (y0 + i * 8 + 1) * c->stride + x0 * 2, sizeof row); guint32 s = 0; for (int x = 0; x < 256; x++) { guint32 v = row[16 * x] + row[16 * x + 4] + row[16 * x + 8] + row[16 * x + 12]; col[x] += v; pc[i / 64][x] += v; pr[x / 64][i] += v; s += v; } r[i] = s >> 4; }
	for (int i = 0; i < 256; i++) k[i] = col[i] >> 2;
	/* touch /tmp/ppp-rows to record row brightness of every frame (tools/flicker.py) */
	static int probe = -2; if (probe == -2) probe = open("/tmp/ppp-rows", O_WRONLY | O_APPEND); if (probe >= 0) { float head[4] = { c->us, c->gain, c->settle, c->level / MAX(b->mean, .1f) }; gint64 at = c->last; if (write(probe, &at, 8) < 0 || write(probe, head, sizeof head) < 0 || write(probe, r, sizeof r) < 0) probe = -1; }
	if (c->pvalid && !c->settle && ms > 5 && ms < 200) { int p, q; float dx = ppp_slide(c->pcol, k, 256, 20, &p), dy = ppp_slide(c->prow, r, 192, 20, &q); if (!p) dx = 0; if (!q) dy = 0; float v = hypotf(dx, dy) * 8 / ms, a = subject(c->ppart, c->rpart, pc, pr, dx, dy) * 8 / ms; c->px += dx * 8; c->py += dy * 8; if (!p && !q) c->lost++; if (c->tapped) { c->roix = CLAMP(c->roix + dx * 8 / c->w, .05f, .95f); c->roiy = CLAMP(c->roiy + dy * 8 / c->h, .05f, .95f); } /* the chosen spot rides along with the picture */ c->step = hypotf(dx, dy) * 8; if ((p || q) && (c->last - c->lens_at > 100000 || hypotf(dx, dy) > 1)) /* the picture swells a few pixels while the lens moves */ { c->speed += (v > c->speed ? .5f : .12f) * (v - c->speed); const float both = MIN(a, c->partly); c->partly = a; /* one frame alone may be a mistake */ c->apart += (both > c->apart ? .5f : .12f) * (both - c->apart); } }
	/* smoothed path for the zoomed viewfinder */
	c->sx += .06f * (c->px - c->sx); c->sy += .06f * (c->py - c->sy);
	memcpy(c->prow, r, sizeof r); memcpy(c->pcol, k, sizeof k); memcpy(c->ppart, pc, sizeof pc); memcpy(c->rpart, pr, sizeof pr); c->pvalid = !c->settle;
	/* keep the smear near two pixels; lengthen only after half a second of calm */
	const float fast = MAX(c->speed, c->apart); float t = fast > .25f ? 5000 /* counts in daylight only, see ppp_program: an ordinary hand smears less than a pixel there */ : fast > .11f ? 10000 : fast > .06f ? 20000 : 30000; if (t < c->tmax) { c->tmax = t; c->calm = 0; } else if (t > c->tmax) { if (++c->calm > 15) { c->tmax = MIN(c->tmax + 10000, t); c->calm = 0; } } else c->calm = 0;
}
static void meter(PppCamera *c, Buf *b)
{
	int hist[256] = { 0 }, other[2][256] = { { 0 } }, n = 0; double roi = 0; int rn = 0; guint8 row[4208 * 2]; int rx = c->roix * c->w, ry = c->roiy * c->h;
	for (int y = 48; y < c->h - 48; y += 48) { memcpy(row, b->map + (size_t) y * c->stride, c->w * 2); for (int x = 49; x < c->w - 48; x += 16) { int v = row[2 * x]; hist[v]++; n++; other[0][row[2 * (x - 1)]]++; if (y + 1 < c->h) other[1][b->map[(size_t) (y + 1) * c->stride + 2 * x]]++; if (ABS(x - rx) < c->w / 10 && ABS(y - ry) < c->h / 10) { roi += v; rn++; } } }
	int a = 0, q = 255, w = 255; while (q > c->m->eng->black + 2 && (a += hist[q]) < n / 100) q--; a = 0; while (w > c->m->eng->black + 2 && (a += hist[w]) < n * 3 / 100) w--;
	/* Exposure and gain reach the sensor in different frames, lamps pulse: show every
	 * frame at a slowly moving common brightness instead of its own. */
	double sum = 0; int cnt = 0; for (int i = c->m->eng->black + 1; i < 250; i++) { sum += (i - c->m->eng->black) * hist[i]; cnt += hist[i]; } b->mean = cnt ? MAX(sum / cnt, .3) : 1;
	{ int z = 0; for (int i = 250; i < 256; i++) z += MAX(hist[i], MAX(other[0][i], other[1][i])); if (!c->settle && !c->hold) c->burnt += (c->burnt ? .3f : 1) * (z / (float) MAX(n, 1) - c->burnt); }
	if (c->hold) { c->hold--; return; }
	if (c->level <= 0) { c->level = b->mean; c->white = (w - c->m->eng->black) / 239.f; } c->level += (c->settle ? .04f : .12f) * (b->mean - c->level);
	if (!c->settle) c->white += .12f * ((w - c->m->eng->black) / 239.f * c->level / b->mean - c->white);
	if (c->settle || (c->want && (c->want->n || (c->want->fixed && (!c->want->plan || c->sweep))))) return;
	/* a red or blue thing must not clip either */
	for (int k = 0; k < 2; k++) { int z = 255; a = 0; while (z > q && (a += other[k][z]) < n / 100) z--; q = MAX(q, z); }
	float f = q >= 250 ? .45f : .66f * 239 / MAX(q - c->m->eng->black, 1.5f);
	/* HDR+: when lamps or a window would clip, expose for them (up to 1.6 stops darker);
	 * eight frames together still hold the shadows, tone mapping lifts them */
	{ int z = 255; a = 0; while (z > q && (a += hist[z] + other[0][z] + other[1][z]) < n * 3 / 1000) z--; float top = z >= 250 ? .8f : .97f * 239 / MAX(z - c->m->eng->black, 1.5f), least = (c->m->front ? .22f : .33f) /* the rear camera brings the lights back from short frames */ * 239 / MAX(q - c->m->eng->black, 1.5f); f = MIN(f, MAX(top, least)); }
	if (c->tapped && rn) { float m = MAX(roi / rn - c->m->eng->black, .5f), g = .36f * 239 / m; f = CLAMP(g, f * .4f, f * 2.5f); }
	/* the total stays while brightness is right, but its split follows the hand */
	if (f > .88f && f < 1.14f) f = 1;
	float us, gain, ev = CLAMP(c->tus * c->tgain * CLAMP(f, .2f, 6.f), 40.f, 960000.f); c->tev = ev; ppp_program(c, ev, c->tmax, &us, &gain);
	if (fabsf(us / c->tus - 1) > .05f || fabsf(gain / c->tgain - 1) > .05f) ppp_expose(c, us, gain);
}

/* How fast the phone trembles, sensor px per ms, over the last 120 ms; negative: not known yet. The sensor's zero is off by up to
 * .1 rad/s, a hand's whole movement: so the even part is left to the picture, which sees it well. A hand shows at least .024, a table .004. */
static float tremor(PppCamera *c)
{
	enum { N = 13 }; float a[N][3], sum = 0; struct timespec b; clock_gettime(CLOCK_BOOTTIME, &b); const gint64 now = b.tv_sec * 1000000000ll + b.tv_nsec - 30000000;
	for (int i = 0; i < N; i++) if (!c->gyro || !gyro_angle(c->gyro, now - (N - 1 - i) * 10000000ll, a[i])) return -1;
	for (int i = 1; i < N; i++) { float d = 0; for (int k = 0; k < 3; k++) { const float e = a[i][k] - a[i - 1][k] - (a[N - 1][k] - a[0][k]) / (N - 1); d += e * e; } sum += sqrtf(d); }
	return sum / (N - 1) / 10 * c->m->focal / .112f; /* pixels of 1.12 um in both */
}
/* Time and number of frames of a night or tripod shot, once the viewfinder has metered what is before the lens now: chosen when
 * the button was pressed they were wrong if the phone had just been turned to a lamp. FALSE: the gyroscope has not said enough yet. */
static gboolean long_plan(PppCamera *c, Shot *s)
{
	const float t = tremor(c); if (c->gyro && t < 0 && g_get_monotonic_time() - s->t0 < 600000) return FALSE;
	const float ev = MAX(c->tus * c->tgain, c->tev) /* the viewfinder may be at its limit: tev is what the scene asks for */, hand = t >= 0 && t < .012f ? t /* on a table: what else the picture saw was noise */ : hypotf(c->speed, MAX(t, 0));
	/* About 2 px of smear: 20 ms in a hand, 10 when it follows somebody or somebody moves, as long as the gain suffices. Longer than the
	 * picture alone can answer for only when the gyroscope finds the phone at rest; a face is never quite still. */
	const float most = s->face ? CLAMP(ev / 12, 40000, 66000) /* a head that drifts 1 cm a second at arm's length makes 2.5 px of 40 ms; longer only in the dark */ : t >= 0 ? 330000 : s->tripod ? 200000 : 120000; float us = CLAMP(ev / (s->tripod ? 1.5f : 4), 40.f, CLAMP(2000 / MAX(MAX(hand, s->tripod ? 0 /* long frames were asked for, whoever walks past */ : c->apart), .001f), CLAMP(ceilf(ev / 170000) * 10000, 10000, 30000), most));
	if (us > 10000) us = floorf(us / 10000) * 10000; /* whole flickers of a lamp */
	s->target = ev / us > (s->face ? 4.9f : 7) ? 20 : s->tripod ? 16 : 14;
	float gain = CLAMP(ev / us, PPP_LEAST_GAIN(c), 16); if (s->deep) { s->push = MAX(gain / DEEP_GAIN, 1); gain = MIN(gain, DEEP_GAIN); }
	g_message("long shot: %.0f us x%.2f, the viewfinder has %.0f us x%.2f and wants %.0f, burnt out %.2f %%, picture %.3f px/ms, in it %.3f, gyroscope %.3f, planned after %.2f s", us, gain, c->tus, c->tgain, c->tev, c->burnt * 100, c->speed, c->apart, t, (g_get_monotonic_time() - s->t0) / 1e6);
	c->saved_us = c->tus; c->saved_gain = c->tgain; ppp_expose(c, us, gain); s->plan = 0; c->sweep = 0; c->wskip = 2; /* the first frame after a change may still have the old gain: noisier, it passed for the sharpest and pushed the others out */ return TRUE;
}

/* ---- focus ---- */
/* the lens is at rest in the second frame after a short move and in the third after a long one (tools/af.c) */
void ppp_lens(PppCamera *c, int pos) { int was = c->fpos; c->fpos = CLAMP(pos, FOCUS_MIN, FOCUS_MAX); if (c->lfd >= 0) ppp_set_ctrl(c->lfd, V4L2_CID_FOCUS_ABSOLUTE, c->fpos); c->lens_at = g_get_monotonic_time(); c->fwait = abs(c->fpos - was) < 80 ? 1 : 2; }

/* Each phase pixel sees one half of the lens. Out of focus the two halves are
 * shifted against the normal green pixels in opposite directions; find the
 * shift that explains both. Positive: the lens is too far out. The misfit at every shift is summed apart for PARTS groups of
 * pixels, mixed all over the window: by how much they differ one knows what the answer is worth. */
static void phase_in(PppCamera *c, const Buf *b, float cx, float cy, int big, gboolean half, float part[PARTS][SHIFTS])
{
	enum { R = SHIFTS / 2, N = SHIFTS }; static const guint8 site[8][3] = { {0,9,0},{0,25,0},{13,2,0},{13,18,0},{16,1,1},{16,17,1},{29,10,1},{29,26,1} };
	int x0 = CLAMP((int) (cx * c->w) - 420 * big, 32, c->w - 32 - 840 * big), y0 = CLAMP((int) (cy * c->h) - 320 * big, 32, c->h - 32 - 640 * big); x0 &= ~31; y0 &= ~31;
	typedef struct { float p, g[N], m, act; int side, part; } S; static S s[8 * 54 * 41]; int n = 0; guint8 r[3][2 * (2 * R + 5)];
	for (int k = 0; k < 8; k++) for (int y = y0 + site[k][0] + half * (c->seq & 1) * 32; y < y0 + 640 * big; y += 32 << half) for (int x = x0 + site[k][1]; x < x0 + 840 * big; x += 32) {
		for (int j = 0; j < 3; j++) memcpy(r[j], b->map + (size_t) (y + j - 1) * c->stride + (size_t) (x - R - 2) * 2, sizeof r[j]);
#define P(j, o) r[j][2 * ((o) + R + 2)]
		float t[N + 2]; for (int o = -R - 1; o <= R + 1; o++) t[o + R + 1] = (o & 1) ? .5f * (P(0, o) + P(2, o)) : o ? P(1, o) : .25f * (P(0, -1) + P(0, 1) + P(2, -1) + P(2, 1));
		S *q = &s[n]; q->side = site[k][2]; q->part = (x / 32 * 3 + y / 32 * 5) % PARTS; q->p = P(1, 0) - c->m->eng->black; float lo = 1e9, hi = 0, m = 0;
		/* the weights leave the same noise in every column, with less in some those would win in the dark */
		for (int i = 0; i < N; i++) { const float f = i == R || ((i ^ R) & 1 && abs(i - R) > 1) ? .25f : .3f, v = f * (t[i] + t[i + 2]) + (1 - 2 * f) * t[i + 1] - c->m->eng->black; q->g[i] = v; lo = MIN(lo, v); hi = MAX(hi, v); m += v; }
		q->m = m /= N; if (hi > 232 || m < 1.5f) continue;
		/* contrast against shot noise, which alone makes 2 to 3 */
		q->act = (hi - lo) / sqrtf(NOISE_FLOOR(c, b->gain) + c->m->eng->noise * b->gain * m); if (q->act < 3) continue; n++;
	}
	if (n < 24) return;
	/* against the mean of all columns: fitted to the middle one, few samples in the dark agreed best with no shift, wherever the lens was */
	float sens[2]; for (int d = 0; d < 2; d++) { double a = 0, g = 0; for (int i = 0; i < n; i++) if (s[i].side == d) { a += s[i].p; g += s[i].m; } if (g <= 0) return; sens[d] = a / g; if (sens[d] < .2f || sens[d] > .9f) return; }
	for (int i = 0; i < n; i++) { float w = MIN(s[i].act, 20.f) - 3, v = s[i].p / sens[s[i].side], ns = 1 / (sqrtf(NOISE_FLOOR(c, b->gain) + c->m->eng->noise * b->gain * MAX(v, 1.f)) * 2.2f), *to = part[s[i].part]; for (int k = 0; k < N; k++) { float e = fabsf(v - s[i].g[s[i].side ? N - 1 - k : k]) * ns; to[k] += w * MIN(e, 4.f); } }
}
static float bottom(const float *f, int *at)
{
	int b = 1; for (int k = 2; k < SHIFTS - 1; k++) if (f[k] < f[b]) b = k;
	float d = f[b - 1] - 2 * f[b] + f[b + 1]; if (at) *at = b; return b - SHIFTS / 2 + (d > 0 ? .5f * (f[b - 1] - f[b + 1]) / d : 0);
}
/* The shift, its error, and two answers in standard deviations: how much worse every other shift is, the nearest left aside,
 * and how much worse it is to stay here. Three are enough: noise reaches that in fewer than one frame of three hundred. */
static Phase phase_read(const float part[PARTS][SHIFTS])
{
	float all[SHIFTS] = { 0 }, less[SHIFTS]; for (int i = 0; i < PARTS; i++) for (int k = 0; k < SHIFTS; k++) all[k] += part[i][k];
	int b; Phase p = { .shift = bottom(all, &b), .sure = 1e3 }; if (all[0] <= 0 || b < 2 || b > SHIFTS - 3) return (Phase) { 0 };
	float m = 0, v = 0; for (int i = 0; i < PARTS; i++) { for (int k = 0; k < SHIFTS; k++) less[k] = all[k] - part[i][k]; float e = bottom(less, NULL); m += e / PARTS; v += e * e / PARTS; } p.error = sqrtf(MAX(v - m * m, 0) * (PARTS - 1));
	for (int k = 0; k < SHIFTS; k++) { if (k != SHIFTS / 2 && abs(k - b) < 2) continue; double a = 0, q = 0; for (int i = 0; i < PARTS; i++) { double d = part[i][k] - part[i][b]; a += d / PARTS; q += d * d / PARTS; } float t = a / sqrt(MAX(q - a * a, 1e-9) / (PARTS - 1)); if (k == SHIFTS / 2) p.here = t; if (abs(k - b) > 1) p.sure = MIN(p.sure, t); }
	return p;
}
/* One frame says little in the dark: add it to the ones before, shifted by what the lens has moved since. In good light it
 * needs nobody. A plain wall inside the small window: look wider. That takes four times as long, so half of the rows in turn
 * while nobody waits, and the lock is open meanwhile, or the shutter would wait for it for seconds. FALSE: lens, place or
 * the shot waited for have changed under way, the frame says nothing. */
static gboolean phase(PppCamera *c, const Buf *b)
{
	for (int w = 0; w < 2; w++) {
		float now[PARTS][SHIFTS] = { { 0 } }; const gint64 moved = c->lens_at, tap = c->tap_until; const Shot *const want = c->want; const gboolean half = w && c->fstate != PPP_FOCUS_SEEKING;
		const float x = c->roix, y = c->roiy; g_mutex_unlock(&c->lock); phase_in(c, b, x, y, w + 1, half, now); g_mutex_lock(&c->lock); if (c->lens_at != moved || c->tap_until != tap || c->want != want) return FALSE;
		const Phase one = phase_read(now); const float d = (c->fpos - c->phase_at[w]) / PD_STEP, keep = MAX(one.sure, one.here) > 5 || fabsf(d) > 1.5f ? 0 : c->sweep ? 1 : .9f;
		for (int i = 0; i < PARTS; i++) { float *f = c->phases[w][i]; for (int k = 0; keep > 0 && k < SHIFTS; k++) { float x = CLAMP(k - d, 0, SHIFTS - 1.001f); int j = x; now[i][k] += keep * (f[j] + (x - j) * (f[j + 1] - f[j])); } memcpy(f, now[i], sizeof now[i]); }
		c->phase_at[w] = c->fpos; c->ph = phase_read(c->phases[w]); if (c->ph.sure > 3 || c->ph.here > 3) { if (!w) memset(c->phases[1], 0, sizeof c->phases[1]); return TRUE; }
	}
	return TRUE;
}
/* contrast fallback for scenes without vertical structure */
static float contrast(PppCamera *c, const Buf *b)
{
	int x0 = CLAMP((int) (c->roix * c->w) - 400, 8, c->w - 808) & ~1, y0 = CLAMP((int) (c->roiy * c->h) - 300, 8, c->h - 608) & ~1; double s = 0; guint8 r[3][1632];
	for (int y = y0; y < y0 + 600; y += 6) { for (int j = 0; j < 3; j++) memcpy(r[j], b->map + (size_t) (y + 2 * (j - 1)) * c->stride + (size_t) x0 * 2, sizeof r[j]); for (int x = 5; x < 800; x += 2) { int d = 4 * r[1][2*x] - r[0][2*x] - r[2][2*x] - r[1][2*x-4] - r[1][2*x+4]; d = MIN(ABS(d), 160); s += d * d; } }
	return s;
}
static void focus_step(PppCamera *c, const Buf *b)
{
	const gboolean moving = c->fwait > 0; if (moving && c->last > c->lens_at) c->fwait--; /* counted down in any case: a long shot begun while the lens moved used to wait for it forever */
	if (c->lfd < 0 || (c->want && (c->want->n || (c->want->fixed && !c->want->plan)))) return;
	if (c->tapped && g_get_monotonic_time() > c->tap_until && c->fstate != PPP_FOCUS_SEEKING) { c->tapped = FALSE; c->roix = c->roiy = .5f; memset(c->phases, 0, sizeof c->phases); }
	if (moving) { c->ph = (Phase) { 0 }; return; }
	if (!phase(c, b)) return;
	const float s = c->ph.shift; const gboolean sure = c->ph.sure > 3, off = c->ph.here > 4;
	if (c->fstate != PPP_FOCUS_SEEKING) {
		/* Follow, as dual-pixel cameras do, but only when it is beyond doubt that focus is elsewhere: the lens never hunts on
		 * noise. Far off, it is a seek from the start. */
		if (sure && fabsf(s) < .3f) { c->fstate = PPP_FOCUS_LOCKED; c->fsure = c->fpos; c->looks = 0; return; }
		/* The phone has turned to something else and there is nothing but blur: go through the distances, once. */
		if (c->fstate == PPP_FOCUS_LOCKED && !c->tapped && hypotf(c->px - c->lockx, c->py - c->locky) > 400 && c->speed < .3f && ++c->looks > 20) { c->fstate = PPP_FOCUS_SEEKING; c->fiter = c->looks = 0; c->sweep = 1; c->ffrom = c->fpos; ppp_lens(c, 150); c->fwait = 3; return; }
		if (fabsf(s) < MAX(.3f, 3 * c->ph.error) || (c->ph.sure < 4 && c->ph.here < 5)) return; /* asked at every frame, chance has it easier */
		if (fabsf(s) > 1.5f) { c->fstate = PPP_FOCUS_SEEKING; c->fiter = c->looks = c->sweep = 0; } else ppp_lens(c, CLAMP(c->fpos + lrintf(-s * PD_STEP), 120, FOCUS_MAX)); return;
	}
	if (c->sweep && (sure || off)) { c->sweep = 0; c->fiter = c->looks = 0; } /* the phase woke up on the way: straight to the target */
	if (c->sweep) {
		enum { FIRST = 150, STEP = 48, COUNT = 8 }; int k = c->sweep - 1; c->swept[k] = contrast(c, b); if (++c->sweep <= COUNT) { ppp_lens(c, FIRST + STEP * (k + 1)); c->fwait = 1; return; }
		int t = 0; float lo = c->swept[0]; for (int i = 1; i < COUNT; i++) { if (c->swept[i] > c->swept[t]) t = i; lo = MIN(lo, c->swept[i]); }
		float d = 0; if (t && t < COUNT - 1) { float a = c->swept[t - 1], e = c->swept[t + 1], g = a - 2 * c->swept[t] + e; if (g < 0) d = .5f * (a - e) / g; }
		float rough = 0; for (int i = 1; i < COUNT - 1; i++) rough += fabsf(c->swept[i - 1] - 2 * c->swept[i] + c->swept[i + 1]) / (COUNT - 2);
		/* noise lifts every value and hides the hill: a low one counts too when it is smooth */
		const float hill = c->swept[t] - lo; gboolean found = hill > .12f * lo || (hill > .04f * lo && hill > 5 * rough); ppp_lens(c, found ? lrintf(FIRST + STEP * (t + d)) : c->fsure ? c->fsure : c->ffrom ? c->ffrom : 240); g_debug("sweep: %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f", c->swept[0] / lo, c->swept[1] / lo, c->swept[2] / lo, c->swept[3] / lo, c->swept[4] / lo, c->swept[5] / lo, c->swept[6] / lo, c->swept[7] / lo); c->sweep = 0; c->fstate = found ? PPP_FOCUS_LOCKED : PPP_FOCUS_FAILED; if (found) c->fsure = c->fpos; return;
	}
	if (sure || off) {
		if (sure && fabsf(s) < (c->fiter > 2 ? .3f : c->tapped && !c->fiter ? PD_GOOD : .22f)) { c->fstate = PPP_FOCUS_LOCKED; c->fsure = c->fpos; return; }
		if (++c->fiter > 7) { c->fstate = fabsf(s) < .5f ? PPP_FOCUS_LOCKED : PPP_FOCUS_FAILED; return; }
		if (c->fiter == 1) c->slope = PD_STEP; /* steps per pixel depend on distance: learn them from the last move */
		else if (c->fpos != c->poslast && fabsf(s - c->plast) > .15f) { float k = (c->fpos - c->poslast) / (s - c->plast); c->slope = k > 0 ? CLAMP(k, 25, 120) : MAX(c->slope * .6f, 25); }
		c->looks = 0; c->plast = s; c->poslast = c->fpos; int step = lrintf(-s * c->slope); if (!step) step = s > 0 ? -1 : 1; ppp_lens(c, CLAMP(c->fpos + step, 120, FOCUS_MAX)); return;
	}
	if (++c->looks < 12) return; /* half a second, all of it added up */
	if (c->tapped) { c->sweep = 1; ppp_lens(c, 150); c->fwait = 3; } else { const int back = c->fsure ? c->fsure : c->ffrom; if (back && c->fpos != back) ppp_lens(c, back); c->fstate = PPP_FOCUS_IDLE; } /* to where it was certain */
}

static void focus(PppCamera *c, const Buf *b)
{
	int was = c->fpos; if (c->fstate == PPP_FOCUS_SEEKING && c->flast != PPP_FOCUS_SEEKING) { c->fstart = g_get_monotonic_time(); if (!c->sweep) c->ffrom = c->fpos; c->fmoves = 0; }
	c->flast = c->fstate; focus_step(c, b); if (c->fpos != was) { if (c->flast != PPP_FOCUS_SEEKING) { c->ffrom = was; c->fmoves = 0; } c->fmoves++; }
	if (c->fstate == PPP_FOCUS_LOCKED && (c->flast == PPP_FOCUS_SEEKING || (!c->fwait && c->ph.sure > 3 && fabsf(c->ph.shift) < .3f))) { c->lockx = c->px; c->locky = c->py; c->lost = 0; c->locked_at = c->last; }
	if (c->fstate != PPP_FOCUS_SEEKING && c->flast == PPP_FOCUS_SEEKING) { g_message("focus: %d -> %d in %.0f ms, %d moves, phase %+.2f (%.1f), %s", c->ffrom, c->fpos, (g_get_monotonic_time() - c->fstart) / 1e3, c->fmoves, c->ph.shift, c->ph.sure, c->fstate == PPP_FOCUS_LOCKED ? "locked" : "not found"); c->fstart = 0; c->flast = c->fstate; }
}

/* ---- bursts ---- */
/* The driver leaves the top 8 of the 10 bits in the first byte and the low two at the top of the second. Copied by rows: the
 * camera's memory is slow to read sample by sample. */
/* Small patches all over the frame, light above the nominal black for this gain, 10-bit units: site means of 16x8 samples. */
static void patches(const Model *m, const guint8 *map, int stride, float gain, float out[PATCHES][4])
{
	float over[4]; m->eng->black_sites(gain, over); guint16 row[16];
	for (int j = 0; j < 24; j++) for (int i = 0; i < 32; i++) {
		int sum[4] = { 0 }, clip = 0; const int x = (m->ox + (2 * i + 1) * m->eng->w / 64) & ~1, y = (m->oy + (2 * j + 1) * m->eng->h / 48) & ~1; /* photo area starts on a red sample */
		for (int l = 0; l < 8; l++) { memcpy(row, map + (size_t) (y + (m->oy & 1) + l) * stride + (x + (m->ox & 1)) * 2, sizeof row); for (int k = 0; k < 16; k++) { int v = (row[k] & 255) << 2 | row[k] >> 14; clip |= v > 900; sum[(l & 1) * 2 + (k & 1)] += v; } }
		for (int k = 0; k < 4; k++) out[j * 32 + i][k] = clip ? -1e6f : sum[k] / 32.f - m->eng->black10 - over[k];
	}
}
static int by_float(const void *a, const void *b) { float x = *(const float *) a, y = *(const float *) b; return x < y ? -1 : x > y; }
/* The black level moves with gain, time and warmth by up to three steps, more than all the light of a dark room, and every
 * colour site by its own amount: photos came out green or purple. So a long shot also takes a few frames at the same gain with
 * next to no exposure: what they show is the black level. */
static float middle(float *d, int n) { if (!n) return 0; qsort(d, n, sizeof *d, by_float); return d[n / 2]; }
static void black_frame(Shot *s, const guint8 *map, int stride, float gain)
{
	static __thread float now[PATCHES][4]; patches(s->m, map, stride, gain, now); for (int i = 0; i < PATCHES; i++) for (int k = 0; k < 4; k++) s->bk[i][k] = (s->nbk ? s->bk[i][k] : 0) + now[i][k]; s->nbk++;
}
static void black_found(const Shot *s, float o[4])
{
	float *d = g_new(float, PATCHES); for (int k = 0; k < 4; k++) { for (int i = 0; i < PATCHES; i++) d[i] = s->bk[i][k] / CLAMP(s->nbk, 1, s->nblack); o[k] = CLAMP(middle(d, PATCHES), -6, 6); } g_free(d);
}
/* The frames without light come last. How far the level had moved before is seen by the scene itself: same exposure, same light. */
static void black_fix(Shot *s)
{
	if (!s->nbk || !s->seen || s->n < 1) return; float way[32], o[4], *d = g_new(float, PATCHES * 4), lo = 9, hi = -9, dim = 9, bright = 0; black_found(s, o); const size_t w = s->m->eng->w, h = s->m->eng->h;
	for (int f = 0; f < s->n; f++) {
		/* A lamp that grows dimmer changes all by a factor, black by a sum: the bright patches tell the one, the dark ones the other. */
		float moved = 0, light = 1;
		for (int pass = 0; pass < 4; pass++) {
			int n = 0; for (int i = 0; i < PATCHES; i++) for (int k = 0; k < 4; k++) { float a = s->seen[f][i][k], b = s->seen[s->n - 1][i][k]; if (a > -1e5f && b > 90) d[n++] = (a - moved) / b; }
			light = n < 200 ? 1 : CLAMP(middle(d, n), .8f, 1.25f);
			n = 0; for (int i = 0; i < PATCHES; i++) for (int k = 0; k < 4; k++) { float a = s->seen[f][i][k], b = s->seen[s->n - 1][i][k]; if (a > -1e5f && b > -1e5f && b < 60) d[n++] = a - light * b; }
			moved = n < 200 ? 0 : CLAMP(middle(d, n), -4, 4);
		}
		dim = MIN(dim, light); bright = MAX(bright, light); lo = MIN(lo, moved); hi = MAX(hi, moved); way[f] = moved; guint16 *q = (guint16 *) s->f[f];
		for (size_t y = 0; y < h; y++, q += w) { const float u = (((y >> 1) * 5 + f * 3) & 7) / 8.f + .0625f; const int a = floorf(o[(y & 1) * 2] + moved + u), b = floorf(o[(y & 1) * 2 + 1] + moved + u); if (a || b) for (size_t x = 0; x < w; x += 2) { int e = q[x], g = q[x + 1]; q[x] = e < 1023 ? CLAMP(e - a, 0, 1022) : e; q[x + 1] = g < 1023 ? CLAMP(g - b, 0, 1022) : g; } }
	}
	/* That level itself may be off: after 80 ms at gain 4 the frames without light came out 3 steps below the photo's own black, and white
	 * balance made a violet haze of the rest. Light is never as strong in red and blue as in green here: what the darkest places have
	 * alike in all three is no light. */
	float rest = 0, dark[3];
	{
		struct { float g, r, b; } t[PATCHES], x; int m = 0;
		for (int i = 0; i < PATCHES; i++) { float a[4] = { 0 }; gboolean ok = TRUE; for (int f = 0; f < s->n; f++) for (int k = 0; k < 4; k++) { ok = ok && s->seen[f][i][k] > -1e5f; a[k] += (s->seen[f][i][k] - way[f] - o[k]) / s->n; } if (ok) { t[m].g = (a[1] + a[2]) / 2; t[m].r = a[0]; t[m++].b = a[3]; } }
		const int few = MIN(32, m); for (int i = 0; i < few; i++) { int l = i; for (int k = i + 1; k < m; k++) if (t[k].g < t[l].g) l = k; x = t[i]; t[i] = t[l]; t[l] = x; }
		if (few == 32) {
			for (int k = 0; k < 3; k++) { for (int i = 0; i < few; i++) d[i] = k == 0 ? t[i].r : k == 1 ? t[i].g : t[i].b; dark[k] = middle(d, few); }
			const float rg = CLAMP(s->rg, .3, .85), bg = CLAMP(s->bg, .3, .85); rest = CLAMP(MIN((dark[0] - rg * dark[1]) / (1 - rg), (dark[2] - bg * dark[1]) / (1 - bg)), 0, 5);
		}
	}
	if (rest > .2f) for (int f = 0; f < s->n; f++) { guint16 *q = (guint16 *) s->f[f]; for (size_t y = 0; y < h; y++, q += w) { const int a = floorf(rest + (((y >> 1) * 5 + f * 3 + 4) & 7) / 8.f + .0625f); if (a) for (size_t x = 0; x < w; x++) if (q[x] < 1023) q[x] = MAX(q[x] - a, 0); } }
	g_free(d); g_message("black level: what the darkest places have in all colours %.2f", rest); g_message("black level: R %+.2f G %+.2f %+.2f B %+.2f against the table, moved %+.2f..%+.2f, light %.3f..%.3f", o[0], o[1], o[2], o[3], lo, hi, dim, bright);
}
/* The front sensor has a pattern of its own: every pixel is a little off, always the same way, 1.9 steps at full gain. That is as much
 * as the noise left after merging twenty frames, and no merging removes it from a still picture. Frames without light show the
 * same pattern as a covered lens (correlation .83), so nobody has to cover anything: the calibration takes 240 of them, and every
 * dark photo adds its own. Kept in 1/64 steps at gain 16, of which the last factor of two is digital; only the developing thread touches it. */
#define PATTERN_GAIN 7.5f
static struct { guint32 magic, w, h, n; gint16 d[]; } *pattern; static gsize pattern_size;
static char *pattern_file(const Model *m) { return g_strdup_printf("%s/camera-ppp/pattern-%s", g_get_user_data_dir(), m->sensor); }
static gboolean pattern_load(const Model *m)
{
	static gboolean tried; if (!m->front) return FALSE; if (tried) return pattern != NULL; tried = TRUE; const size_t n = (size_t) m->eng->w * m->eng->h; pattern_size = 16 + n * 2;
	g_autofree char *f = pattern_file(m); char *d; gsize z; if (!g_file_get_contents(f, &d, &z, NULL)) return FALSE; pattern = (void *) d;
	if (z != pattern_size || pattern->magic != 0x31505050 || pattern->w != (guint32) m->eng->w || pattern->h != (guint32) m->eng->h) g_clear_pointer((void **) &pattern, g_free); return pattern != NULL;
}
static void pattern_add(Shot *s, const guint8 *map, int stride)
{
	const int w = s->m->eng->w, h = s->m->eng->h; if (s->npat >= 256) return; if (!s->pat && !(s->pat = g_try_malloc0((size_t) w * h * 2))) return; const guint8 *src = map + (size_t) s->m->oy * stride + s->m->ox * 2; static __thread guint16 row[4224];
	for (int y = 0; y < h; y++, src += stride) { memcpy(row, src, w * 2); guint16 *o = s->pat + (size_t) y * w; for (int x = 0; x < w; x++) { guint v = (guint16) ((row[x] & 255) << 2 | row[x] >> 14); o[x] += MIN(v, 255); } }
	s->npat++;
}
static void pattern_learn(Shot *s)
{
	if (!s->pat || !s->npat) return; const int w = s->m->eng->w, h = s->m->eng->h; const size_t n = (size_t) w * h; pattern_load(s->m); if (pattern && pattern->n >= 600 && !s->dark) return;
	float mid[4]; enum { NS = 20000 }; float *q = g_new(float, NS); for (int k = 0; k < 4; k++) { for (int i = 0; i < NS; i++) q[i] = s->pat[(size_t) ((i * 7919ull % (h / 2)) * 2 + (k >> 1)) * w + (i * 104729ull % (w / 2)) * 2 + (k & 1)]; mid[k] = middle(q, NS); } g_free(q);
	if (mid[0] / s->npat > 24) { g_message("pattern: too much light"); return; }
	/* A lamp is seen even in the shortest frames, and would stay in the map as a faint picture of itself. Squares of 64 pixels of frames without light
	 * keep within .6 steps of the map, and within 1.4 of the middle when there is no map yet. */
	const gboolean known = pattern && pattern->n >= 60; float far = 0;
	for (int y = 0; y + 64 <= h; y += 64) for (int x = 0; x + 64 <= w; x += 64) {
		float a = 0; for (int j = y; j < y + 64; j++) for (int i = x; i < x + 64; i++) a += (s->pat[(size_t) j * w + i] - mid[(j & 1) * 2 + (i & 1)]) * (16 / DEEP_GAIN) / s->npat - (known ? pattern->d[(size_t) j * w + i] / 64.f : 0);
		far = MAX(far, fabsf(a) / 4096); }
	if (far > (known ? 1.25f : 2)) { g_message("pattern: a light in view, %.1f steps, not learned", far); return; }
	if (!pattern) { if (!(pattern = g_try_malloc0(pattern_size))) return; pattern->magic = 0x31505050; pattern->w = w; pattern->h = h; }
	const float a = 64.f * 16 / DEEP_GAIN / (pattern->n + s->npat), b = (float) pattern->n / (pattern->n + s->npat);
	for (int y = 0; y < h; y++) { const guint16 *p = s->pat + (size_t) y * w; gint16 *d = pattern->d + (size_t) y * w; for (int x = 0; x < w; x++) d[x] = CLAMP(lrintf(d[x] * b + (p[x] - mid[(y & 1) * 2 + (x & 1)]) * a), -32000, 32000); }
	pattern->n = MIN(pattern->n + s->npat, 100000); g_autofree char *f = pattern_file(s->m), *dir = g_path_get_dirname(f); g_mkdir_with_parents(dir, 0755); GError *e = NULL; if (!g_file_set_contents(f, (char *) pattern, pattern_size, &e)) { g_message("pattern: %s", e->message); g_error_free(e); }
	double v = 0; for (size_t i = 0; i < n; i += 101) { double t = CLAMP(pattern->d[i], -600, 600) / 64.; v += t * t; } g_message("pattern: %u frames without light by now, spread %.2f steps", pattern->n, sqrt(v / (n / 101 + 1)));
}
/* What one row of a frame has over the other rows, both colours by themselves: its samples against those of the same colour in the twelve
 * rows above and the twelve below, the median over sixteen parts of the row, so that a thing in the picture does not count. */
static void rows_seen(const guint16 *f, int w, int h, float (*o)[2])
{
	enum { P = 16, R = 24 }; float (*m)[P][2] = g_malloc(sizeof *m * h); const int part = w / P & ~1;
	for (int y = 0; y < h; y++) for (int p = 0; p < P; p++) { const guint16 *q = f + (size_t) y * w + p * part; guint a = 0, b = 0; for (int x = 0; x < part; x += 2) { a += q[x]; b += q[x + 1]; } m[y][p][0] = a * 2.f / part; m[y][p][1] = b * 2.f / part; }
	for (int y = 0; y < h; y++) for (int k = 0; k < 2; k++) {
		float d[P]; const int a = MAX(y - R, y & 1), b = MIN(y + R, h - 2 + (y & 1)); for (int p = 0; p < P; p++) { float t = -m[y][p][k]; for (int z = a; z <= b; z += 2) t += m[z][p][k]; d[p] = m[y][p][k] - t / ((b - a) / 2); }
		qsort(d, P, sizeof *d, by_float); o[y][k] = .25f * (d[P/2-2] + d[P/2-1] + d[P/2] + d[P/2+1]);
	}
	g_free(m);
}
/* Rows of this sensor stray from frame to frame, by a tenth of the noise of a sample; the eye finds the stripes at once. What changes from frame to
 * frame is no part of the scene and goes. What stays is taken for the rest of the noise only while it is as small as that must be. */
static void rows_find(Shot *s, float (**r)[2])
{
	const int w = s->m->eng->w, h = s->m->eng->h, n = s->n; for (int f = 0; f < n; f++) rows_seen((guint16 *) s->f[f], w, h, r[f]); if (n < 4) { for (int f = 0; f < n; f++) memset(r[f], 0, sizeof **r * h); return; }
	double v = 0; float (*mean)[2] = g_malloc0(sizeof *mean * h);
	for (int y = 0; y < h; y++) for (int k = 0; k < 2; k++) { float a = 0; for (int f = 0; f < n; f++) a += r[f][y][k]; a /= n; for (int f = 0; f < n; f++) v += (r[f][y][k] - a) * (r[f][y][k] - a); mean[y][k] = a; }
	const float sd = sqrt(v / h / 2 / (n - 1)), most = 2.5f * sd / sqrtf(n); int kept = 0;
	for (int y = 0; y < h; y++) for (int k = 0; k < 2; k++) { const float stay = fabsf(mean[y][k]) < most ? 0 : mean[y][k]; kept += stay != 0; for (int f = 0; f < n; f++) r[f][y][k] = CLAMP(r[f][y][k] - stay, -4 * sd, 4 * sd); }
	g_free(mean); g_message("rows: %.2f steps from frame to frame, %d of %d left alone", sd, kept, h * 2);
}
/* Front, long shots. All that is not light goes in one step, off samples that nothing has cut or rounded yet: the black level, the
 * pattern of the sensor, the strays of the rows.
 * The level: the sensor sets it for every frame anew (nudge), up to three steps off, for every colour site by itself. The same patches of the scene in
 * all frames tell how the frames differ; the mean of the burst is then compared with the mean of as many frames without light. */
static void dark_fix(Shot *s)
{
	const PppEngine *e = s->m->eng; const int w = e->w, h = e->h, n = s->n; if (n < 1 || !s->nbk) return; float table[4], o[4], shift[32][4], *d = g_new(float, PATCHES), far = 0; e->black_sites(s->gain, table); black_found(s, o);
	for (int k = 0; k < 4; k++) {
		static float mean[PATCHES]; for (int i = 0; i < PATCHES; i++) { mean[i] = 0; for (int f = 0; f < n; f++) mean[i] += s->seen[f][i][k] / n; }
		float all = 0; for (int f = 0; f < n; f++) { int c = 0; for (int i = 0; i < PATCHES; i++) if (mean[i] > -1e3f && mean[i] < 60) d[c++] = s->seen[f][i][k] - mean[i]; shift[f][k] = c < 50 ? 0 : CLAMP(middle(d, c), -12, 12); all += shift[f][k] / n; }
		for (int f = 0; f < n; f++) { shift[f][k] -= all; far = MAX(far, fabsf(shift[f][k])); }
	}
	g_free(d); g_message("black level: R %+.2f G %+.2f %+.2f B %+.2f against the table, frames differ by up to %.2f", o[0], o[1], o[2], o[3], far);
	float (*r[32])[2]; for (int f = 0; f < n; f++) r[f] = g_malloc(sizeof **r * h); if (g_getenv("PPP_NO_ROWS")) for (int f = 0; f < n; f++) memset(r[f], 0, sizeof **r * h); else rows_find(s, r);
	/* only as much of the pattern as is surely pattern, not the noise of the few frames it was seen in; weaker at less gain */
	const gboolean known = s->gain >= 1.5f && pattern_load(s->m) && !g_getenv("PPP_NO_PATTERN"); const int k = known ? lrintf(1024 * DEEP_GAIN / 16 * powf(MIN(s->gain / DEEP_GAIN, 1), .62f) * pattern->n / (pattern->n + 31)) : 0, push = lrintf(s->push * 256);
	for (int f = 0; f < n; f++) for (int y = 0; y < h; y++) {
		guint16 *q = (guint16 *) s->f[f] + (size_t) y * w; const gint16 *p = known ? pattern->d + (size_t) y * w : NULL; int off[8];
		/* 1/256 steps; what rounding takes from one sample it gives to the next, over eight samples and eight frames */
		for (int i = 0; i < 8; i++) { const int c = (y & 1) * 2 + (i & 1); off[i] = lrintf(((e->black10 + table[c] + o[c] + shift[f][c] + r[f][y][i & 1]) * s->push - DEEP_BLACK) * 256) - ((((y >> 1) * 5 + (i >> 1) * 3 + f * 3) & 7) * 32 + 16); }
		for (int x = 0; x < w; x++) { const int v = q[x], t = (v * push - off[x & 7] - (p ? ((p[x] * k >> 8) * push >> 8) : 0)) >> 8; q[x] = v < 1023 ? CLAMP(t, 0, 1022) : v; }
	}
	for (int f = 0; f < n; f++) g_free(r[f]);
	/* the colour of the light too: the viewfinder judges it by single frames, here are twenty */
	{ static float cells[48 * 64][3]; memset(cells, 0, sizeof cells); for (int cy = 1; cy < 48; cy++) for (int cx = 1; cx < 64; cx++) {
		const int x0 = cx * (w / 64) & ~1, y0 = cy * (h / 49) & ~1; int sum[3] = { 0 }; gboolean clip = FALSE;
		for (int f = 0; f < n; f++) for (int j = 2; j < 18; j += 4) { const guint16 *a = (guint16 *) s->f[f] + (size_t) (y0 + j) * w + x0, *b = a + w; for (int i = 0; i < 16; i += 2) { sum[0] += a[i]; sum[1] += a[i + 1] + b[i]; sum[2] += b[i + 1]; clip |= MAX(a[i + 1], b[i]) > 960; } }
		if (!clip) for (int c = 0; c < 3; c++) cells[cy * 64 + cx][c] = sum[c] / (float) (n * 32 * (c == 1 ? 2 : 1)) / 4 - DEEP_BLACK / 4.f; }
	  for (int i = 0; i < 48 * 64; i++) for (int c = 0; c < 3; c++) cells[i][c] *= 3; /* it asks four steps of green of a cell of one frame, a little over one will do here */
	  float rg, bg; e->scene(s->gain * s->push, s->us * s->gain * s->push); /* how dark it is: lamps may be greener than daylight */ e->light_from_cells(cells, &rg, &bg); double all[3] = { 0 }; for (int i = 0; i < 48 * 64; i++) for (int c = 0; c < 3; c++) all[c] += cells[i][c] * 4 / 3 / (47 * 63); g_message("light: %.3f %.3f, the viewfinder said %.3f %.3f; R %.2f G %.2f B %.2f steps", rg, bg, s->rg, s->bg, all[0], all[1], all[2]); s->rg = rg; s->bg = bg; }
	s->gain *= s->push;
}
/* a frame as it is, copied by rows */
static guint8 *take10(const Model *m, const guint8 *map, int stride)
{
	const int w = m->eng->w, h = m->eng->h; guint16 *d = g_malloc((size_t) w * h * 2); static __thread guint16 row[4224]; const guint8 *src = map + (size_t) m->oy * stride + m->ox * 2;
	for (int y = 0; y < h; y++, src += stride) { memcpy(row, src, w * 2); guint16 *o = d + (size_t) y * w; for (int x = 0; x < w; x++) o[x] = (row[x] & 255) << 2 | row[x] >> 14; } return (guint8 *) d;
}
/* On the way every colour site is brought to the same black level. The correction is a fraction of a step, so it is dithered over
 * rows and frames: eight frames, or eight rows of a colour, add up to the exact value. */
static guint8 *pack10(const Model *m, const guint8 *map, int stride, float gain, const float *more)
{
	static gint turn; const int w = m->eng->w, h = m->eng->h, k = g_atomic_int_add(&turn, 1); float over[4]; m->eng->black_sites(gain, over); if (more) for (int i = 0; i < 4; i++) over[i] += more[i];
	guint16 *dst = g_malloc((size_t) w * h * 2), row[4224]; const guint8 *src = map + (size_t) m->oy * stride + m->ox * 2;
	for (int y = 0; y < h; y++, src += stride) {
		guint16 *d = dst + (size_t) y * w; const float u = (((y >> 1) * 5 + k * 3) & 7) / 8.f + .0625f; const int a = floorf(over[(y & 1) * 2] + u), b = floorf(over[(y & 1) * 2 + 1] + u);
		memcpy(row, src, w * 2); for (int x = 0; x < w; x += 2) { int p = ((row[x] & 255) << 2 | row[x] >> 14), q = ((row[x + 1] & 255) << 2 | row[x + 1] >> 14); d[x] = p < 1023 ? MAX(p - a, 0) : p; d[x + 1] = q < 1023 ? MAX(q - b, 0) : q; }
	}
	return (guint8 *) dst;
}
static void pack(const Model *m, const guint8 *map, int stride, guint8 *dst)
{
	const int w = m->eng->w, h = m->eng->h; const guint8 *src = map + (size_t) m->oy * stride + m->ox * 2;
	for (int y = 0; y < h; y++, src += stride, dst += w) {
		int x = 0;
#ifdef __ARM_NEON
		for (; x + 16 <= w; x += 16) vst1q_u8(dst + x, vld2q_u8(src + 2 * x).val[0]);
#endif
		for (; x < w; x++) dst[x] = src[2 * x];
	}
}
static gint pending, pending_mb;   /* photos in work, and the memory their frames take */
static void put(GByteArray *a, guint32 v, int n) { while (n--) { guint8 b = v; g_byte_array_append(a, &b, 1); v >>= 8; } }
static void entry(GByteArray *a, int tag, int type, guint32 count, guint32 v) { put(a, tag, 2); put(a, type, 2); put(a, count, 4); put(a, v, 4); }
static GByteArray *exif(const Shot *s, gboolean draft)
{
	GByteArray *a = g_byte_array_new(); g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(s->when); /* of the shutter: draft and photo must not differ, the gallery sorts by it */ g_autofree char *d = g_date_time_format(t, "%Y:%m:%d %H:%M:%S");
	g_byte_array_append(a, (const guint8 *) "Exif\0\0II*\0", 10); put(a, 8, 4);
	const int DATA = 8 + 2 + (5 + draft) * 12 + 4, SUB = DATA + 8 + 16 + 20 + (draft ? 20 : 0), SDATA = SUB + 2 + 5 * 12 + 4;
	put(a, 5 + draft, 2); if (draft) entry(a, 0x10e, 2, sizeof PPP_DRAFT, DATA + 44); entry(a, 0x10f, 2, 7, DATA); entry(a, 0x110, 2, 14, DATA + 8); entry(a, 0x112, 3, 1, s->orient); entry(a, 0x132, 2, 20, DATA + 24); entry(a, 0x8769, 4, 1, SUB); put(a, 0, 4);
	char mk[8] = "PINE64", md[16] = "PinePhone Pro"; g_byte_array_append(a, (guint8 *) mk, 8); g_byte_array_append(a, (guint8 *) md, 16); g_byte_array_append(a, (guint8 *) d, 20); if (draft) { char mark[20] = PPP_DRAFT; g_byte_array_append(a, (guint8 *) mark, 20); }
	put(a, 5, 2); entry(a, 0x829a, 5, 1, SDATA); entry(a, 0x829d, 5, 1, SDATA + 8); entry(a, 0x8827, 3, 1, MIN(65535, lrint(s->gain * 100))); entry(a, 0x9003, 2, 20, SDATA + 24); entry(a, 0x920a, 5, 1, SDATA + 16); put(a, 0, 4);
	put(a, lrint(s->us), 4); put(a, 1000000, 4); put(a, s->m->fnumber, 4); put(a, 10, 4); put(a, s->m->focal, 4); put(a, 100, 4); g_byte_array_append(a, (guint8 *) d, 20); return a;
}
/* one JPEG in memory: channels 3 (colour, full detail, with the photo's data) or 1 */
static guint8 *pack_jpeg(const Shot *s, const guint8 *px, int channels, size_t line, int w, int h, int quality, gboolean draft, unsigned long *size)
{
	struct jpeg_compress_struct c; struct jpeg_error_mgr e; guint8 *out = NULL; *size = 0; c.err = jpeg_std_error(&e); jpeg_create_compress(&c); jpeg_mem_dest(&c, &out, size);
	c.image_width = w; c.image_height = h; c.input_components = channels; c.in_color_space = channels == 3 ? JCS_RGB : JCS_GRAYSCALE; jpeg_set_defaults(&c); jpeg_set_quality(&c, quality, TRUE); if (draft) c.dct_method = JDCT_IFAST; else c.comp_info[0].h_samp_factor = c.comp_info[0].v_samp_factor = 1; jpeg_start_compress(&c, TRUE);
	if (channels == 3) { GByteArray *x = exif(s, draft); jpeg_write_marker(&c, JPEG_APP0 + 1, x->data, x->len); g_byte_array_unref(x); }
	while (c.next_scanline < c.image_height) { JSAMPROW r = (JSAMPROW) px + c.next_scanline * line; jpeg_write_scanlines(&c, &r, 1); }
	jpeg_finish_compress(&c); jpeg_destroy_compress(&c); return out;
}
/* Beside its place first, so that nobody sees half a photo. A draft that is gone from there was deleted: what it stood for does not come back. */
static gboolean put_file(const Shot *s, const guint8 *d, size_t n)
{
	g_autofree char *tmp = g_strconcat(s->path, ".part", NULL); FILE *f = fopen(tmp, "wb"); gboolean ok = f && fwrite(d, 1, n, f) == n; if (f) ok = fclose(f) == 0 && ok;
	if (ok && s->drafted && access(s->path, F_OK)) { g_message("deleted before it was ready: %s", s->path); unlink(tmp); return TRUE; }
	if (ok && rename(tmp, s->path) == 0) return TRUE; const int e = errno; unlink(tmp); errno = e; return FALSE;
}
/* No photo will replace the draft: it is the photo now and must not promise a better one. */
static void unmark(const Shot *s)
{
	char b[1024]; int f = s->drafted ? open(s->path, O_RDWR | O_CLOEXEC) : -1; if (f < 0) return; const ssize_t n = pread(f, b, sizeof b, 0); const char *at = n > 0 ? memmem(b, n, PPP_DRAFT, strlen(PPP_DRAFT)) : NULL;
	if (at) { char blank[] = PPP_DRAFT; memset(blank, ' ', sizeof blank - 1); if (pwrite(f, blank, sizeof blank - 1, at - b) < 0) g_message("draft: %s", g_strerror(errno)); } close(f);
}
/* rep: may be NULL; its gain map makes the photo shine on HDR screens */
static gboolean write_jpeg(const Shot *s, const guint8 *rgb, const PppReport *rep)
{
	const int W = s->m->eng->out_w, H = s->m->eng->out_h; const double cut = s->zoom >= 1.95 ? s->zoom / 2 : s->zoom; /* the fine grid already covers the middle half */
	const int w = (int) (W / cut) & ~7, h = (int) (H / cut) & ~7, x0 = (W - w) / 2, y0 = (H - h) / 2; unsigned long n, m; guint8 *out = pack_jpeg(s, rgb + ((size_t) y0 * W + x0) * 3, 3, (size_t) W * 3, w, h, 93, FALSE, &n);
	if (rep && rep->gain) {
		const int gw = rep->gain_w * (gint64) w / W, gh = rep->gain_h * (gint64) h / H; guint8 *map = pack_jpeg(s, rep->gain + (size_t) ((rep->gain_h - gh) / 2) * rep->gain_w + (rep->gain_w - gw) / 2, 1, rep->gain_w, gw, gh, 88, FALSE, &m); size_t all; guint8 *both = ultrahdr_join(out, n, map, m, rep->gain_max, &all);
		free(map); if (both) { free(out); out = both; n = all; }
	}
	const gboolean ok = put_file(s, out, n); free(out); return ok;
}
static gboolean finished(gpointer p)
{
	Shot *s = p; g_atomic_int_add(&pending, -1); g_atomic_int_add(&pending_mb, -s->mb); if (s->done) s->done(s->path, s->error, s->secs, s->used, s->data); g_free(s->path); g_free(s->error); g_free(s); return G_SOURCE_REMOVE;
}
static char *defect_file(const Model *m) { return g_strdup_printf("%s/camera-ppp/dark-%s", g_get_user_data_dir(), m->sensor); }
static void defects_load(const Model *m)
{
	static gboolean loaded[2]; if (loaded[m->front]) return; loaded[m->front] = TRUE; g_autofree char *f = defect_file(m); char *d; gsize n;
	if (g_file_get_contents(f, &d, &n, NULL)) m->eng->set_defects((const unsigned *) d, n / sizeof(unsigned)); /* kept for good */
}
static int by_value(const void *a, const void *b) { return *(const int *) a - *(const int *) b; }
static void calibrate(Shot *s)
{
	/* First half at the lowest sensitivity and a long exposure: only true defects stand out.
	 * Second half at medium sensitivity: those that wake up in the evening. */
	const int w = s->m->eng->w, h = s->m->eng->h, half = s->n / 2; size_t n = (size_t) w * h; guint8 *mark = g_malloc0(n); guint16 *sum = g_malloc(n * 2); int count[2] = { 0 }; double mean[2]; float limit[2];
	for (int p = 0; p < 2 && !s->error; p++) {
		memset(sum, 0, n * 2); for (int i = 0; i < half; i++) for (size_t k = 0; k < n; k++) sum[k] += s->f[p * half + i][k];
		double m = 0; for (size_t k = 0; k < n; k += 97) m += sum[k]; mean[p] = m / (n / 97 + 1) / half - s->m->eng->black; if (mean[p] > 4) { s->error = g_strdup("Слишком светло: закройте объектив плотнее"); break; }
#define REST(k) ({ int a = sum[k - 2], b = sum[k + 2], c = sum[k - 2 * w], d = sum[k + 2 * w]; sum[k] - (a + b + c + d - MIN(MIN(a, b), MIN(c, d)) - MAX(MAX(a, b), MAX(c, d))) / 2; })
		/* spread of ordinary pixels, from the middle half of a sample */
		enum { NS = 40000 }; int *q = g_new(int, NS); for (int i = 0; i < NS; i++) { size_t k = (size_t) (2 + i * 7919ull % (h - 4)) * w + 2 + i * 104729ull % (w - 4); q[i] = REST(k); } qsort(q, NS, sizeof *q, by_value); float sd = MAX((q[NS * 3 / 4] - q[NS / 4]) / 1.35f, .5f); g_free(q);
		int t = lrintf(MAX(8 * sd, 1.5f * half)); limit[p] = t / (float) half;
		for (int y = 2; y < h - 2; y++) for (int x = 2; x < w - 2; x++) { size_t k = (size_t) y * w + x; int r = REST(k); if (ABS(r) > t) { if (!mark[k]) count[p]++; mark[k] = 1; } }
	}
	if (!s->error && count[0] + count[1] > (int) (n / 300)) s->error = g_strdup("На матрицу попадает свет: закройте объектив плотнее");
	if (!s->error) {
		GArray *bad = g_array_new(FALSE, FALSE, sizeof(unsigned)); for (size_t k = 0; k < n; k++) if (mark[k]) { unsigned v = k; g_array_append_val(bad, v); }
		g_autofree char *f = defect_file(s->m), *dir = g_path_get_dirname(f); g_mkdir_with_parents(dir, 0755); GError *e = NULL;
		if (!g_file_set_contents(f, bad->data, bad->len * sizeof(unsigned), &e)) { s->error = g_strdup(e->message); g_error_free(e); g_array_free(bad, TRUE); }
		else { g_free(s->path); s->path = g_strdup_printf("Готово. Дефектных пикселей: %u", bad->len); s->m->eng->set_defects((const unsigned *) bad->data, bad->len); g_array_free(bad, FALSE); }
	}
	g_message("dark frames: level %.2f and %.2f, limits %.1f and %.1f, %d + %d defects, %s", mean[0], s->error ? 0 : mean[1], limit[0], limit[1], count[0], count[1], s->error ? s->error : "saved"); g_free(sum); g_free(mark);
}
static void work(gpointer p, gpointer data)
{
	(void) data; Shot *s = p; if (s->dark) { if (s->n) calibrate(s); pattern_learn(s); g_free(s->pat); for (int i = 0; i < s->n; i++) g_free(s->f[i]); g_idle_add(finished, s); return; } const PppEngine *e = s->m->eng; guint8 *rgb = g_try_malloc((size_t) e->out_w * e->out_h * 3); PppShot in = { s->gain, s->rg, s->bg, s->ev, s->zoom >= 1.95 ? 2 : 0, 10, s->plain, 0 }; PppReport r = { 0 };
#ifdef PPP_BURST
	PPP_BURST(s); /* tools/deep.c */
#endif
	if (s->deep) { dark_fix(s); in.gain = s->gain; in.wb_r = s->rg; in.wb_b = s->bg; in.black10 = DEEP_BLACK; } else black_fix(s);
	if (s->fixed && !s->deep && !s->m->front && s->n) { /* several times the light of a viewfinder frame, and black is known */ float rg, bg; e->scene(s->gain, s->us * s->gain); e->estimate_light(s->f[0], e->w * 2, 2, &rg, &bg); g_message("light: %.3f %.3f, the viewfinder said %.3f %.3f", rg, bg, s->rg, s->bg); in.wb_r = s->rg = rg; in.wb_b = s->bg = bg; }
	g_free(s->seen); s->seen = NULL; pattern_learn(s); g_free(s->pat); s->pat = NULL;
	if (s->raw) { /* the burst itself, for tools/develop and the lab scripts */
		g_autofree char *dir = g_strconcat(s->path, ".raw", NULL); g_mkdir_with_parents(dir, 0755); g_autofree char *m = g_strdup_printf("%s/00.txt", dir), *t = g_strdup_printf("focus 0\nexposure_us %.1f\ngain %.4f\ncount %d\nbits 10\nblack %g\nlight %.4f %.4f\n", s->us, s->gain, s->n, in.black10, s->rg, s->bg); g_file_set_contents(m, t, -1, NULL);
		for (int i = 0; i < s->n; i++) { g_autofree char *q = g_strdup_printf("%s/00-%02d.raw", dir, i); FILE *f = fopen(q, "wb"); if (f) { fwrite(s->f[i], e->w * 2, e->h, f); fclose(f); } }
		for (int i = 0; i < s->nshort; i++) { g_autofree char *q = g_strdup_printf("%s/01-%02d.raw", dir, i); FILE *f = fopen(q, "wb"); if (f) { fwrite(s->f[s->n + i], e->w * 2, e->h, f); fclose(f); } }
		if (s->nshort) { g_autofree char *q = g_strdup_printf("%s/01.txt", dir), *v = g_strdup_printf("focus 0\nexposure_us %.1f\ngain %.4f\ncount %d\nbits 10\n", s->sus, s->sgain, s->nshort); g_file_set_contents(q, v, -1, NULL); }
	}
	if (s->nshort) { in.shorts = s->nshort; in.less = s->us * s->gain / (s->sus * s->sgain); in.short_gain = s->sgain; }
	if (!rgb || e->develop(s->f, s->n + s->nshort, &in, rgb, &r)) s->error = g_strdup("Не хватило памяти для обработки"); else if (!write_jpeg(s, rgb, &r)) s->error = g_strdup_printf("Не удалось сохранить снимок: %s", g_strerror(errno));
	if (s->error) unmark(s); for (int i = 0; i < s->n + s->nshort; i++) g_free(s->f[i]);
	free(r.gain); g_free(rgb); s->used = r.used; s->secs = (g_get_monotonic_time() - s->t0) / 1e6;
	g_message("shot: %d/%d frames, %.0f us x%.1f, shake %.1f px, align %.0f merge %.0f finish %.0f ms, saved after %.1f s", r.used, s->n, s->us, s->gain, r.shake, r.ms_align, r.ms_merge, r.ms_finish, s->secs);
	if (s->nshort) g_message("short frames: %d of %.0f us x%.2f, %.1f times less, %.3f %% of the photo", s->nshort, s->sus, s->sgain, in.less, r.burnt * 100);
	g_idle_add(finished, s);
}

/* one photo at a time; the queue outlives the camera, so it can be closed at once */
static void submit(Shot *s)
{
	static GThreadPool *pool; static gsize once; if (g_once_init_enter(&once)) { pool = g_thread_pool_new(work, NULL, 1, TRUE, NULL); g_once_init_leave(&once, 1); } g_thread_pool_push(pool, s, NULL);
}
typedef struct { char *path; PppDrafted fn; gpointer data; } Told;
static gboolean draft_done(gpointer p) { Told *t = p; t->fn(t->path, t->data); g_free(t->path); g_free(t); return G_SOURCE_REMOVE; }
/* The burst, its short frames and the draft may come on three threads: whoever is last hands the shot over. So the frames stay whole
 * while the draft is made of them, and a draft is never later than the photo. Of a shot that was broken off the draft remains, as a plain photo. */
static void part_done(Shot *s)
{
	if (!g_atomic_int_dec_and_test(&s->parts)) return;
	if (!s->error) { if (s->drafted && s->tell) { Told *t = g_new(Told, 1); *t = (Told) { g_strdup(s->path), s->tell, s->tell_data }; g_idle_add(draft_done, t); } submit(s); return; }
	for (int i = 0; i < s->n + s->nshort; i++) g_free(s->f[i]); g_free(s->seen); g_free(s->pat); unmark(s); g_idle_add(finished, s);
}
/* The burst is there; now a few frames of less light for what is burnt out in it. Less gain first, that holds more light a
 * pixel; then less time, in whole 10 ms steps where lamps could flicker. With the lock held. */
static void brief(PppCamera *c, Shot *s, float us, float gain)
{
	const float least = PPP_LEAST_GAIN(c), all = us * gain / (us * gain < 10000 ? 8 : 12), g = CLAMP(gain / 12, least, 16); float t = all / g;
	if (t > 10000) t = floorf(t / 10000) * 10000;
	if (!s->fixed) { c->saved_us = c->tus; c->saved_gain = c->tgain; }
	s->brief = TRUE; c->hold = 100; ppp_expose(c, t, g); c->wskip = 1;
}
/* what the photo will roughly look like, long before it is developed */
typedef struct { GBytes *rgb; int w, h, orient; PppQuick fn; gpointer data; } Quick;
static gboolean quick_done(gpointer p) { Quick *q = p; q->fn(q->rgb, q->w, q->h, q->orient, q->data); g_bytes_unref(q->rgb); g_free(q); return G_SOURCE_REMOVE; }
/* From one frame, four sites of every colour a pixel, curve as in the viewfinder; white is found in the frame as develop does it, a night
 * shot has more light than the viewfinder had. d: samples a pixel each way, without zoom. */
static guint8 *rough(const Shot *s, const guint8 *frame, const float *over, int d, int *pw, int *ph)
{
	const guint16 *raw = (const guint16 *) frame; const PppEngine *e = s->m->eng; const int zw = e->out_w / s->zoom + .5, zh = e->out_h / s->zoom + .5, st = MAX(2, (int) (d / s->zoom + .5) & ~1), in = st / 2 & ~1, w = *pw = zw / st, h = *ph = zh / st, x0 = (e->w - zw) / 2 & ~1, y0 = (e->h - zh) / 2 & ~1;
	guint8 *o = g_malloc((size_t) w * h * 3), *q = o, gamma[1025]; float m[9], g[3], curve[1025], lens[3][17], light[48 * 64], black[3]; e->color(s->rg, s->bg, m, g);
	/* curve: what light is multiplied with, by the top bits of its float, 64 steps a stop from 2^-12 */
	for (int i = 0; i <= 1024; i++) { float L = (i >> 6) + log2f(1 + ((i & 63) + .5f) / 64) - 12, t = CLAMP((L + 12) * 10, 0, 159.9f); int n = t; t -= n; curve[i] = exp2f(CAL_TONE[n] + t * (CAL_TONE[n + 1] - CAL_TONE[n]) + .3f * (L + 1) - L); gamma[i] = lrintf(255 * powf(i / 1024.f, 2 / 2.2f)); }
	for (int i = 0; i < 3; i++) { black[i] = e->black10 * 4 + (over ? i == 1 ? (over[1] + over[2]) * 2 : over[i ? 3 : 0] * 4 : 0); g[i] /= 16 * 239; }
	for (int i = 0; i < 48 * 64; i++) {
		const int y = (i / 64 * 2 + 1) * e->h / 96, x = (i % 64 * 2 + 1) * e->w / 128; const guint16 *r = raw + (size_t) (y & ~1) * e->w + (x & ~1); const float v[3] = { r[0] * 4, (r[1] + r[e->w]) * 2, r[e->w + 1] * 4 }; float p[3];
		for (int j = 0; j < 3; j++) p[j] = MIN(MAX(v[j] - black[j], 0) * g[j], 1) * e->lens_table(j)[y * 16 / e->h * 17 + x * 16 / e->w]; light[i] = 0; for (int j = 0; j < 3; j++) light[i] += (.2126f * m[j] + .7152f * m[3 + j] + .0722f * m[6 + j]) * p[j];
	}
	qsort(light, 48 * 64, sizeof *light, by_float); const float k = exp2f(s->ev) / MAX(light[48 * 64 * 97 / 100], .02f / s->push);
	for (int y = 0; y < h; y++) {
		const guint16 *r0 = raw + (size_t) (y0 + y * st) * e->w + x0, *r1 = r0 + (size_t) in * e->w; const int W = e->w; float fy = (y0 + y * st) * 16.f / e->h; const int ly = fy; fy -= ly;
		for (int i = 0; i < 3; i++) { const float *t = e->lens_table(i) + ly * 17; for (int x = 0; x < 17; x++) lens[i][x] = (t[x] + fy * (t[x + 17] - t[x])) * k; }
		for (int x = 0; x < w; x++, r0 += st, r1 += st, q += 3) {
			float v[3] = { r0[0] + r0[in] + r1[0] + r1[in], (r0[1] + r0[in + 1] + r1[1] + r1[in + 1] + r0[W] + r0[W + in] + r1[W] + r1[W + in]) * .5f, r0[W + 1] + r0[W + in + 1] + r1[W + 1] + r1[W + in + 1] }, p[3], fx = (x0 + x * st) * 16.f / W; const int lx = fx; fx -= lx;
			for (int i = 0; i < 3; i++) v[i] = MIN(MAX(v[i] - black[i], 0) * g[i], 1) * (lens[i][lx] + fx * (lens[i][lx + 1] - lens[i][lx]));
			for (int i = 0; i < 3; i++) p[i] = MAX(m[3*i] * v[0] + m[3*i+1] * v[1] + m[3*i+2] * v[2], 0);
			union { float f; gint32 i; } l = { .2126f * p[0] + .7152f * p[1] + .0722f * p[2] }; const float f = curve[CLAMP((l.i >> 17) - ((127 - 12) << 6), 0, 1024)]; for (int i = 0; i < 3; i++) p[i] *= f;
			const float top = MAX(p[0], MAX(p[1], p[2])), ov = top - .75f; if (ov > 0) { /* clipped colours go to white, as in the photo */ const float t = .75f + .25f * ov / (ov + .25f), a = ov * ov / (ov * ov + 2.2f); for (int i = 0; i < 3; i++) p[i] = p[i] * t / top * (1 - a) + t * a; }
			for (int i = 0; i < 3; i++) q[i] = gamma[(int) (sqrtf(MIN(p[i], 1)) * 1024)];
		}
	}
	return o;
}
/* The draft: a quarter of the width, more than the screen shows. Below the camera, the viewfinder and the copying in rank, above the
 * development of other photos, which only takes what nobody wants. */
#define DRAFT_STEP 4
typedef struct { Shot *s; float over[4]; gboolean moved; } Draft;
static gpointer draft_run(gpointer p)
{
	Draft *d = p; Shot *s = d->s; const gint64 t = g_get_monotonic_time(); setpriority(PRIO_PROCESS, 0, 10); /* on Linux: of this thread */
	int w, h; unsigned long n; guint8 *rgb = rough(s, s->f[0], d->moved ? d->over : NULL, DRAFT_STEP, &w, &h), *out = pack_jpeg(s, rgb, 3, (size_t) w * 3, w, h, 85, TRUE, &n); g_free(rgb);
	s->drafted = put_file(s, out, n); free(out); g_message("draft: %dx%d, %.0f ms, %s %.0f ms after the shutter", w, h, (g_get_monotonic_time() - t) / 1e3, s->drafted ? "saved" : "NOT saved", (g_get_monotonic_time() - s->t0) / 1e3);
	g_free(d); part_done(s); return NULL;
}
/* the first frame of a shot is there: a small picture for the window at once, the draft on a thread of its own */
static void first_look(PppCamera *c, Shot *s, const float *over)
{
	if (c->quick) { int w, h; guint8 *o = rough(s, s->f[0], over, 16, &w, &h); Quick *z = g_new(Quick, 1); *z = (Quick) { g_bytes_new_take(o, w * h * 3), w, h, s->orient, c->quick, c->quick_data }; g_idle_add(quick_done, z); }
	Draft *d = g_new0(Draft, 1); *d = (Draft) { .s = s, .moved = over != NULL }; s->tell = c->drafted; s->tell_data = c->drafted_data; if (over) memcpy(d->over, over, sizeof d->over);
	g_atomic_int_inc(&s->parts); g_thread_unref(g_thread_new("draft", draft_run, d));
}
void ppp_camera_set_quick(PppCamera *c, PppQuick fn, gpointer data) { c->quick = fn; c->quick_data = data; }
void ppp_camera_set_drafted(PppCamera *c, PppDrafted fn, gpointer data) { c->drafted = fn; c->drafted_data = data; }

/* Copying a frame out of the driver's memory, which no cache covers, takes two to three times as long as the next one takes to come.
 * Done on the camera thread it left the viewfinder, metering and the end of the burst up to 1.5 s behind; now the frame is kept
 * from the driver until this thread has been there. */
typedef struct { PppCamera *c; Shot *s; int slot, id; gboolean whole; } Copy;
static void copy_run(gpointer p, gpointer data)
{
	(void) data; Copy *k = p; PppCamera *c = k->c; Shot *s = k->s; const Buf *b = &c->b[k->id]; s->f[k->slot] = k->whole ? take10(c->m, b->map, c->stride) : pack10(c->m, b->map, c->stride, b->gain, NULL);
	if (!k->slot) { float over[4]; c->m->eng->black_sites(b->gain, over); first_look(c, s, k->whole ? over : NULL); }
	g_mutex_lock(&c->lock); queue(c, k->id); c->nfrozen--; g_mutex_unlock(&c->lock); part_done(s); g_free(k);
}
/* under the lock; the buffer is not to be among those held */
static void copy(PppCamera *c, Shot *s, int slot, int id, gboolean whole)
{
	static GThreadPool *pool; if (!pool) pool = g_thread_pool_new(copy_run, NULL, 1, FALSE, NULL);
	Copy *k = g_new(Copy, 1); *k = (Copy) { c, s, slot, id, whole }; c->nfrozen++; g_atomic_int_inc(&s->parts); g_thread_pool_push(pool, k, NULL);
}
static gpointer run(gpointer p)
{
	PppCamera *c = p; int misses = 0; Gyro *gyro = NULL;
	while (!g_atomic_int_get(&c->quit)) {
		struct pollfd f = { c->vfd, POLLIN, 0 }; int k = poll(&f, 1, 500);
		if (k <= 0) { if (++misses >= 6) { g_mutex_lock(&c->lock); if (!c->failure) c->failure = g_strdup("Камера перестала присылать кадры"); g_mutex_unlock(&c->lock); } continue; }
		misses = 0; struct v4l2_plane pl = { 0 }; struct v4l2_buffer b = { .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &pl };
		if (ioctl(c->vfd, VIDIOC_DQBUF, &b)) { if (errno == EAGAIN || errno == EINTR) continue; g_mutex_lock(&c->lock); if (!c->failure) c->failure = g_strdup_printf("Ошибка камеры: %s", g_strerror(errno)); g_mutex_unlock(&c->lock); break; }
		Buf *q = &c->b[b.index]; if (b.flags & V4L2_BUF_FLAG_ERROR) { queue(c, b.index); continue; }
		g_mutex_lock(&c->lock);
		gint64 t = ppp_stamp(&b); double ms = c->last ? (t - c->last) / 1e3 : 0; if (c->last && t > c->last) c->fps += .1 * (1e6 / (t - c->last) - c->fps); c->last = t;
		/* Frames that were waiting before the change do not count: with a photo being developed they pile up, and a night shot took old ones for new. */ if (c->settle && t > c->set_at && --c->settle == 0) { c->us = c->tus; c->gain = c->tgain; }
		q->us = c->us; q->gain = c->gain; q->focus = c->fpos; q->steady = !c->settle && !c->fwait; q->seq = ++c->seq;
		Shot *w = c->want; gboolean taken = FALSE;
		if (w && !w->n && (w->plan || !w->fixed) && c->settle && g_get_monotonic_time() - w->t0 < 1500000) c->wskip = c->tus < 10000 ? 3 : 1; /* the exposure is still being found: its frame is to be metered before it counts, three where a lamp flickers through it */
		if (w) { if (c->settle || c->fwait || (!w->n && c->fstate == PPP_FOCUS_SEEKING && g_get_monotonic_time() - w->t0 < (c->sweep ? 2000000 : 900000))) w = NULL; else if (c->wskip) { c->wskip--; w = NULL; } else if (w->plan) { if (long_plan(c, w)) { gyro = c->gyro; c->gyro = NULL; } w = NULL; } }
		g_mutex_unlock(&c->lock); if (gyro) { gyro_close(gyro); gyro = NULL; } /* screen rotation asks the same sensor */
		if (w && w->astro) { /* astro: hand the frame over when the worker is free, else let it go */
			if (w->nbk < NBLACK) { /* first the black level, once it has come to rest */
				if (g_get_monotonic_time() - w->t0 > 3200000) black_frame(w, q->map, c->stride, q->gain);
				if (w->nbk == NBLACK) { black_found(w, w->over); g_message("black level: R %+.2f G %+.2f %+.2f B %+.2f against the table", w->over[0], w->over[1], w->over[2], w->over[3]); w->t0 = g_get_monotonic_time(); g_mutex_lock(&c->lock); ppp_expose(c, w->us, w->gain); c->wskip = 2; g_mutex_unlock(&c->lock); }
			} else if (g_async_queue_length(w->q) < 1) { g_async_queue_push(w->q, pack10(c->m, q->map, c->stride, q->gain, w->over)); w->n++; }
			if (w->nbk == NBLACK && (w->n >= w->target || g_get_monotonic_time() - w->t0 > w->limit)) { g_mutex_lock(&c->lock); c->want = NULL; ppp_expose(c, c->saved_us, c->saved_gain); g_mutex_unlock(&c->lock); g_async_queue_push(w->q, w); }
			w = NULL;
		}
		if (w && w->brief) {
			g_mutex_lock(&c->lock); copy(c, w, w->n + w->nshort++, b.index, FALSE); g_mutex_unlock(&c->lock); taken = TRUE; w->sus = q->us; w->sgain = q->gain;
			if (w->nshort == w->shorts) {
				const gboolean more = w->fixed; g_mutex_lock(&c->lock); w->brief = FALSE; c->hold = 6;
				if (more) ppp_expose(c, 0, w->gain); else { c->want = w->next; ppp_expose(c, c->saved_us, c->saved_gain); }
				g_mutex_unlock(&c->lock); if (!more) part_done(w);
			}
			w = NULL;
		}
		if (w && w->n == w->target) { /* the shot is taken, now frames without light at the same gain */
			if (w->nbk < w->nblack) black_frame(w, q->map, c->stride, q->gain); else w->nbk++;
			if (c->m->front && q->gain >= PATTERN_GAIN) pattern_add(w, q->map, c->stride);
			if (w->deep) nudge(c); if (w->nbk == w->nblack + w->learn) { g_mutex_lock(&c->lock); c->want = w->next; ppp_expose(c, c->saved_us, c->saved_gain); g_mutex_unlock(&c->lock); part_done(w); }
			w = NULL;
		}
		if (w) {
			w->us = q->us; w->gain = q->gain; /* before the copy, the draft reads them */
			if (w->dark) { w->f[w->n] = g_malloc((size_t) c->m->eng->w * c->m->eng->h); pack(c->m, q->map, c->stride, w->f[w->n]); } else { g_mutex_lock(&c->lock); copy(c, w, w->n, b.index, w->deep); g_mutex_unlock(&c->lock); taken = TRUE; if (w->fixed) { if (!w->seen) w->seen = g_malloc(sizeof *w->seen * 32); patches(c->m, q->map, c->stride, q->gain, w->seen[w->n]); } } w->n++; if (w->deep) nudge(c);
			if (w->dark && w->n == w->target / 2) { g_mutex_lock(&c->lock); ppp_expose(c, 60000, 6); g_mutex_unlock(&c->lock); }
			if (w->n == w->target) { const gboolean more = w->fixed && (!w->dark || w->learn); g_mutex_lock(&c->lock); if (w->shorts) { brief(c, w, w->us, w->gain); g_mutex_unlock(&c->lock); goto show; } if (more) { ppp_expose(c, 0, w->dark ? DEEP_GAIN : w->gain); c->wskip = 2; /* the first may still have the light of the shot */ } else { c->want = w->next; if (w->fixed) ppp_expose(c, c->saved_us, c->saved_gain); } g_mutex_unlock(&c->lock); if (!more) part_done(w); }
		}
	show:
		/* To the screen before focusing, which takes up to 20 ms: the picture used to wait for it, now less, now more. Metering
		 * comes first, it is quick, and every picture must be shown by its own brightness or lamp flicker shows. */
		g_mutex_lock(&c->lock); meter(c, q); movement(c, q, ms);
		g_mutex_lock(&c->vlock); c->view = (View) { TRUE, b.index, q->gain, q->mean, c->level, c->white, c->rg, c->bg, c->step, c->px, c->py, c->sx, c->sy }; g_mutex_unlock(&c->vlock); g_atomic_int_set(&c->shown, c->seq);
		g_mutex_unlock(&c->lock); g_mutex_lock(&c->lock); cells_probe(c, q); if (c->fwait || poll(&f, 1, 0) < 1) focus(c, q); /* the next picture is there already: catch up first, it says more about the focus. But always count down for the lens under way: a shot waits for that */
		if (c->seq % (c->seq < 40 ? 8 : 24) == 1 && c->us > 200 && !c->hold) { /* not from frames without light */ float rg, bg; c->m->eng->scene(q->gain, c->tev); g_mutex_unlock(&c->lock); c->m->eng->estimate_light(q->map + (size_t) c->m->oy * c->stride + c->m->ox * 2, c->stride, PPP_LIVE, &rg, &bg); g_mutex_lock(&c->lock); float a = c->seq < 20 ? 1 : .25f; c->rg += a * (rg - c->rg); c->bg += a * (bg - c->bg); }
		if (!taken) c->held[c->nheld++] = b.index;
		while (c->nheld > 2 && (c->nheld > HOLD || c->nheld + c->nfrozen > c->nb - 5)) { queue(c, c->held[0]); memmove(c->held, c->held + 1, --c->nheld * sizeof *c->held); }
		g_mutex_unlock(&c->lock);
	}
	return NULL;
}

/* Astro: frames of up to 0.7 s for a minute, added up on a thread of their own as they come (astro.c). The lens stays where
 * it was: focus on something far before. */
static gpointer astro_run(gpointer p)
{
	Shot *s = p; const PppEngine *e = s->m->eng; int added = 0;
	for (;;) {
		gpointer f = g_async_queue_pop(s->q); if (f == s) break;
		if (astro_add(s->astro, f, s->us / 1e6, s->gain) == 0) added++; g_free(f);
		if (added % 12 == 1 && s->quick) { const int pw = e->w / 16 & ~1, ph = e->h / 16 & ~1; guint8 *o = g_malloc(pw * ph * 3); astro_preview(s->astro, o, pw, ph); Quick *z = g_new(Quick, 1); *z = (Quick) { g_bytes_new_take(o, pw * ph * 3), pw, ph, s->orient, s->quick, s->quick_data }; g_idle_add(quick_done, z); }
	}
	AstroStatus st; astro_status(s->astro, &st); guint8 *rgb = g_try_malloc((size_t) e->out_w * e->out_h * 3);
	if (!added || !rgb || astro_finish(s->astro, rgb, NULL)) s->error = g_strdup("Не удалось собрать снимок звёзд"); else if (!write_jpeg(s, rgb, NULL)) s->error = g_strdup_printf("Не удалось сохранить снимок: %s", g_strerror(errno));
	g_message("astro: %d of %d frames added, %d tracked, %d stars, turn %.3f, k1 %.3f, sky %.0f %%, %d hot, %.0f ms a frame", added, s->n, st.aligned, st.stars, st.turn, st.k1, st.sky_part * 100, st.hot, st.ms_mean);
	astro_free(s->astro); g_free(rgb); g_async_queue_unref(s->q); s->used = added; s->secs = (g_get_monotonic_time() - s->t0) / 1e6; g_idle_add(finished, s); return NULL;
}
void ppp_camera_shoot(PppCamera *c, const char *path, int orient, PppMode mode, gboolean raw, PppDone done, gpointer data)
{
	Shot *s = g_new0(Shot, 1); s->m = c->m; s->plain = c->plain; s->path = g_strdup(path); s->orient = orient; s->raw = raw; s->done = done; s->data = data; s->t0 = g_get_monotonic_time(); s->when = g_get_real_time() / G_USEC_PER_SEC; s->nblack = NBLACK; s->push = 1; s->parts = 1; g_atomic_int_inc(&pending);
	g_mutex_lock(&c->lock); s->rg = c->rg; s->bg = c->bg; s->ev = c->ev; s->zoom = c->zoom; if (!c->m->front && mode != PPP_MODE_ASTRO && (c->burnt > .0004f || g_getenv("PPP_BRACKET"))) s->shorts = SHORTS;
	if (mode == PPP_MODE_PHOTO && c->want && !c->want->fixed && !c->failure) { /* a second tap while the first burst is still coming in: next in line */
		s->mb = ((s->zoom >= 1.95 ? HOLD : BURST) + s->shorts) * ((c->m->eng->w * c->m->eng->h) >> 19); s->target = s->zoom >= 1.95 ? HOLD : BURST; Shot *l = c->want; int k = 0; while (l->next) { l = l->next; k++; }
		if (k < 3 && g_atomic_int_add(&pending_mb, s->mb) + s->mb <= 1300) { l->next = s; g_mutex_unlock(&c->lock); return; }
		s->error = g_strdup("Очередь снимков полна, подождите немного"); g_mutex_unlock(&c->lock); g_idle_add(finished, s); return;
	}
	if (c->video || c->failure || c->want || !c->seq) { s->error = g_strdup(c->failure ? c->failure : "Камера ещё занята предыдущим снимком"); g_mutex_unlock(&c->lock); g_idle_add(finished, s); return; }
	/* In the dark an ordinary photo is taken the night way: a second or two of light instead of a quarter. Nothing else, no
	 * filter and no network, came close on the yard at night. Not for zoom. With the front camera too. */
	if (mode == PPP_MODE_PHOTO && s->zoom < 1.95 && c->tev > 150000) { mode = PPP_MODE_NIGHT; g_message("dark: taken as a night photo"); }
	s->mb = mode == PPP_MODE_ASTRO ? 220 : ((mode == PPP_MODE_PHOTO ? s->zoom >= 1.95 ? HOLD : BURST : 20) + s->shorts) * ((c->m->eng->w * c->m->eng->h) >> 19);
	if (g_atomic_int_add(&pending_mb, s->mb) + s->mb > 1300) { s->error = g_strdup("Очередь снимков полна, подождите немного"); g_mutex_unlock(&c->lock); g_idle_add(finished, s); return; }
	/* stars need a dark sky: a lit yard comes out better as a tripod shot */
	if (mode == PPP_MODE_ASTRO && c->tev < 900000 && !g_getenv("PPP_STARS")) { mode = PPP_MODE_TRIPOD; g_message("too light for stars, taken as a tripod shot"); }
	if (mode == PPP_MODE_ASTRO && !c->m->front) {
		/* The plan is for the dark sky; a lit scene would clip: no more light a frame than the meter asks for:
		 * many frames keep the shadows clean anyway. */
		AstroPlan pl = astro_plan(60, c->line_us, 65515); float want = c->tus * c->tgain; if (pl.exposure_us * pl.gain > want) { pl.gain = MAX(want / pl.exposure_us, PPP_LEAST_GAIN(c)); pl.exposure_us = MIN(pl.exposure_us, want / pl.gain); }
		float m[9], wb[3]; c->m->eng->color(c->rg, c->bg, m, wb);
		AstroOptions o = { .wb_r = wb[0], .wb_b = wb[2], .matrix = c->astro_m, .lens = { c->m->eng->lens_table(0), c->m->eng->lens_table(1), c->m->eng->lens_table(2) }, .phase_pixels = 1, .crop = (c->m->eng->w - c->m->eng->out_w) / 2, .threads = 2, .noise_a = .172f * 4, .noise_b = .04f * 16, .noise_c = .105f * 16 };
		memcpy(c->astro_m, m, sizeof m);
		if (!(s->astro = astro_new(c->m->eng->w, c->m->eng->h, &o))) { s->error = g_strdup("Не хватило памяти для снимка звёзд"); g_mutex_unlock(&c->lock); g_idle_add(finished, s); return; }
		c->saved_us = c->tus; c->saved_gain = c->tgain; ppp_expose(c, pl.exposure_us, pl.gain); s->us = c->tus; s->gain = c->tgain; ppp_expose(c, 0, s->gain); s->target = pl.frames; s->limit = (gint64) (pl.frames * pl.frame_s * 1.6e6); s->fixed = TRUE; s->quick = c->quick; s->quick_data = c->quick_data;
		s->q = g_async_queue_new(); g_thread_unref(g_thread_new("astro", astro_run, s)); c->want = s; c->wskip = 2; g_mutex_unlock(&c->lock);
		g_message("astro: %d frames of %.0f ms at gain %.2f, trails %.2f px, drift %.0f px", pl.frames, pl.exposure_us / 1e3, pl.gain, pl.trail_px, pl.drift_px); return;
	}
	/* focus found for another view is no focus: the phone has turned away since, or it was long ago */
	const gboolean stale = c->fstate != PPP_FOCUS_LOCKED || hypotf(c->px - c->lockx, c->py - c->locky) > 400 || c->lost > 3 || c->last - c->locked_at > 20 * G_USEC_PER_SEC;
	if (mode != PPP_MODE_PHOTO) { /* night: more light, still short enough for hands; tripod: low gain, long times */
		s->tripod = mode == PPP_MODE_TRIPOD; s->face = c->m->front && !s->tripod; /* a face is never quite still */ s->target = 20; s->plan = 1; if (c->m->front) { s->deep = TRUE; s->nblack = NBLACK_FRONT; } s->fixed = TRUE; c->want = s; c->wskip = 1; /* time and gain follow in long_plan */
		/* the gyroscope is asked only where it can lengthen the frames: it costs .15 s */
		if (s->tripod ? c->tev > 60000 : c->speed < .1f && c->tev > 160000 && !s->face) c->gyro = gyro_open();
		/* in the dark the phase says little: go through the distances once, by contrast, before the light is changed */
		g_message("focus found %.1f s and %.0f px ago", (c->last - c->locked_at) / 1e6, hypotf(c->px - c->lockx, c->py - c->locky));
		if (c->lfd >= 0 && stale && c->tev > 150000 && !c->sweep) { c->ffrom = c->fpos; c->sweep = 1; c->fiter = c->looks = 0; c->fstate = PPP_FOCUS_SEEKING; ppp_lens(c, 150); c->fwait = 3; } g_mutex_unlock(&c->lock); return;
	}
	if (c->lfd >= 0 && stale && c->fstate == PPP_FOCUS_LOCKED) { c->fstate = PPP_FOCUS_SEEKING; c->fiter = c->looks = c->sweep = 0; } /* look again: half a second at most when there is nothing to see */
	/* newest frames first, as long as exposure is the same and the lens was at rest */
	int id[HOLD]; const Buf *l = &c->b[c->nheld ? c->held[c->nheld - 1] : 0]; s->us = l->us; s->gain = l->gain; int keep = c->nfrozen ? 0 : c->nheld; /* the previous burst is still being copied: take the next frames, as when it has taken all there were */
	const int want = s->zoom >= 1.95 ? HOLD : BURST; /* super-resolution lives on samples */
	while (keep > 0 && s->n < want) { const Buf *q = &c->b[c->held[keep - 1]]; if (s->n && (q->us != l->us || q->gain != l->gain || ABS(q->focus - l->focus) > 2 || !q->steady)) break; id[s->n++] = c->held[--keep]; }
	if (s->n < BURST - 2 || c->fstate == PPP_FOCUS_SEEKING) { /* the scene has just changed: let focus and exposure settle, then take new frames */
		s->n = 0; s->target = want; c->want = s; c->wskip = c->settle ? 3 : 0; g_mutex_unlock(&c->lock); return;
	}
	if (s->shorts) { g_atomic_int_inc(&s->parts); s->target = s->n; c->want = s; brief(c, s, s->us, s->gain); }
	c->nheld = keep; for (int i = 0; i < s->n; i++) copy(c, s, i, id[i], FALSE); g_mutex_unlock(&c->lock); part_done(s);
}

static void learn(PppCamera *c, gboolean defects, PppDone done, gpointer data)
{
	Shot *s = g_new0(Shot, 1); s->m = c->m; s->plain = c->plain; s->path = g_strdup(""); s->done = done; s->data = data; s->t0 = g_get_monotonic_time(); s->parts = 1; g_atomic_int_inc(&pending); g_mutex_lock(&c->lock);
	if (c->video || c->failure || c->want || c->nfrozen) { s->error = g_strdup("Камера занята"); g_mutex_unlock(&c->lock); g_idle_add(finished, s); return; }
	s->dark = s->fixed = TRUE; s->target = defects ? 24 : 0; if (c->m->front) s->learn = 240 - NBLACK; s->nblack = NBLACK; c->saved_us = c->tus; c->saved_gain = c->tgain; ppp_expose(c, defects ? 100000 : 0, defects ? 1 : DEEP_GAIN); c->want = s; c->wskip = 2; g_mutex_unlock(&c->lock);
}
void ppp_camera_calibrate(PppCamera *c, PppDone done, gpointer data) { learn(c, TRUE, done, data); }
void ppp_camera_learn_pattern(PppCamera *c, PppDone done, gpointer data) { learn(c, FALSE, done, data); }

/* ---- preview ---- */
const char *PPP_VS = "#version 300 es\nout vec2 p;void main(){p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}";
/* p is the widget, y up. The sensor sits a quarter turn off the portrait screen. */
static const char *FSRC = "#version 310 es\nprecision highp float;in vec2 p;out vec4 o;uniform sampler2D raw,lens;uniform highp sampler3D look;uniform vec3 wb;uniform float k;uniform vec4 black;uniform mat3x2 map;uniform vec2 size,off;uniform ivec2 org;uniform vec2 texel,noise;"
	"void main(){vec2 s=map*vec3(p.x,1.-p.y,1.);s=clamp(s,0.,1.);ivec2 q=ivec2((off+s*(size-2.*off))*.5)*2+org;"
	/* Five cells of red, two greens and blue, each cell in one fetch and all in one pair of rows (memory is what costs), the extremes of every colour dropped: neither defects nor
	 * phase pixels reach the screen. One fetch a cell: 20 ms a picture instead of 43. */
	"vec2 at=(vec2(q)+1.)*texel;vec4 g=textureGather(raw,at),v=g,hi=g,lo=g;"
	"\n#define S(x,y) g=textureGatherOffset(raw,at,ivec2(x,y));v+=g;hi=max(hi,g);lo=min(lo,g);\n"
	"S(-4,0)S(-2,0)S(2,0)S(4,0)"
	"v=(v-hi-lo)*(255./3.)-black;vec3 c=vec3(v.w,.5*(v.x+v.z),v.y);"
	"c=max(c,0.)/239.;c=min(c*wb,vec3(1.))*texture(lens,s*(16./17.)+.5/17.).rgb;"
	"c=texture(look,sqrt(sqrt(min(c*k*.125,1.)))*(32./33.)+.5/33.).rgb;"
	/* alpha: how much noise to expect here, from the sensor's noise and the slope of the curve */
	"float sg=.5*(v.x+v.z);sg=max(sg,1.);float dy=dot(c,vec3(.299,.587,.114))*sqrt(noise.x*sg+noise.y)/sg*.32;o=vec4(c,clamp(dy*4.,0.,1.));}";
/* A sample that noise pushed down to black says nothing of its own noise: the neighbours are asked too.
 * Second pass: noise. Neighbours are averaged as far as they differ by no more than noise does, and so are the pictures before.
 * Whether something moved is asked of small areas, where noise is weak: single pixels used to look like movement in the dark. */
static const char *CVS = "#version 300 es\nuniform vec2 px;out highp vec2 p;out highp vec4 q0,q1,q2,q3;void main(){p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);"
	"vec2 u=vec2(1.5,.5)*px,w=vec2(-.5,1.5)*px,U=vec2(3.5,1.5)*px,W=vec2(-1.5,3.5)*px;q0=vec4(p+u,p-u);q1=vec4(p+w,p-w);q2=vec4(p+U,p-U);q3=vec4(p+W,p-W);}";
/* %s: with FAR four more neighbours, for the dark; in good light they would only cost time */
static const char *CSRC = "#version 300 es\n%s\nprecision mediump float;in highp vec2 p;in highp vec4 q0,q1,q2,q3;layout(location=0) out vec4 o;layout(location=1) out vec4 seen;uniform sampler2D now,before;uniform float fresh;const vec3 Y=vec3(.299,.587,.114);"
	"void main(){vec4 a=texture(now,p),T0=texture(now,q0.xy),T1=texture(now,q0.zw),T2=texture(now,q1.xy),T3=texture(now,q1.zw);float s=max(max(a.a,.25*(T0.a+T1.a+T2.a+T3.a))*.25,.004);"
	"vec3 t0=T0.rgb,t1=T1.rgb,t2=T2.rgb,t3=T3.rgb;\n#ifdef FAR\nvec3 t4=texture(now,q2.xy).rgb,t5=texture(now,q2.zw).rgb,t6=texture(now,q3.xy).rgb,t7=texture(now,q3.zw).rgb;\n#endif\n"
	"vec3 n=.5*(t0+t1),m=.5*n+.25*(t2+t3);float g=dot(m,Y)*.8+dot(a.rgb,Y)*.2,q=.845/s;"
	"vec4 l0=(vec4(dot(t0,Y),dot(t1,Y),dot(t2,Y),dot(t3,Y))-g)*q; float e=dot(a.rgb,Y)-g;"
	"float need=smoothstep(.005,.02,s);vec4 w0=max(1.-l0*l0,0.)*need;float k=mix(1.,.35+.65*smoothstep(1.5,3.,abs(e)/s),need);"
	"vec3 c=a.rgb*k+t0*w0.x+t1*w0.y+t2*w0.z+t3*w0.w;float sum=k+dot(w0,vec4(1.));\n#ifdef FAR\nvec4 l1=(vec4(dot(t4,Y),dot(t5,Y),dot(t6,Y),dot(t7,Y))-g)*q,w1=max(1.-l1*l1,0.)*need;c+=t4*w1.x+t5*w1.y+t6*w1.z+t7*w1.w;sum+=dot(w1,vec4(1.));\n#endif\nc/=sum;"
	"vec3 f=abs(n-.5*(texture(before,q0.xy).rgb+texture(before,q0.zw).rgb));float moved=max(dot(f,Y),.4*max(f.r,max(f.g,f.b)))/(s*.6+.005),take=max(fresh,smoothstep(1.,2.4,moved));"
	"o=vec4(mix(texture(before,p).rgb,c,take),1.);seen=o;}";
guint ppp_program_gl(const char *vs, const char *fs, GError **error)
{
	GLuint p = glCreateProgram(); GLint ok; char log[512] = "";
	for (int i = 0; i < 2; i++) { GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER); glShaderSource(s, 1, i ? &fs : &vs, NULL); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok); if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Видоискатель: %s", log); return 0; } glAttachShader(p, s); glDeleteShader(s); }
	glLinkProgram(p); glGetProgramiv(p, GL_LINK_STATUS, &ok); if (!ok) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Видоискатель не собрался"); return 0; } return p;
}
/* widget (x right, y down, 0..1) -> picture, column major: x, y, constant */
static void mapping(const PppCamera *c, float z, float ox, float oy, float m[6])
{
	/* the two sensors sit half a turn apart; the front view is a mirror */
	static const float R[2][3][6] = { { { 1,0, 0,1, 0,0 }, { 0,-1, 1,0, 0,1 }, { -1,0, 0,-1, 1,1 } }, { { -1,0, 0,1, 1,0 }, { 0,-1, -1,0, 1,1 }, { 1,0, 0,-1, 0,1 } } };
	const float *r = R[c->m->front][CLAMP(c->rot, 0, 2)]; for (int i = 0; i < 4; i++) m[i] = r[i] / z; m[4] = (r[4] - .5f) / z + .5f + ox; m[5] = (r[5] - .5f) / z + .5f + oy;
}
static guint clean_program(const char *option, GError **error) { g_autofree char *f = g_strdup_printf(CSRC, option); return ppp_program_gl(CVS, f, error); }
static gboolean gl_setup(PppCamera *c, GError **error)
{
	if (!(c->prog = ppp_program_gl("#version 310 es\nout vec2 p;void main(){p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}", FSRC, error)) || !(c->clean = clean_program("", error)) || !(c->dark = clean_program("#define FAR", error))) return FALSE;
	glGenVertexArrays(1, &c->vao); glGenTextures(1, &c->lens); glGenTextures(1, &c->tone);
	float t[289][3]; for (int i = 0; i < 289; i++) for (int k = 0; k < 3; k++) t[i][k] = c->m->eng->lens_table(k)[i];
	glBindTexture(GL_TEXTURE_2D, c->lens); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, 17, 17, 0, GL_RGB, GL_FLOAT, t);
	c->looked = FALSE;
	{ glBindTexture(GL_TEXTURE_2D, c->lens); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); }
	c->gl = TRUE; return TRUE;
}
static gboolean import(PppCamera *c, int i, GError **error)
{
	EGLDisplay d = eglGetCurrentDisplay(); EGLint a[] = { EGL_WIDTH, c->w, EGL_HEIGHT, c->h, EGL_LINUX_DRM_FOURCC_EXT, 0x38385247 /* GR88 */, EGL_DMA_BUF_PLANE0_FD_EXT, c->b[i].fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, c->stride, EGL_NONE };
	if (d == EGL_NO_DISPLAY || !(c->img[i] = eglCreateImageKHR(d, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a))) { g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Видеоядро не приняло буфер камеры"); return FALSE; }
	glGenTextures(1, &c->tex[i]); glBindTexture(GL_TEXTURE_2D, c->tex[i]); glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, c->img[i]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); return TRUE;
}
/* Colour matrix, tone curve, highlights and vibrance of the viewfinder, worked out once for a 33^3 table instead of for every
 * pixel (8 ms a picture on the GPU). Steps of the fourth root of the light, up to 8 times display white. */
static void look_for(PppCamera *c, const float m[9])
{
	enum { N = 33 }; glBindTexture(GL_TEXTURE_3D, c->tone); float far = 0; for (int i = 0; i < 9; i++) far = MAX(far, fabsf(m[i] - c->lookm[i])); if (c->looked && far < .004f) return;
	/* The tone curve by the top bits of the light, 256 steps a stop from 2^-12, and the screen's gamma by the root: with a logarithm and four powers an entry
	 * the table took 30 to 150 ms on a warm phone, and the picture stood still whenever the light estimate moved. */
	static float curve[4096]; static guint8 gamma[4097]; if (!gamma[4096]) { for (int i = 0; i < 4096; i++) { float L = (i >> 8) + log2f(1 + ((i & 255) + .5f) / 256) - 12, p = CLAMP((L + 12) * 10, 0, 159.99f); int n = p; p -= n; curve[i] = exp2f(CAL_TONE[n] + p * (CAL_TONE[n + 1] - CAL_TONE[n]) + .3f * (L + 1) - L); } for (int i = 0; i <= 4096; i++) gamma[i] = lrintf(255 * powf(i / 4096.f, 2 / 2.2f)); }
	static guint8 t[N][N][N][3]; float in[N]; for (int i = 0; i < N; i++) { float x = i / (N - 1.f); in[i] = 8 * x * x * x * x; }
	for (int b = 0; b < N; b++) for (int g = 0; g < N; g++) for (int q = 0; q < N; q++) {
		float o[3]; for (int k = 0; k < 3; k++) o[k] = MAX(m[3 * k] * in[q] + m[3 * k + 1] * in[g] + m[3 * k + 2] * in[b], 0);
		union { float f; gint32 i; } l = { .2126f * o[0] + .7152f * o[1] + .0722f * o[2] + 1e-4f }; const float f = curve[CLAMP((l.i >> 15) - ((127 - 12) << 8), 0, 4095)]; for (int k = 0; k < 3; k++) o[k] *= f;
		float x = MAX(o[0], MAX(o[1], o[2])); if (x > .8f) { float s = (.8f + .2f * (1 - expf((.8f - x) * 5))) / x, w = CLAMP((x - 1) * .6f, 0, 1); for (int k = 0; k < 3; k++) o[k] = o[k] * s * (1 - w) + w; }
		float hi = MAX(o[0], MAX(o[1], o[2])), lo = MIN(o[0], MIN(o[1], o[2])), y = .2126f * o[0] + .7152f * o[1] + .0722f * o[2], s = (hi - lo) / (hi + 1e-3f), z = CLAMP(s * 5, 0, 1), v = 1.12f + .55f * (1 - s) * z * z * (3 - 2 * z); /* vibrance for the screen only: pale colours gain, vivid ones hardly */
		for (int k = 0; k < 3; k++) t[b][g][q][k] = gamma[(int) (sqrtf(CLAMP(y + v * (o[k] - y), 0, 1)) * 4096 + .5f)];
	}
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB8, N, N, N, 0, GL_RGB, GL_UNSIGNED_BYTE, t); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	for (int i = 0; i < 5; i++) glTexParameteri(GL_TEXTURE_3D, (GLenum[]) { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R }[i], i < 2 ? GL_LINEAR : GL_CLAMP_TO_EDGE);
	memcpy(c->lookm, m, sizeof c->lookm); c->looked = TRUE;
}
gboolean ppp_camera_render(PppCamera *c, int w, int h, GError **error)
{
	{ /* pace: refreshes of the screen between pictures, and the age of a picture (end of its readout to now) */
		static int every[8], n; static gint64 was, start; static double age, worst; gint64 t = g_get_monotonic_time(); if (c->drawn == 0) { memset(every, 0, sizeof every); n = 0; age = worst = 0; start = t; } else every[CLAMP((int) lrint((t - was) / 16667.), 0, 7)]++;
		was = t; c->drawn = 1; double a = (t - c->last) / 1e3; if (a < 1000) { age += a; worst = MAX(worst, a); } if (++n == 150) { g_log("camera-ppp", G_LOG_LEVEL_DEBUG, "viewfinder: %.1f of %.1f pictures a second on the screen; refreshes between them 1:%d 2:%d 3:%d 4:%d more:%d; age %.0f ms, worst %.0f", 149e6 / (t - start), c->fps, every[1] + every[0], every[2], every[3], every[4], every[5] + every[6] + every[7], age / n, worst); c->drawn = 0; }
	}
	if (c->video) return ppp_video_render(c, w, h, error);
	if (!c->gl && !gl_setup(c, error)) return FALSE;
	/* the newest frame stays out of the driver's hands for several more frames */
	g_mutex_lock(&c->vlock); const View v = c->view; g_mutex_unlock(&c->vlock); int i = v.ok ? v.id : -1; float rg = v.rg, bg = v.bg, z = c->zoom, k = exp2f(c->ev) / MAX(v.white, .015f), map[6];
	if (i >= 0 && v.mean > 0) k *= CLAMP(v.level / v.mean, .4f, 2.5f);
	/* zoomed in, hand shake is magnified too: hold the picture still within the cut-off border */
	float room = CLAMP((z - 1.3f) * .5f, 0, 1) * .5f * (1 - 1 / z) * .5f, ox = CLAMP((v.px - v.sx) / c->w, -room, room), oy = CLAMP((v.py - v.sy) / c->h, -room, room); mapping(c, z, ox, oy, map);
	glViewport(0, 0, w, h); if (i < 0) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); return TRUE; }
	glActiveTexture(GL_TEXTURE0); if (!c->tex[i] && !import(c, i, error)) return FALSE;
	float gain = v.gain; GLint screen; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &screen); float fresh = CLAMP(.1f + v.step * .07f, .16f, .9f); /* past pictures help a still hand; in motion they would leave trails */
	if (c->hw != w || c->hh != h) { if (c->hist[0]) { glDeleteTextures(2, c->hist); glDeleteFramebuffers(2, c->hfb); glDeleteTextures(1, &c->ntex); glDeleteFramebuffers(1, &c->nfb); } glGenTextures(2, c->hist); glGenFramebuffers(2, c->hfb); glGenTextures(1, &c->ntex); glGenFramebuffers(1, &c->nfb); for (int k = 0; k < 3; k++) { glBindTexture(GL_TEXTURE_2D, k < 2 ? c->hist[k] : c->ntex); glTexStorage2D(GL_TEXTURE_2D, 1, k < 2 ? GL_RGB10_A2 : GL_RGBA8, w, h); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glBindFramebuffer(GL_FRAMEBUFFER, k < 2 ? c->hfb[k] : c->nfb); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, k < 2 ? c->hist[k] : c->ntex, 0); } c->hw = w; c->hh = h; fresh = 1; }
	if (c->hzoom != z || c->hrot != c->rot) fresh = 1; c->hzoom = z; c->hrot = c->rot; c->hnow ^= 1; glBindFramebuffer(GL_FRAMEBUFFER, c->nfb);
	float m[9], wb[3]; c->m->eng->color(rg, bg, m, wb);
	glUseProgram(c->prog); glBindVertexArray(c->vao); glBindTexture(GL_TEXTURE_2D, c->tex[i]); glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, c->lens); glActiveTexture(GL_TEXTURE2); look_for(c, m);
#define U(n) glGetUniformLocation(c->prog, n)
	glUniform2f(U("texel"), 1.f / c->w, 1.f / c->h); glUniform2f(U("noise"), c->m->eng->noise * (c->plain ? 2 : 1) * gain, .04f + .105f * gain * gain); glUniform1i(U("raw"), 0); glUniform1i(U("lens"), 1); glUniform1i(U("look"), 2); glUniform3fv(U("wb"), 1, wb); glUniform1f(U("k"), k); { float o[4]; c->m->eng->black_sites(gain, o); const float b8 = c->m->eng->black10 / 4 - .375f; /* the texture holds truncated 8 bits; order of textureGather */ glUniform4f(U("black"), b8 + o[2] / 4, b8 + o[3] / 4, b8 + o[1] / 4, b8 + o[0] / 4); }
	glUniformMatrix3x2fv(U("map"), 1, GL_FALSE, map); glUniform2f(U("size"), c->m->eng->w, c->m->eng->h); float cut = (c->m->eng->w - c->m->eng->out_w) / 2; glUniform2f(U("off"), cut, cut); glUniform2i(U("org"), c->m->ox, c->m->oy);
	glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDrawArrays(GL_TRIANGLES, 0, 3);
	GLint shown = 0, kind = 0; glBindFramebuffer(GL_FRAMEBUFFER, screen); glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind); if (kind == GL_TEXTURE) glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &shown);
	/* drawn into the history and the widget's own texture at once: a copy would cost another pass */
	glBindFramebuffer(GL_FRAMEBUFFER, c->hfb[c->hnow]); if (shown) { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, shown, 0); if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0); shown = 0; } }
	const guint clean = gain * k > 40 || gain > 7 ? c->dark : c->clean; glDrawBuffers(shown ? 2 : 1, (GLenum[]) { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 }); glUseProgram(clean); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, c->ntex); glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, c->hist[!c->hnow]);
	glUniform1i(glGetUniformLocation(clean, "now"), 0); glUniform1i(glGetUniformLocation(clean, "before"), 1); glUniform2f(glGetUniformLocation(clean, "px"), 1.f / w, 1.f / h); glUniform1f(glGetUniformLocation(clean, "fresh"), fresh); glDrawArrays(GL_TRIANGLES, 0, 3);
	if (shown) { glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0); glDrawBuffers(1, (GLenum[]) { GL_COLOR_ATTACHMENT0 }); } else { glBindFramebuffer(GL_READ_FRAMEBUFFER, c->hfb[c->hnow]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, screen); glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST); } glBindFramebuffer(GL_FRAMEBUFFER, screen); glBindVertexArray(0); glUseProgram(0); glActiveTexture(GL_TEXTURE0); return TRUE;
}
void ppp_camera_release_gl(PppCamera *c)
{
	if (c->video) { ppp_video_release_gl(c); return; }
	EGLDisplay d = eglGetCurrentDisplay(); for (int i = 0; i < NBUF; i++) { if (c->tex[i]) glDeleteTextures(1, &c->tex[i]); if (c->img[i]) eglDestroyImageKHR(d, c->img[i]); c->tex[i] = 0; c->img[i] = NULL; }
	if (c->hist[0]) { glDeleteTextures(2, c->hist); glDeleteFramebuffers(2, c->hfb); glDeleteTextures(1, &c->ntex); glDeleteFramebuffers(1, &c->nfb); c->hist[0] = 0; c->hw = c->hh = 0; }
	if (c->gl) { glDeleteProgram(c->prog); glDeleteProgram(c->clean); glDeleteProgram(c->dark); glDeleteVertexArrays(1, &c->vao); glDeleteTextures(1, &c->lens); glDeleteTextures(1, &c->tone); c->gl = FALSE; }
}

/* ---- the rest of the API ---- */
guint ppp_camera_get_sequence(PppCamera *c) { return c->video ? ({ g_mutex_lock(&c->lock); guint s = c->seq; g_mutex_unlock(&c->lock); s; }) : (guint) g_atomic_int_get(&c->shown); }
/* asked by the window at every refresh of the screen: never wait for the camera thread */
char *ppp_camera_get_failure(PppCamera *c) { if (!g_mutex_trylock(&c->lock)) return NULL; char *s = g_strdup(c->failure); g_mutex_unlock(&c->lock); return s; }
PppFocus ppp_camera_get_focus(PppCamera *c) { return c->fstate; }
int ppp_get_pending(void) { return g_atomic_int_get(&pending); }
void ppp_camera_focus_at(PppCamera *c, double x, double y)
{
	float m[6]; g_mutex_lock(&c->lock); mapping(c, c->video ? 1 : c->zoom, 0, 0, m); c->roix = CLAMP(m[0] * x + m[2] * y + m[4], .05, .95); c->roiy = CLAMP(m[1] * x + m[3] * y + m[5], .05, .95);
	c->tapped = TRUE; c->tap_until = g_get_monotonic_time() + 15 * G_USEC_PER_SEC; if (c->lfd >= 0) { c->fstate = PPP_FOCUS_SEEKING; c->fiter = c->looks = c->sweep = c->foff = 0; memset(c->phases, 0, sizeof c->phases); } else c->fstate = PPP_FOCUS_LOCKED; if (c->video) ppp_video_focus(c); g_mutex_unlock(&c->lock);
}
void ppp_camera_set_rotation(PppCamera *c, int quarter_turns) { g_mutex_lock(&c->lock); c->rot = quarter_turns; g_mutex_unlock(&c->lock); }
void ppp_camera_move_lens(PppCamera *c, int pos) { g_mutex_lock(&c->lock); ppp_lens(c, pos); c->foff = 0; c->fstart = g_get_monotonic_time(); g_mutex_unlock(&c->lock); }
void ppp_camera_set_zoom(PppCamera *c, double z) { g_mutex_lock(&c->lock); c->zoom = CLAMP(z, 1, 8); g_mutex_unlock(&c->lock); }
void ppp_camera_set_brightness(PppCamera *c, double ev) { g_mutex_lock(&c->lock); c->ev = CLAMP(ev, -3, 3); g_mutex_unlock(&c->lock); }
double ppp_camera_get_progress(PppCamera *c) { if (g_mutex_trylock(&c->lock)) { c->progress = c->want && c->want->fixed ? c->want->n / (double) c->want->target : -1; /* ordinary photos queue up, the button stays free */ g_mutex_unlock(&c->lock); } return c->progress; }
char *ppp_camera_describe(PppCamera *c)
{
	if (!c->said || g_mutex_trylock(&c->lock)) { gboolean first = !c->said; g_free(c->said); if (first) g_mutex_lock(&c->lock); c->said = g_strdup_printf("%.0f к/с  1/%.0f  ISO %.0f  фокус %d  рука %.1f", c->fps, 1e6 / MAX(c->us, 1), c->gain * 100, c->fpos, c->speed * 10); g_mutex_unlock(&c->lock); } return g_strdup(c->said);
}
static int last_focus = 240;
PppCamera *ppp_camera_new(gboolean front, gboolean video, GError **error)
{
	PppCamera *c = g_new0(PppCamera, 1); c->m = &MODELS[front ? 1 : 0]; c->video = video;
	if (video && g_getenv("PPP_ISP_FULL")) { static Model full; full = *c->m; full.vw = full.w; full.vh = full.h; full.sw = full.w & ~63; full.sh = full.h; c->m = &full; } /* experiment */
	const char *rate = video && !front ? g_getenv("PPP_RATE") : NULL; if (rate) { static Model fast; fast = *c->m; fast.vw = 2104; fast.vh = fast.sh = 1480; c->m = &fast; c->rate = CLAMP(atoi(rate), 15, 60); } /* experiment: docs/sixty.md */
	 defects_load(c->m); c->steadiness = 1; c->vfd = c->sfd = c->lfd = c->pfd = -1; for (int i = 0; i < NBUF; i++) c->b[i].fd = -1;
	g_mutex_init(&c->lock); g_mutex_init(&c->vlock); c->progress = -1; c->rg = .78f; c->bg = .4f; c->white = .5f; c->roix = c->roiy = .5f; c->rot = 1; c->zoom = 1;
	if (!ppp_setup(c, error)) { ppp_camera_free(c); return NULL; }
	struct v4l2_ext_control x = { .id = V4L2_CID_PIXEL_RATE }; struct v4l2_ext_controls xs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &x };
	c->line_us = !ioctl(c->sfd, VIDIOC_G_EXT_CTRLS, &xs) && x.value64 ? (c->w + ppp_get_ctrl(c->sfd, V4L2_CID_HBLANK)) * 1e6 / x.value64 : 10.519;
	/* The front sensor smears lone pixels together, at high gain nearly all: photos and films do better without. */
	c->plain = c->m->front && !g_getenv("PPP_FILTER") && !ppp_set_ctrl(c->sfd, PPP_PIXEL_FILTER, 0); if (c->m->front && !c->plain) ppp_set_ctrl(c->sfd, PPP_PIXEL_FILTER, 1); c->m->eng->plain(c->plain); if (c->plain) g_message("front: the sensor's pixel filter is off");
	c->tmax = 20000; c->tev = 120000; ppp_expose(c, 20000, 6); c->us = c->tus; c->gain = c->tgain; if (c->lfd >= 0) ppp_lens(c, last_focus);
	if (video ? !ppp_video_start(c, error) : !stream(c, error)) { ppp_camera_free(c); return NULL; }
	c->slope = PD_STEP; c->fstate = c->lfd >= 0 && !video ? PPP_FOCUS_SEEKING : PPP_FOCUS_IDLE; c->fwait = c->lfd >= 0 ? 8 : 0; c->thread = g_thread_new("camera", video ? ppp_video_run : run, c); return c;
}
void ppp_camera_free(PppCamera *c)
{
	if (!c) return; g_atomic_int_set(&c->quit, 1); if (c->thread) g_thread_join(c->thread);
	for (;;) { g_mutex_lock(&c->lock); int k = c->nfrozen; g_mutex_unlock(&c->lock); if (!k) break; g_usleep(5000); }
	if (c->want && c->want->astro) { c->want->quick = NULL; g_async_queue_push(c->want->q, c->want); c->want = NULL; } /* its frames live in the sums, not in f[]: finish with what there is */
	for (Shot *w = c->want, *next; w; w = next) { next = w->next;
		if (w->brief && !w->fixed) { /* the burst itself is complete */ while (w->nshort) g_free(w->f[w->n + --w->nshort]); part_done(w); continue; }
		w->error = g_strdup("Съёмка прервана"); part_done(w); }
	gyro_close(c->gyro); if (c->lfd >= 0) last_focus = c->fpos; ppp_video_free(c);
	int t = CAPTURE; if (c->vfd >= 0) ioctl(c->vfd, VIDIOC_STREAMOFF, &t);
	for (int i = 0; i < NBUF; i++) { if (c->b[i].map) munmap(c->b[i].map, c->b[i].len); if (c->b[i].fd >= 0) close(c->b[i].fd); }
	if (c->plain) ppp_set_ctrl(c->sfd, PPP_PIXEL_FILTER, 1);
	if (c->sfd >= 0) ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, PPP_DIGITAL(c)); /* what other programs expect */
	if (c->vfd >= 0) close(c->vfd); if (c->sfd >= 0) close(c->sfd); if (c->lfd >= 0) close(c->lfd); if (c->pfd >= 0) close(c->pfd);
	g_free(c->failure); g_mutex_clear(&c->lock); g_mutex_clear(&c->vlock); g_free(c->said); g_free(c);
}
