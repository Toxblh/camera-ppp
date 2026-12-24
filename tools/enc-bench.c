/* The film encoder on frames from a file, as the app drives it: enc-bench IN.nv12 OUT.h264 [BITRATE] [GROUP], on the phone, no camera.
 * IN: 1920x1080, decoded from a film of QP 3 or so. gcc as tools/film-bench.c. What comes out is judged by tools/enc-keys.py */
#include "../src/video.c"
int main(int argc, char **argv)
{
	FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb"); Encoder *e = enc_new(argc > 3 ? atoi(argv[3]) : BITRATE); if (!f || !o || !e) return 1; if (argc > 4) ppp_set_ctrl(e->fd, V4L2_CID_MPEG_VIDEO_GOP_SIZE, atoi(argv[4]));
	guint8 *m = mmap(NULL, e->size, PROT_READ | PROT_WRITE, MAP_SHARED, e->dma[0], 0); static guint8 b[FW * FH * 3 / 2]; double all = 0, ms = 0; int n = 0;
	for (; fread(b, 1, sizeof b, f) == sizeof b; n++) {
		for (int y = 0; y < FH * 3 / 2; y++) memcpy(m + (size_t) y * e->stride, b + (size_t) y * FW, FW);
		struct v4l2_plane p = { .bytesused = e->size, .length = e->size }; struct v4l2_buffer q = { .index = 0, .type = OUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; const gint64 t = g_get_monotonic_time(); const int qp = e->qp; if (ioctl(e->fd, VIDIOC_QBUF, &q)) return 1;
		struct pollfd w = { e->fd, POLLIN, 0 }; do { poll(&w, 1, 1000); p = (struct v4l2_plane) { 0 }; q = (struct v4l2_buffer) { .type = CAPTURE, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; } while (ioctl(e->fd, VIDIOC_DQBUF, &q)); ms += (g_get_monotonic_time() - t) / 1e3;
		const gboolean key = q.flags & V4L2_BUF_FLAG_KEYFRAME; fwrite(e->coded[q.index], 1, p.bytesused, o); all += p.bytesused; printf(key ? "[%d %dk] " : "%d ", key ? qp - FIRST : qp, p.bytesused >> 10); const gboolean bad = q.flags & V4L2_BUF_FLAG_ERROR; enc_rate(e, bad ? e->clen[q.index] : p.bytesused, key && !bad); enc_queue_coded(e, q.index);
		do q = (struct v4l2_buffer) { .type = OUT, .memory = V4L2_MEMORY_MMAP, .length = 1, .m.planes = &p }; while (ioctl(e->fd, VIDIOC_DQBUF, &q));
	}
	printf("\n%s: %d frames, %.2f Mbit/s, %.1f ms each\n", argv[2], n, all * 8 * 30 / n / 1e6, ms / n); fclose(o); enc_free(e); return 0;
}
