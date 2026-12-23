/* PinePhone Pro rear camera: full RAW stream, zero-copy preview, phase autofocus,
 * and bursts taken from frames that are already in memory. */
#pragma once
#include <glib.h>
typedef struct _PppCamera PppCamera;
typedef enum { PPP_FOCUS_IDLE, PPP_FOCUS_SEEKING, PPP_FOCUS_LOCKED, PPP_FOCUS_FAILED } PppFocus;
typedef enum { PPP_MODE_PHOTO, PPP_MODE_NIGHT, PPP_MODE_TRIPOD, PPP_MODE_ASTRO } PppMode;
typedef void (*PppDone)(const char *path, const char *error, double seconds, int used, gpointer data);

/* small RGB picture right after the shutter, long before the photo is ready */
typedef void (*PppQuick)(GBytes *rgb, int w, int h, int orientation, gpointer data);
/* A little later a draft of the photo lies at its final path, for the gallery; the finished photo replaces it. Until then this stands
 * in its EXIF ImageDescription. If the finished one fails the draft stays, without the mark; deleted by the user, nothing comes after it. */
#define PPP_DRAFT "Camera-PPP: draft"
/* called once the frames are all taken too: whoever opens the draft hides the camera, and that breaks a burst off */
typedef void (*PppDrafted)(const char *path, gpointer data);

PppCamera *ppp_camera_new(gboolean front, gboolean video, GError **error);
void ppp_camera_set_quick(PppCamera *c, PppQuick fn, gpointer data);
void ppp_camera_set_drafted(PppCamera *c, PppDrafted fn, gpointer data);
void ppp_camera_free(PppCamera *c);
guint ppp_camera_get_sequence(PppCamera *c);          /* grows with every frame */
char *ppp_camera_get_failure(PppCamera *c);           /* NULL while the stream is healthy */
gboolean ppp_camera_render(PppCamera *c, int w, int h, GError **error);   /* inside a current GLES context */
void ppp_camera_release_gl(PppCamera *c);
void ppp_camera_focus_at(PppCamera *c, double x, double y);               /* 0..1 in the preview */
void ppp_camera_set_rotation(PppCamera *c, int quarter_turns);            /* 1 portrait, 0 or 2 landscape */
void ppp_camera_move_lens(PppCamera *c, int position);
PppFocus ppp_camera_get_focus(PppCamera *c);
void ppp_camera_set_zoom(PppCamera *c, double zoom);                      /* 1..8, centre crop */
void ppp_camera_set_brightness(PppCamera *c, double stops);
double ppp_camera_get_progress(PppCamera *c);                             /* 0..1 while a night or tripod burst is exposed, else -1 */
char *ppp_camera_describe(PppCamera *c);
/* orientation: EXIF value. Photo uses frames already in memory; night and tripod expose new ones. */
void ppp_camera_shoot(PppCamera *c, const char *path, int orientation, PppMode mode, gboolean keep_raw, PppDone done, gpointer data);
/* Lens covered: 16 dark frames at full gain, whatever shines is a defect. path in done: summary text. */
void ppp_camera_calibrate(PppCamera *c, PppDone done, gpointer data);
void ppp_camera_learn_pattern(PppCamera *c, PppDone done, gpointer data);  /* front: 240 frames without light for the pattern of the sensor; the lens need not be covered, the list of defects stays */
int ppp_get_pending(void);                            /* photos being developed; they survive ppp_camera_free */
gboolean ppp_camera_record(PppCamera *c, const char *path, int orientation, GError **error);   /* video mode only */
void ppp_camera_stop_recording(PppCamera *c, PppDone done, gpointer data);
void ppp_camera_set_steadiness(PppCamera *c, int level);   /* video: 0 off, 1 standard, 2 strong; not while recording */
void ppp_camera_sum(PppCamera *c, const char *path, int n, int flat, int pedestal, int noflt, int dpf);
gboolean ppp_camera_dump(PppCamera *c, const char *path, int n);          /* experiment: raw NV12 frames of the video pipeline */
double ppp_camera_get_recorded(PppCamera *c);          /* seconds, or -1 */
const char *ppp_camera_get_trouble(PppCamera *c);      /* why the film has to be stopped now, or NULL */
