/* The sensor's noise at each gain, from pairs of frames of a still scene: var = A*gain*signal + B, in 8-bit units. noise [front] */
#include "../src/camera-private.h"
static int cmp(const void *a, const void *b) { float x = *(const float *) a, y = *(const float *) b; return x < y ? -1 : x > y; }
int main(int argc, char **argv)
{
	GError *e = NULL; setvbuf(stdout, NULL, _IOLBF, 0); PppCamera *c = ppp_camera_new(argc > 1, FALSE, &e); if (!c) { puts(e->message); return 1; } g_usleep(3000000); puts(ppp_camera_describe(c)); const float ev = c->us * c->gain;
	enum { X = 1536, Y = 1152, S = 16, N = X / S * (Y / S) }; static guint16 f[2][Y][X]; static float mu[N], va[N], so[N], sp[N];
	for (float g = c->m->front ? .5f : .25f; g <= 16; g *= 2) {
		float us = CLAMP(ev / g, 100, 60000); g_mutex_lock(&c->lock); ppp_expose(c, us, g); c->settle = 1 << 30; float tg = c->tgain; g_mutex_unlock(&c->lock); g_usleep(900000); guint last = 0; float worst = 0;
		for (int k = 0; k < 2; k++) { for (;;) { g_mutex_lock(&c->lock); if (c->nheld && c->seq != last) break; g_mutex_unlock(&c->lock); g_usleep(3000); } last = c->seq; const guint8 *p = c->b[c->held[c->nheld - 1]].map; for (int y = 0; y < Y; y++) { static guint16 r[X]; memcpy(r, p + (size_t) (y + (c->h - Y) / 2 & ~1) * c->stride + ((c->w - X) / 2 & ~1) * 2 + (y & 1 ? c->stride : 0) * 1, sizeof r); for (int x = 0; x < X; x++) f[k][y][x] = (r[x] & 255) << 2 | r[x] >> 14; } g_mutex_unlock(&c->lock); }
		int n = 0; for (int j = 0; j + S <= Y; j += S) for (int i = 0; i + S <= X; i += S) { double m = 0, m2 = 0, d = 0, d2 = 0; int q = 0; for (int y = j + 1; y < j + S; y += 2) for (int x = i; x < i + S; x += 2) { double a = f[0][y][x] / 4., b = f[1][y][x] / 4., s = (a + b) / 2; m += s; m2 += s * s; d += a - b; d2 += (a - b) * (a - b); q++; } mu[n] = m / q - c->m->eng->black - (c->m->front ? 0 : .4f); sp[n] = m2 / q - m * m / q / q; va[n] = (d2 / q - d * d / q / q) / 2 * q / (q - 1); n++; }
		memcpy(so, sp, n * sizeof *so); qsort(so, n, sizeof *so, cmp); float flat = so[n / 2]; /* the flatter half; medians in 8 classes of signal */
		int k = 0; for (int i = 0; i < n; i++) if (sp[i] <= flat && mu[i] < 220) { mu[k] = mu[i]; va[k++] = va[i]; } memcpy(so, mu, k * sizeof *so); qsort(so, k, sizeof *so, cmp); double sx = 0, sy = 0, sxx = 0, sxy = 0; int cl = 0; float lo = so[k / 50], hi = so[k - 1 - k / 50];
		for (int b = 0; b < 8; b++) { float t0 = so[MIN(k - 1, k / 50 + b * (k - k / 25) / 8)], t1 = so[MIN(k - 1, k / 50 + (b + 1) * (k - k / 25) / 8)]; static float v[N]; int q = 0; double m = 0; for (int i = 0; i < k; i++) if (mu[i] >= t0 && mu[i] < t1) { v[q++] = va[i]; m += mu[i]; } if (q < 20) continue; qsort(v, q, sizeof *v, cmp); m /= q; double y = v[q / 2]; sx += m; sy += y; sxx += m * m; sxy += m * y; cl++; }
		double A = (cl * sxy - sx * sy) / (cl * sxx - sx * sx), B = (sy - A * sx) / cl; printf("gain %5.2f time %5.0f us signal %.1f..%.1f: var = %.4f*signal + %.3f   A = %.4f\n", tg, us, lo, hi, A, B, A / tg); (void) worst;
	}
	printf("%s\n", ppp_camera_describe(c)); ppp_camera_free(c); return 0;
}
