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
int steady_motion(const guint8 *p4, const guint8 *p8, const guint8 *q4, const guint8 *q8, int W4, int H4, const float vel[3], int known, float d[3])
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
		if (known) { int near = 0; for (int i = 0; i < k; i++) near += hypotf(g[i].dx - vel[0] + vel[2] * g[i].y, g[i].dy - vel[1] - vel[2] * g[i].x) < 4; if (near >= 5 && near * 6 > k) for (int a = 0; a < 3; a++) d[a] = vel[a]; } /* somebody large walks by: the room is where the gyroscope says */
		for (int it = 0; it < 6; it++) {
			double A[3][4] = { { 0 } }; for (int i = 0; i < k; i++) { float ex = g[i].dx - (d[0] - d[2] * g[i].y), ey = g[i].dy - (d[1] + d[2] * g[i].x), w = 1 / (1 + (ex * ex + ey * ey) / 9); double X[3] = { 1, 0, -g[i].y }, Y[3] = { 0, 1, g[i].x }; for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) A[a][b] += w * (X[a] * X[b] + Y[a] * Y[b]); A[a][3] += w * (X[a] * g[i].dx + Y[a] * g[i].dy); } }
			A[2][2] += 4e5; /* roll only with good evidence */
			for (int a = 0; a < 3; a++) { double f = A[a][a]; if (fabs(f) < 1e-9) goto out; for (int b = a; b < 4; b++) A[a][b] /= f; for (int r = 0; r < 3; r++) if (r != a) { double h = A[r][a]; for (int b = a; b < 4; b++) A[r][b] -= h * A[a][b]; } }
			for (int a = 0; a < 3; a++) d[a] = A[a][3];
		}
out:;
	} else for (int a = 0; a < 3; a++) d[a] = vel[a] * (known ? 1 : .7f); /* nothing to hold on to: coast */
	return k >= 6 ? k : 0;
}
/* What the gyroscope does not see, the phone's own shift and the gyroscope's drift: the picture's path less the turning, without
 * the picture's errors from frame to frame: averaged over sg frames, roll over 3, no shift of the phone looks like that. The window is
 * narrower at the ends of what is known. A line over the time, when (ns): the drift goes on while a frame is dropped. */
void steady_rest(const float (*path)[3], const float (*turn)[3], const long long *when, int hist, unsigned n, unsigned first, unsigned last, float sg, float r[3])
{
	const int e = MIN(MIN(n - first, last - n), 8), o = n % hist;
	for (int a = 0; a < 3; a++) {
		const float g = a < 2 ? sg : 3, d0 = path[o][a] - turn[o][a]; float s = 0, st = 0, stt = 0, sd = 0, std = 0;
		for (int j = -e; j <= e; j++) { const int i = (n + j) % hist; const float w = expf(-j * j / (2 * g * g)), t = (when[i] - when[o]) * 3e-8f, d = path[i][a] - turn[i][a] - d0; s += w; st += w * t; stt += w * t * t; sd += w * d; std += w * t * d; }
		const float det = s * stt - st * st; r[a] = d0 + (det > 1e-3f ? sd * stt - st * std : sd) / (det > 1e-3f ? det : s);
	}
}
/* The film's position for frame n from the path around it, up to frame `last`; to be asked for frame after frame. A hand that only
 * trembles or sways a little leaves the film where it is, as on a tripod: the averaged path moves in a play of some pixels and
 * takes the film along when it leaves that. The more of the border a strong shake needs, the less play. hold: where that was 6 frames ago, and whether there is such; zero before the first */
void steady_smooth(const float (*path)[3], int hist, unsigned n, unsigned first, unsigned last, int ahead, float sg, const float lim[3], float hold[4], float S[3])
{
	enum { L = 6 }; float at[3], sum[3] = { 0 }, sw = 0;
	for (int i = -L; i <= L; i++) {
		const unsigned m = CLAMP((long long) n + i, first, last); double s[3] = { 0 }, w = 0; for (int j = -2 * ahead; j <= ahead; j++) { long long t = (long long) m + j; if (t < first || t > last) continue; const double e = exp(-j * j / (2. * sg * sg)); for (int a = 0; a < 3; a++) s[a] += e * path[t % hist][a]; w += e; }
		const float soft = expf(-i * i / 18.f); sw += soft;
		for (int a = 0; a < 3; a++) {
			const float p = path[m % hist][a], q = CLAMP((float) (s[a] / w), p - lim[a], p + lim[a]), play = MIN(.35f * lim[a], 24) * (1 - MIN(fabsf(p - q) / lim[a], 1));
			at[a] = i > -L ? at[a] : hold[3] ? hold[a] : q; at[a] = CLAMP(at[a], q - play, q + play); at[a] = CLAMP(at[a], p - lim[a], p + lim[a]); sum[a] += soft * at[a]; if (i == -L) hold[a] = at[a];
		}
	}
	hold[3] = 1; for (int a = 0; a < 3; a++) { const float p = path[n % hist][a]; S[a] = CLAMP(sum[a] / sw, p - lim[a], p + lim[a]); }
}
