/* Camera movement between two pictures, and the calm path for the film. No GLib, no device:
 * tools/test-steady.c runs it on the computer. */
#include "steady.h"
#include <math.h>
#include <stdlib.h>
typedef unsigned char guint8;
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, l, h) MIN(MAX(x, l), h)
#define ABS(a) abs(a)
#define TRUE 1
#define FALSE 0
typedef int gboolean;

static int block(const guint8 *a, const guint8 *b, int stride, int n) { int s = 0; for (int y = 0; y < n; y++, a += stride, b += stride) for (int x = 0; x < n; x++) s += ABS(a[x] - b[x]); return s; }
static float top3(int l, int m, int r) { int d = l - 2 * m + r; return d > 0 ? CLAMP(.5f * (l - r) / d, -.5f, .5f) : 0; }
void steady_motion(const guint8 *p4, const guint8 *p8, const guint8 *q4, const guint8 *q8, int W4, int H4, const float vel[3], float d[3])
{
	const int W8 = W4 / 2, H8 = H4 / 2; d[0] = d[1] = d[2] = 0;
	enum { GX = 9, GY = 6, R = 7, S = 16 }; struct { float x, y, dx, dy, w; } g[GX * GY]; int k = 0; const int pu = lrintf(vel[0] / 8), pv = lrintf(vel[1] / 8);
	for (int gy = 0; gy < GY; gy++) for (int gx = 0; gx < GX; gx++) {
		int x = (W8 - S) * (gx * 2 + 1) / (GX * 2), z = (H8 - S) * (gy * 2 + 1) / (GY * 2), best = 1 << 30, bu = 0, bv = 0; const guint8 *p = p8 + z * W8 + x; long sum = 0; int cnt = 0;
		for (int dv = -R; dv <= R; dv++) for (int du = -R; du <= R; du++) { int u = x + pu + du, t = z + pv + dv; if (u < 0 || t < 0 || u + S > W8 || t + S > H8) continue; int e = block(p, q8 + t * W8 + u, W8, S); sum += e; cnt++; if (e < best) { best = e; bu = pu + du; bv = pv + dv; } }
		if (cnt < 60 || best * 1.8f > (float) sum / cnt) continue; /* flat, or nothing like it */
		int x4 = 2 * x, y4 = 2 * z, c9[5][5], b4 = 1 << 30, u4 = 0, v4 = 0; p = p4 + y4 * W4 + x4; gboolean ok = TRUE;
		for (int dv = -2; dv <= 2 && ok; dv++) for (int du = -2; du <= 2; du++) { int u = x4 + 2 * bu + du, t = y4 + 2 * bv + dv; if (u < 0 || t < 0 || u + 32 > W4 || t + 32 > H4) { ok = FALSE; break; } int e = block(p, q4 + t * W4 + u, W4, 32); c9[dv + 2][du + 2] = e; if (ABS(du) < 2 && ABS(dv) < 2 && e < b4) { b4 = e; u4 = du; v4 = dv; } }
		if (!ok) continue; int *m = &c9[v4 + 2][u4 + 2]; g[k].x = (x4 + 16) * 4 - W4 * 2.f; g[k].y = (y4 + 16) * 4 - H4 * 2.f; g[k].dx = 4 * (2 * bu + u4 + top3(m[-1], b4, m[1])); g[k].dy = 4 * (2 * bv + v4 + top3(m[-5], b4, m[5])); g[k].w = 1; k++;
	}
	if (k >= 6) { /* most blocks agree on the camera; people walking by do not count */
		float mx[GX * GY], my[GX * GY]; for (int i = 0; i < k; i++) { mx[i] = g[i].dx; my[i] = g[i].dy; } for (int i = 1; i < k; i++) for (int j = i; j && mx[j] < mx[j-1]; j--) { float t = mx[j]; mx[j] = mx[j-1]; mx[j-1] = t; } for (int i = 1; i < k; i++) for (int j = i; j && my[j] < my[j-1]; j--) { float t = my[j]; my[j] = my[j-1]; my[j-1] = t; }
		d[0] = mx[k / 2]; d[1] = my[k / 2];
		for (int it = 0; it < 6; it++) {
			double A[3][4] = { { 0 } }; for (int i = 0; i < k; i++) { float ex = g[i].dx - (d[0] - d[2] * g[i].y), ey = g[i].dy - (d[1] + d[2] * g[i].x), w = 1 / (1 + (ex * ex + ey * ey) / 9); double X[3] = { 1, 0, -g[i].y }, Y[3] = { 0, 1, g[i].x }; for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) A[a][b] += w * (X[a] * X[b] + Y[a] * Y[b]); A[a][3] += w * (X[a] * g[i].dx + Y[a] * g[i].dy); } }
			A[2][2] += 4e5; /* roll only with good evidence */
			for (int a = 0; a < 3; a++) { double f = A[a][a]; if (fabs(f) < 1e-9) goto out; for (int b = a; b < 4; b++) A[a][b] /= f; for (int r = 0; r < 3; r++) if (r != a) { double h = A[r][a]; for (int b = a; b < 4; b++) A[r][b] -= h * A[a][b]; } }
			for (int a = 0; a < 3; a++) d[a] = A[a][3];
		}
out:;
	} else for (int a = 0; a < 3; a++) d[a] = vel[a] * .7f; /* nothing to hold on to: coast */
}

/* film position for frame n from the path around it, up to frame `last` */
void steady_smooth(const float (*path)[3], int hist, unsigned n, unsigned first, unsigned last, int ahead, float sg, const float lim[3], float S[3])
{
	float pass[9][3];
	/* average, keep within the border, then soften the corners that this makes */
	for (int i = -4; i <= 4; i++) { unsigned m = CLAMP((long long) n + i, first, last); double s[3] = { 0 }, sw = 0; for (int j = -2 * ahead; j <= ahead; j++) { long long t = (long long) m + j; if (t < first || t > last) continue; double w = exp(-j * j / (2. * sg * sg)); for (int a = 0; a < 3; a++) s[a] += w * path[t % hist][a]; sw += w; } for (int a = 0; a < 3; a++) { float p = path[m % hist][a]; pass[i + 4][a] = CLAMP((float) (s[a] / sw), p - lim[a], p + lim[a]); } }
	for (int a = 0; a < 3; a++) { float s = 0, sw = 0; for (int i = 0; i < 9; i++) { float w = expf(-(i - 4) * (i - 4) / 8.f); s += w * pass[i][a]; sw += w; } float p = path[n % hist][a]; S[a] = CLAMP(s / sw, p - lim[a], p + lim[a]); }
}
