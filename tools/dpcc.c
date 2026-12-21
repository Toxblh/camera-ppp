/* How visible the phase detection pixels stay behind the ISP's defect filter, for several settings of it. dpcc DIR [WIDTH HEIGHT: the video size instead of the full one [keep]] */
#include "../src/camera.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const struct { const char *name, *set; } T[] = {
	{ "all tests",  "3 0707 0c0c 0606 0505 0 0 0" },
	{ "line 4/2",   "3 0702 0c04 0602 0505 0 0 0" },
	{ "line 2/1",   "3 0702 0c02 0601 0505 0 0 0" },
	{ "line+peak",  "7 0702 0c04 0602 0505 0701 0504 2020" }, /* the one in use */
};
int main(int argc, char **argv)
{
	enum { N = 4 }; const int W = argc > 3 ? atoi(argv[2]) : 4160, H = argc > 3 ? atoi(argv[3]) : 3120; GError *e = NULL; if (argc < 4) g_setenv("PPP_ISP_FULL", "1", TRUE); g_setenv("PPP_ISP_PLAIN", "1", TRUE); unsigned char *b = malloc((size_t) W * H * 3 / 2 * N);
	for (unsigned t = 0; t < G_N_ELEMENTS(T); t++) {
		g_setenv("PPP_DPCC", T[t].set, TRUE); PppCamera *v = ppp_camera_new(FALSE, TRUE, &e); if (!v) { puts(e->message); return 1; }
		for (int i = 0; i < 200 && ppp_camera_get_sequence(v) < 50; i++) g_usleep(50000);
		g_autofree char *p = g_strdup_printf("%s/dpcc.nv12", argv[1]); remove(p); ppp_camera_dump(v, p, N); ppp_camera_free(v);
		FILE *f = fopen(p, "rb"); size_t got = f ? fread(b, W * H * 3 / 2, N, f) : 0; if (f) fclose(f); if (got != N) { printf("%s: no frames\n", T[t].name); continue; }
		static double s[32][32], n[32][32]; memset(s, 0, sizeof s); memset(n, 0, sizeof n); double hp = 0, hn = 0, mean = 0;
		for (int k = 0; k < N; k++) { const unsigned char *y = b + (size_t) k * W * H * 3 / 2;
			for (int j = 200; j < H - 200; j++) for (int i = 200; i < W - 200; i++) { const unsigned char *q = y + j * W + i; int d = 4 * q[0] - q[-2] - q[2] - q[-2 * W] - q[2 * W]; mean += q[0]; if (abs(d) > 160) continue; s[j % 32][i % 32] += d / 4.; n[j % 32][i % 32]++; hp += d * d / 16.; hn++; } }
		double m[1024], a = 0; for (int k = 0; k < 1024; k++) { m[k] = fabs(s[k / 32][k % 32] / n[k / 32][k % 32]); a += m[k] / 1024; }
		for (int i = 0; i < 8; i++) for (int j = i + 1; j < 1024; j++) if (m[j] > m[i]) { double z = m[i]; m[i] = m[j]; m[j] = z; }
		printf("%-11s level %.0f  dots %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f  others %.2f  grain %.2f\n", T[t].name, mean / N / (W - 400) / (H - 400), m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], a, sqrt(hp / hn)); fflush(stdout); if (argc > 4) { g_autofree char *q = g_strdup_printf("%s/%u.nv12", argv[1], t); rename(p, q); } else remove(p);
	}
	return 0;
}
