#pragma once
/* luma at a quarter and an eighth of the canvas; result: x, y in canvas px, roll in radians. vel: the movement to expect, from the
 * frame before or, known, from the gyroscope. Returns how many blocks were of use, 0: nothing seen, d is a guess */
int steady_motion(const unsigned char *p4, const unsigned char *p8, const unsigned char *q4, const unsigned char *q8, int W4, int H4, const float vel[3], int known, float d[3]);
void steady_rest(const float (*path)[3], const float (*turn)[3], const long long *when, int hist, unsigned n, unsigned first, unsigned last, float sigma, float r[3]);
void steady_smooth(const float (*path)[3], int hist, unsigned n, unsigned first, unsigned last, int ahead, float sigma, const float lim[3], float hold[4], float S[3]);
