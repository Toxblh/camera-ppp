#pragma once
#include <glib.h>
/* The gyroscope while the camera is in use: how far the phone has turned, at any moment of the last seconds */
typedef struct Gyro Gyro;
Gyro *gyro_open(void);                 /* NULL without the sensor or the right to it (data/96-camera-ppp-gyro.rules) */
void gyro_close(Gyro *g);
/* angle in radians round the sensor's axes since the start, at the time t (boottime, ns); FALSE when t is not covered */
gboolean gyro_angle(Gyro *g, gint64 t, float a[3]);
