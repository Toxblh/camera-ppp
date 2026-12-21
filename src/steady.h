#pragma once
/* luma at a quarter and an eighth of the canvas; result: x, y in canvas px, roll in radians */
void steady_motion(const unsigned char *p4, const unsigned char *p8, const unsigned char *q4, const unsigned char *q8, int W4, int H4, const float vel[3], float d[3]);
void steady_smooth(const float (*path)[3], int hist, unsigned n, unsigned first, unsigned last, int ahead, float sigma, const float lim[3], float S[3]);
