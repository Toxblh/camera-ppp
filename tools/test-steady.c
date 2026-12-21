/* frames.raw (W4*H4 luma each) -> measured movement per frame, one line each */
#include "../src/steady.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int c, char **v)
{
	int W = atoi(v[2]), H = atoi(v[3]), n = 0; FILE *f = fopen(v[1], "rb"); unsigned char *q[2][2]; for (int i = 0; i < 4; i++) q[i / 2][i % 2] = malloc(W * H); float vel[3] = { 0 }, d[3]; (void) c;
	static float path[4096][3];
	while (fread(q[n & 1][0], 1, W * H, f) == (size_t) (W * H)) {
		unsigned char *a = q[n & 1][0], *b = q[n & 1][1]; for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) b[y * (W / 2) + x] = (a[2*y*W+2*x] + a[2*y*W+2*x+1] + a[(2*y+1)*W+2*x] + a[(2*y+1)*W+2*x+1] + 2) >> 2;
		if (n) { steady_motion(q[!(n & 1)][0], q[!(n & 1)][1], a, b, W, H, vel, d); memcpy(vel, d, sizeof d); for (int k = 0; k < 3; k++) path[n][k] = path[n-1][k] + d[k]; } n++;
	}
	float lim[3] = { atof(v[4]), atof(v[5]), atof(v[6]) }, sg = atof(v[7]);
	for (int i = 0; i < n; i++) { float S[3]; int last = i + 12 < n ? i + 12 : n - 1; steady_smooth((const float (*)[3]) path, 4096, i, i > 45 ? i - 45 : 0, last, 12, sg, lim, S); printf("%f %f %f %f %f %f\n", path[i][0], path[i][1], path[i][2], S[0], S[1], S[2]); } return 0;
}
