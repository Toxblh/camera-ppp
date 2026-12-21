/* Frames from the hand for offline work. record DIR COUNT window|full: 16-bit little endian samples, 10 bits used; the window is the middle 2080x1560 */
#include "../src/camera-private.h"
int main(int argc, char **argv)
{
	GError *e = NULL; int n = atoi(argv[2]), full = !strcmp(argv[3], "full"); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(2500000);
	const int W = full ? c->w : 2080, H = full ? c->h : 1560, x0 = (c->w - W) / 2 & ~31, y0 = (c->h - H) / 2 & ~31; guint16 **f = g_new0(guint16 *, n); for (int i = 0; i < n; i++) { f[i] = g_malloc((size_t) W * H * 2); memset(f[i], 1, (size_t) W * H * 2); }
	g_autofree char *q = g_strdup_printf("%s/%s.txt", argv[1], argv[3]); FILE *t = fopen(q, "w"); fprintf(t, "size %d %d origin %d %d\n", W, H, x0, y0); guint last = 0; int lost = 0;
	for (int i = 0; i < n;) {
		g_mutex_lock(&c->lock); if (c->seq == last || !c->nheld) { g_mutex_unlock(&c->lock); g_usleep(1000); continue; } int id = c->held[c->nheld - 1]; Buf b = c->b[id]; if (last) lost += c->seq - last - 1; last = c->seq; fprintf(t, "%u us %.0f gain %.3f settle %d px %.2f %.2f speed %.3f light %.4f %.4f white %.4f level %.3f mean %.3f focus %d\n", last, b.us, b.gain, c->settle, c->px, c->py, c->speed, c->rg, c->bg, c->white, c->level, b.mean, b.focus); g_mutex_unlock(&c->lock);
		for (int y = 0; y < H; y++) memcpy(f[i] + (size_t) y * W, b.map + (size_t) (y0 + y) * c->stride + x0 * 2, W * 2); i++;
	}
	fclose(t); printf("%d frames, %d missed. %s\n", n, lost, ppp_camera_describe(c)); ppp_camera_free(c);
	g_autofree char *p = g_strdup_printf("%s/%s.raw", argv[1], argv[3]); FILE *o = fopen(p, "wb"); for (int i = 0; i < n; i++) { for (size_t k = 0; k < (size_t) W * H; k++) f[i][k] = (f[i][k] & 255) << 2 | f[i][k] >> 14; fwrite(f[i], 2, (size_t) W * H, o); g_free(f[i]); } fclose(o); return 0;
}
