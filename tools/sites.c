/* Means of the four colour sites of every frame of a 16-bit file (tools/bracket.c), 10-bit units: sites FILE W H */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v)
{
	if (c < 4) return 1; const int w = atoi(v[2]), h = atoi(v[3]); FILE *f = fopen(v[1], "rb"); uint16_t *p = malloc((size_t) w * h * 2);
	for (int i = 0; f && fread(p, 2, (size_t) w * h, f) == (size_t) w * h; i++) { double m[4] = { 0 }; for (int y = 100; y < h - 100; y++) for (int x = 100; x < w - 100; x++) { int a = p[(size_t) y * w + x]; m[(y & 1) * 2 + (x & 1)] += a < 300 ? a : 300; } printf("%d", i); for (int k = 0; k < 4; k++) printf(" %.3f", m[k] / ((w - 200) / 2) / ((h - 200) / 2)); puts(""); }
	return 0;
}
