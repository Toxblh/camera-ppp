/* Astrophotography from a phone that stands still: a few hundred short frames are added as they arrive, the sky
 * along its rotation and the ground as it is, and joined at the end. See the plan and the method in astro.c. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct Astro Astro;

typedef struct {
	float black;              /* 10-bit black level; 0: 64.4 */
	float focal_px;           /* focal length in pixels; 0: 3250 (3.64 mm over 1.12 um) */
	float k1;                 /* radial distortion, x_d = x_u * (1 + k1 * r_u^2) in units of the focal length */
	int fit_k1;               /* refine k1 from the star tracks once the sky has moved far enough (default on: pass -1 for off) */
	const float *lens[3];     /* 17x17 gain tables for r, g, b, copied; all NULL: the daylight tables of the rear
	                             camera when the frame is 4208x3120, else none */
	float wb_r, wb_b;         /* white balance gains; 0: daylight, which keeps the colours of stars true */
	const float *matrix;      /* 3x3 camera to sRGB, row major, copied; NULL: the daylight matrix of the rear camera.
	                             For lamp light pass wb, matrix and lens tables as PppEngine.color and lens_table give them */
	const unsigned *defects;  /* sorted y*w+x from the dark calibration, may be NULL; not kept, copied */
	int ndefects;
	const float *glow;        /* smooth dark signal per unit of gain and second in cells of 64 px (PppDark.glow), may be NULL; not kept, copied */
	int glow_w, glow_h;
	int phase_pixels;         /* 1: the IMX258 phase detection sites are in the frames (default for the rear camera) */
	int threads;              /* 0: 4 */
	int crop;                 /* border left out of the picture: astro_finish writes (w-2*crop) x (h-2*crop) */
	float gradient;           /* how much of the sky glow gradient is taken out, 0..1; 0: .85; negative: none */
	float noise_a, noise_b, noise_c; /* variance of a 10-bit sample: a*gain*signal + b + c*gain^2; 0: .688, .64, 1.68
	                                    (measured on the rear sensor: .172, .04, .105 in 8-bit units) */
	int flags;
} AstroOptions;
enum {
	ASTRO_PLAIN = 1,          /* no sky tracking: plain averaging on the sensor grid (tripod mode, and the reference in tests) */
	ASTRO_G_NEAREST = 2,      /* green from the nearest green site instead of the four around (experiment) */
	ASTRO_NO_REJECT = 4,      /* keep satellites and planes (tests) */
	ASTRO_NO_HOT = 8,         /* no search for hot pixels during the run (tests) */
	ASTRO_ALL_SKY = 16,       /* no ground in the picture: skip the sky/ground separation */
	ASTRO_NO_LENS = 32,       /* no lens shading correction even for the rear camera's frame size */
};

typedef struct {
	int frames, aligned;      /* frames added; frames whose sky was tracked */
	int stars, matched;       /* reference stars; those found in the last frame */
	float rms;                /* fit residual of the last frame, pixels */
	float drift;              /* how far the sky has moved since the first frame where it moved most, pixels */
	float turn;               /* how fast the sky turns against the camera, 1 = the rate of the stars. Above 1.05 while the
	                             frames are back to back: the phone is moving, or focal_px is too small */
	float k1;                 /* distortion in use */
	float sky_part;           /* share of the picture that is sky; 0 until the sky has moved far enough to tell it from the
	                             ground, and for good where nothing moves (a city at night: the plain sum is the picture) */
	int hot;                  /* hot pixels found during the run */
	long rejected;            /* samples left out as satellite or plane */
	double ms_last, ms_mean;  /* time of astro_add */
} AstroStatus;

/* The capture plan for a total time on the sky. */
typedef struct {
	double exposure_us;       /* per frame */
	double gain;              /* in PppShot units: 1 = four times the sensor's own */
	int frames;
	double frame_s;           /* time from frame to frame */
	double trail_px;          /* worst star trail within one frame */
	double drift_px;          /* worst movement of the sky over the whole capture */
} AstroPlan;
/* line_us: line time of the sensor mode (10.94 for the full IMX258 frame); max_lines: longest exposure the driver takes,
 * in lines (IMX258: 65515). */
AstroPlan astro_plan(double seconds, double line_us, int max_lines);

Astro *astro_new(int w, int h, const AstroOptions *opt);   /* NULL when memory is short; 13 bytes a pixel, w and h multiples of 32 */
/* One frame: w*h 10-bit samples, RGGB. Defective and phase pixels are repaired in place. exposure in seconds, gain as in
 * PppShot. Returns 0, or -1 when the frame could not be used at all. Takes about as long as status.ms_last says. */
int astro_add(Astro *a, uint16_t *raw, double exposure, double gain);
void astro_status(const Astro *a, AstroStatus *s);
/* A small picture of what has been gathered so far: pw*ph*3 bytes, any size up to w/8 x h/8 is cheap. */
void astro_preview(Astro *a, uint8_t *rgb, int pw, int ph);
/* The photo: (w-2*crop)*(h-2*crop)*3 bytes. linear may be NULL; otherwise it receives the same picture before the tone
 * curve, three floats a pixel in 10-bit units of one frame (tests). The context can only be freed afterwards. */
int astro_finish(Astro *a, uint8_t *rgb, float *linear);
void astro_free(Astro *a);

#ifdef __cplusplus
}
#endif
