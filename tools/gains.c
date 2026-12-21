/* Same light, same total gain, split differently between the sensor's analogue and digital gain: temporal noise from pairs of frames. */
#include "../src/camera-private.h"
static void look(PppCamera *c, float a, int d, float us)
{
	g_mutex_lock(&c->lock); c->settle = 1 << 30; ppp_set_ctrl(c->sfd, V4L2_CID_ANALOGUE_GAIN, 512 - lrintf(512 / a)); ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, d); if (us) ppp_set_ctrl(c->sfd, V4L2_CID_EXPOSURE, lrint(us / c->line_us)); g_mutex_unlock(&c->lock); g_usleep(700000);
	enum { X = 1024, Y = 768 }; static guint16 f[2][Y][X]; guint last = 0; guint clip = 0, low[4] = { 0 };
	for (int k = 0; k < 2; k++) { for (;;) { g_mutex_lock(&c->lock); if (c->nheld && c->seq != last) break; g_mutex_unlock(&c->lock); g_usleep(5000); } last = c->seq; const guint8 *p = c->b[c->held[c->nheld - 1]].map; for (int y = 0; y < Y; y++) { guint8 r[X * 2]; memcpy(r, p + (size_t) (y * 2 + 700) * c->stride + 1400 * 2, sizeof r); for (int x = 0; x < X; x++) f[k][y][x] = r[2 * x] << 2 | r[2 * x + 1] >> 6; } g_mutex_unlock(&c->lock); g_usleep(80000); }
	/* green pixels, by level: noise as a share of the signal */
	double s[8] = { 0 }, v[8] = { 0 }, n[8] = { 0 }, bk = 62.8; for (int y = 0; y < Y; y++) for (int x = 1; x < X; x += 2) { float m = (f[0][y][x] + f[1][y][x]) / 2.f - bk, e = (int) f[0][y][x] - f[1][y][x]; low[f[0][y][x] & 3]++; clip += f[0][y][x] >= 1020; float t = a * d / 256 * (us ? us / 10003 : 1); int b = CLAMP((int) (log2f(MAX(m / t, .01f)) + 4), 0, 7); s[b] += m; v[b] += e * e / 2; n[b]++; }
	printf("analogue %5.2f digital %5.2f total %5.1f  low bits %.2f %.2f %.2f %.2f clipped %.4f  SNR by light:", a, d / 256., a * d / 256, low[0] / (Y * X / 2.), low[1] / (Y * X / 2.), low[2] / (Y * X / 2.), low[3] / (Y * X / 2.), clip / (Y * X / 2.)); for (int b = 0; b < 8; b++) if (n[b] > 3000) printf(" %d:%.2f", b, s[b] / n[b] / sqrt(v[b] / n[b])); puts("");
}
int main(void)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(FALSE, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3000000); puts(ppp_camera_describe(c)); int d0 = ppp_get_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN);
	look(c, 5.45, 1024, 0); look(c, 16, 349, 0); look(c, 16, 256, 0); look(c, 5.45, 1024, 0); look(c, 4, 1024, 0); look(c, 16, 256, 0); look(c, 1, 1024, 0); look(c, 4, 256, 0); look(c, 1, 256, 0);
	ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, d0); ppp_camera_free(c); return 0;
}
