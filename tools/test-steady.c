/* frames.raw (W4*H4 luma each) -> per frame its path and the film's, and the poses of its rows with a gyroscope: test-steady RAW W4 H4
 * LIMITS(3) SIGMA [GYRO], floats: turning in canvas px and rad at 9 heights of every frame. As video.c does it, less its doubts */
#include "../src/steady.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int c, char **v)
{
	int W = atoi(v[2]), H = atoi(v[3]), n = 0; FILE *f = fopen(v[1], "rb"); unsigned char *q[2][2]; for (int i = 0; i < 4; i++) q[i / 2][i % 2] = malloc(W * H); float vel[3] = { 0 }, d[3];
	static float path[4096][3], turn[4096][3], rest[4096][3], cam[4096][3], at[4096][9][3]; static long long when[4096]; for (int i = 0; i < 4096; i++) when[i] = i * 33333333ll; FILE *gy = c > 8 ? fopen(v[8], "rb") : NULL; if (gy) { c = fread(at, sizeof *at, 4096, gy); fclose(gy); for (int i = 0; i < c * 27; i++) turn[i / 27][i % 3] += at[i / 27][i / 3 % 9][i % 3] / 9; }
	while (fread(q[n & 1][0], 1, W * H, f) == (size_t) (W * H)) {
		unsigned char *a = q[n & 1][0], *b = q[n & 1][1]; for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) b[y * (W / 2) + x] = (a[2*y*W+2*x] + a[2*y*W+2*x+1] + a[(2*y+1)*W+2*x] + a[(2*y+1)*W+2*x+1] + 2) >> 2;
		if (n) { float rs[3]; if (gy) for (int k = 0; k < 3; k++) { rs[k] = n > 1 ? rest[0][k] : 0; vel[k] = at[n][4][k] - at[n - 1][4][k] + rs[k]; }
			steady_motion(q[!(n & 1)][0], q[!(n & 1)][1], a, b, W, H, vel, gy != NULL, d); if (gy) for (int k = 0; k < 3; k++) rest[0][k] = rs[k] + .3f * (d[k] - vel[k]); memcpy(vel, d, sizeof d); for (int k = 0; k < 3; k++) path[n][k] = path[n-1][k] + d[k]; } n++;
	}
	float lim[3] = { atof(v[4]), atof(v[5]), atof(v[6]) }, sg = atof(v[7]); float h[4] = { 0 };
	for (int i = 0; i < n; i++) { memcpy(cam[i], path[i], sizeof *cam); if (gy) { steady_rest((const float (*)[3]) path, (const float (*)[3]) turn, when, 4096, i, 0, n - 1, 1, rest[i]); for (int k = 0; k < 3; k++) cam[i][k] = turn[i][k] + rest[i][k]; } }
	for (int i = 0; i < n; i++) { float S[3]; int last = i + 12 < n ? i + 12 : n - 1; steady_smooth((const float (*)[3]) cam, 4096, i, i > 45 ? i - 45 : 0, last, 12, sg, lim, h, S); printf("%f %f %f %f %f %f", cam[i][0], cam[i][1], cam[i][2], S[0], S[1], S[2]); for (int r = 0; r < 27; r++) { const float t = (r / 3 / 8.f - .5f) * .97f, *q = rest[i], *o = rest[t < 0 ? i ? i - 1 : 0 : i + 1 < n ? i + 1 : i]; printf(" %f", gy ? at[i][r / 3][r % 3] + q[r % 3] + (o[r % 3] - q[r % 3]) * fabsf(t) : 0); } puts(""); } return 0;
}
