/* Dark calibration: what the sensor shows with the lens covered. Two sets of frames at one gain, a short exposure and a
 * long one (the astro frame), tell the offset of a pixel from its dark current; the list then says for any shot which
 * pixels will stand out of its noise, instead of one fixed list for every exposure. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t pos; float offset, rate; } PppDarkPixel;   /* excess over its neighbours = gain * (offset + rate * seconds), 10-bit units; pos = y*w+x */
typedef struct {
	int w, h;
	float black[4];             /* level per colour site (y&1)*2+(x&1), short set */
	float read_noise[2];        /* sd of one sample from frame to frame, short and long set */
	float gain, seconds[2];     /* how the two sets were taken */
	float temp;                 /* degrees C at calibration, whatever thermometer the caller has */
	float dark_rate;            /* mean dark signal, 10-bit units per unit of gain and second */
	float row_fixed, col_fixed; /* rms of the pattern that repeats in every frame, per row and per column */
	float row_temporal;         /* rms of what a whole row moves by from frame to frame */
	float light;                /* mean level above black of the long set: large means the lens was not covered */
	int npix; PppDarkPixel *pix; /* sorted by pos */
	int gw, gh; float *glow;    /* smooth dark signal (amplifier glow) in 64 px cells, per unit of gain and second */
} PppDark;

typedef struct PppDarkRun PppDarkRun;
PppDarkRun *ppp_dark_begin(int w, int h);
/* set 0: short exposure, set 1: long. Frames of a set share exposure and gain, both sets the gain. */
void ppp_dark_add(PppDarkRun *r, const uint16_t *raw, int set, double seconds, double gain);
/* 0 on success; 1: too much light (d->light says how much); 2: too few frames (4 a set at least). Frees the run. */
int ppp_dark_end(PppDarkRun *r, float temp, PppDark *d);
void ppp_dark_free(PppDark *d);
int ppp_dark_save(const PppDark *d, const char *path);
int ppp_dark_load(PppDark *d, const char *path);
/* Pixels that will stand out by more than k sigma in a shot of this exposure, gain and temperature, sigma being the
 * noise of one sample of the shot (after averaging, if it is a burst). Sorted positions, at most max; returns the count.
 * Dark current doubles every 6.5 degrees. */
int ppp_dark_select(const PppDark *d, double seconds, double gain, float temp, float sigma, float k, unsigned *list, int max);

#ifdef __cplusplus
}
#endif
