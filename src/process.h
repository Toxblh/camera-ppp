/* Burst merge and development for RGGB RAW frames (the front sensor crop starts at odd x,y). */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
	double gain;            /* gain in legacy DN units (rear 1 = 4x sensor gain) */
	double wb_r, wb_b;      /* 0: estimate from the reference frame */
	double ev;              /* brightness, stops */
	int superres;           /* 2: develop the middle half of the frame on a grid twice as fine */
	int bits;               /* 0 or 8: uint8_t, 10: native uint16_t with bits 0..9 populated */
	int plain;              /* front: taken with the sensor's pixel filter off */
	double black10;         /* black level of 10-bit frames, 0: the sensor's own */
	int shorts;             /* so many of the frames, the last ones, got less light, for what is burnt out in the others */
	double less, short_gain;        /* how many times less, and their gain */
} PppShot;

#define PPP_LIVE 3              /* bytes_per_sample for memory straight from the camera driver: high 8 bits first, low 2 on top of the second byte */

typedef struct {
	int used, reference, specks;    /* specks: bad pixels found in the burst itself (front, dark) */
	double shake;           /* largest frame-to-reference shift, sensor pixels */
	double ms_align, ms_merge, ms_finish, ms_total;
	double wb_r, wb_b;
	double burnt;           /* share of the photo taken from the short frames */
	/* HDR gain map, 8 bits, 0..gain_max stops, to be freed by the caller; NULL when nothing in the scene is brighter than white */
	uint8_t *gain; int gain_w, gain_h; float gain_max;
} PppReport;

/* One per sensor. process.c is compiled for each of them, so sizes stay constants inside. */
typedef struct {
	int w, h;               /* area that is developed */
	int out_w, out_h;       /* size of the photo */
	/* frames (w*h samples each) are modified. rgb: out_w*out_h*3. Returns 0 on success. */
	int (*develop)(uint8_t **frames, int n, const PppShot *shot, uint8_t *rgb, PppReport *rep);
	/* red/green and blue/green of the light source, from sparse RAW samples (1 byte: 8-bit, 2 bytes: 10-bit) */
	void (*estimate_light)(const uint8_t *raw, int stride, int bytes_per_sample, float *rg, float *bg);
	/* the same from 64x48 means of r,g,b in sensor units (0..255, black removed) */
	void (*light_from_cells)(const float cells[48 * 64][3], float *rg, float *bg);
	/* 3x3 colour matrix (row major) and white balance gains for a light source */
	void (*color)(float rg, float bg, float m[9], float gains[3]);
	const float *(*lens_table)(int channel);   /* 17x17 */
	float lamp[2];
	/* sorted sample positions (y*w+x) found by dark calibration on this very phone */
	void (*set_defects)(const unsigned *list, int n);
	float black, noise;     /* black level of truncated 8-bit samples; shot noise per unit of gain */
	float black10;          /* black level of 10-bit samples */
	void (*scene)(float gain, float ev);             /* before estimate_light on live frames and light_from_cells: gain, and time x gain in us */
	void (*black_sites)(float gain, float over[4]);  /* what each colour site (R G / G B) has over black10 at this gain, 10-bit units */
	void (*plain)(int on);  /* front: the sensor's pixel filter is off, for black_sites */
} PppEngine;
extern const PppEngine ppp_rear, ppp_front;
#ifdef __cplusplus
}
#endif
