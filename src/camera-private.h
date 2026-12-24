/* Shared by camera.c (RAW photo pipeline) and video.c (hardware ISP pipeline). */
#pragma once
#define _GNU_SOURCE
#include "camera.h"
#include "process.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <gio/gio.h>

typedef struct Video Video;
typedef struct {
	const char *sensor; const PppEngine *eng; gboolean front;
	int w, h, ox, oy;       /* RAW size, and the first red pixel of the developed area */
	guint32 mbus, fourcc; int vblank_min, margin;
	int vw, vh;             /* sensor mode for video */ int sw, sh; /* stabilisation canvas the ISP scales to */
	int focal, fnumber;     /* 1/100 mm, 1/10 */
} Model;
#define NBUF 24
#define HOLD 12                 /* finished frames kept for an instant shot */
#define BURST 8
#define SHORTS 3                /* frames of less light for burnt out places */
#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#define FOCUS_MIN 60
#define FOCUS_MAX 700
#define PD_STEP 62.f            /* lens steps per pixel of phase shift */
#define PD_GOOD .14f
#define PPP_DIGITAL(c) ((c)->m->front ? 512 : 1024)   /* the drivers' digital gain, 256 being one; see ppp_expose */
#define PPP_LEAST_GAIN(c) (256.f / PPP_DIGITAL(c))
/* read noise of a sample in 8-bit units, measured (tools/noise.c); with a fixed 1.5 noise passed for texture in the dark and the focus chased it */
#define NOISE_FLOOR(c, g) ((c)->m->front ? .3f + .015f * (g) * (g) : .04f + .105f * (g) * (g))

enum { SHIFTS = 25, PARTS = 16 };
typedef struct { float shift, error, sure, here; } Phase;   /* see phase_read */
typedef struct { guint8 *map; size_t len; int fd; float us, gain; int focus; guint seq; gboolean steady; float mean; } Buf;
#define PPP_PIXEL_FILTER (V4L2_CID_USER_BASE + 0x1f00)   /* front, only with the driver from driver/ */
#define NBLACK 6            /* frames without light that a long shot takes along */
#define NBLACK_FRONT 20     /* the front sensor finds its black level anew with every change of exposure, each time a little off: see dark_fix */
#define DEEP_BLACK 64       /* where dark_fix puts black: at the sensor's own 16 every twelfth sample of a dark frame hits zero */
#define DEEP_GAIN 7.95f     /* all of the analogue gain and none of the digital */
#define PATCHES (32 * 24)
typedef struct Shot { guint8 *f[32]; int n, target; gboolean dark, plain; gboolean fixed; /* exposure chosen for this burst */ gboolean deep; float push; int nblack; /* front, long shots: frames as the sensor gave them, brightened by push in dark_fix */ float us, gain; double rg, bg, ev, zoom; char *path; int orient; gboolean raw; PppDone done; gpointer data; gint64 t0; char *error; int used; double secs; const Model *m; int mb; int shorts, nshort; /* frames of less light wanted after the burst and taken so far: f[n] and on */ gboolean brief; /* they are being taken */ float sus, sgain; gboolean plan, tripod, face; /* time and gain are still to be chosen, for what: see long_plan */ gint parts; /* what is still to come before it can be developed */ float (*seen)[32 * 24][4]; /* patches of every frame, against the table's black level */ float bk[32 * 24][4]; int nbk, learn; guint16 *pat; int npat; /* sum of frames without light, see pattern_learn; learn: how many of them more than NBLACK */ float over[4]; /* the same of frames without light, see black_frame; astro: what they said */ struct Shot *next; struct Astro *astro; GAsyncQueue *q; gint64 limit; PppQuick quick; gpointer quick_data; gint64 when; /* date for the EXIF */ gboolean drafted; /* there is a draft at path */ PppDrafted tell; gpointer tell_data; } Shot;

/* what the viewfinder needs of the newest frame, under a lock of its own */
typedef struct { gboolean ok; int id; float gain, mean, level, white, rg, bg, step, px, py, sx, sy; } View;

gint64 ppp_stamp(const struct v4l2_buffer *b);
struct _PppCamera {
	float astro_m[9];        /* the colour matrix an astro shot was started with */
	View view; GMutex vlock; gint shown; double progress; char *said;
	const Model *m; int w, h; gboolean video, plain; /* the sensor's pixel filter is off */ Video *v; int pfd;
	int vfd, sfd, lfd, stride; double line_us; Buf b[NBUF]; int nb;
	GThread *thread; GMutex lock; gint quit;
	/* everything below is guarded by lock */
	int held[NBUF], nheld; int nfrozen; guint seq; char *failure;
	float us, gain, tus, tgain, tev; int settle;       /* exposure now, and frames until it is on the sensor */
	float mean, level;                            /* brightness of the newest frame, and its slow average */ float rg, bg, white;                          /* light estimate, 97th percentile for display */
	float roix, roiy; gboolean tapped; gint64 tap_until;
	PppFocus fstate; int fpos, fwait, fiter, foff; gint64 fstart; int ffrom, fmoves; PppFocus flast; float slope, plast; float lockx, locky; int lost; gint64 locked_at; /* where the picture was when focus was last sure, and frames of unknown movement since */ int poslast; int sweep; float swept[8]; int fsure, looks; /* where focus was last certain, frames without an answer */ Phase ph; float phases[2][PARTS][SHIFTS]; int phase_at[2]; /* the small window and the wide one, and where the lens was */
	Shot *want;                                   /* tripod burst being collected */ int wskip; float saved_us, saved_gain; float burnt; /* share of the picture that is burnt out */ int hold; /* frames of another exposure on the way: the viewfinder keeps its brightness */ int nudged; gint64 set_at, lens_at;
	guint16 prow[192], pcol[256], ppart[3][256], rpart[4][192]; struct Gyro *gyro; /* only from the button to the plan of a long shot */ gboolean pvalid; float speed, apart, partly; /* the same of what moves in it, and as the last frame had it */ int calm; float tmax; float px, py, sx, sy, step; /* path of the picture and its smoothed copy, sensor px */   /* hand movement, sensor px per ms */
	int rate;                                    /* experiment: frames a second from the fast mode of driver/imx258, 0 being the usual mode */
	double fps; gint64 last; int rot;            /* quarter turns of the picture: 1 portrait, 0 and 2 landscape */ double zoom, ev;
	int steadiness;
	PppQuick quick; gpointer quick_data; PppDrafted drafted; gpointer drafted_data;
	/* GL */
	float lookm[9]; gboolean looked; int drawn; gint64 drawn_at; guint hist[2], hfb[2], ntex, nfb, clean, dark; int hw, hh, hnow, hrot; float hzoom; guint tex[NBUF], prog, lens, tone, vao; EGLImage img[NBUF]; gboolean gl;
};


#define FAIL(...) do { g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), __VA_ARGS__); return FALSE; } while (0)
int ppp_set_ctrl(int fd, guint id, int v);
int ppp_get_ctrl(int fd, guint id);
gboolean ppp_setup(PppCamera *c, GError **error);
void ppp_expose(PppCamera *c, float us, float gain);
void ppp_program(PppCamera *c, float ev, float tmax, float *us, float *gain);
float ppp_slide(const guint16 *a, const guint16 *b, int n, int range, int *sure);
void ppp_lens(PppCamera *c, int pos);
guint ppp_program_gl(const char *vs, const char *fs, GError **error);
extern const char *PPP_VS;
/* video.c */
gboolean ppp_video_start(PppCamera *c, GError **error);
gpointer ppp_video_run(gpointer c);
gboolean ppp_video_render(PppCamera *c, int w, int h, GError **error);
void ppp_video_release_gl(PppCamera *c);
void ppp_video_free(PppCamera *c);
void ppp_video_focus(PppCamera *c);
