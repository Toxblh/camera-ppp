/* Do the two low bits of the sensor's 10 ever change? Under several sensor settings. byte 0 holds the top 8 bits, the top half of byte 1 the rest. */
#include "../src/camera-private.h"
static void look(PppCamera *c, const char *n)
{
	g_usleep(1200000); g_mutex_lock(&c->lock); guint low[16] = { 0 }, eq = 0, tot = 0; static guint8 row[8416]; const guint8 *p = c->b[c->held[c->nheld - 1]].map; char s[200] = ""; int l = 0;
	for (int y = 1000; y < c->h - 100; y += 7) { memcpy(row, p + (size_t) y * c->stride, sizeof row); for (int x = 0; x < 8416; x += 2) low[row[x + 1] >> 4]++, tot++; if (y == 1000) for (int x = 2000; x < 2024; x += 2) l += sprintf(s + l, " %d.%x", row[x], row[x + 1]); }
	g_mutex_unlock(&c->lock); printf("%-22s low nibble:", n); for (int i = 0; i < 16; i++) if (low[i]) printf(" %x:%.4f", i, low[i] / (double) tot); printf("  |%s\n", s);
}
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(argc > 1, FALSE, &e); if (!c) { puts(e->message); return 1; } look(c, "picture"); int dg = ppp_get_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN); printf("digital gain %d\n", dg);
	char n[40]; for (int t = 1; t <= 4; t++) { int r = ppp_set_ctrl(c->sfd, V4L2_CID_TEST_PATTERN, t); sprintf(n, "test pattern %d (%d)", t, r); look(c, n); } ppp_set_ctrl(c->sfd, V4L2_CID_TEST_PATTERN, 0);
	for (int k = 0; k < 3; k++) { int g = (int[]) { 1.37 * 256, 2 * 256, 4 * 256 }[k], r = ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, dg > 512 ? g * 4 : g); sprintf(n, "digital gain %d (%d)", ppp_get_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN), r); look(c, n); } ppp_set_ctrl(c->sfd, V4L2_CID_DIGITAL_GAIN, dg);
	look(c, "picture again"); ppp_camera_free(c); return 0;
}
