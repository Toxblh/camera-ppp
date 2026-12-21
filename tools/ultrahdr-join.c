/* ultrahdr-join PHOTO.jpg MAP.jpg STOPS OUT.jpg */
#include "../src/ultrahdr.h"
#include <stdio.h>
#include <stdlib.h>
static uint8_t *load(const char *p, size_t *n) { FILE *f = fopen(p, "rb"); if (!f) exit(1); fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f); uint8_t *d = malloc(*n); if (fread(d, 1, *n, f) != *n) exit(1); fclose(f); return d; }
int main(int c, char **v) { size_t a, b, n; uint8_t *p = load(v[1], &a), *m = load(v[2], &b), *o = ultrahdr_join(p, a, m, b, atof(v[3]), &n); FILE *f = fopen(v[4], "wb"); fwrite(o, 1, n, f); fclose(f); return 0; }
