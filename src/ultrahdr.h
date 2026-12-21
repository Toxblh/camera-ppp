/* A JPEG that also carries its HDR rendition: "Ultra HDR" (Android, XMP) and ISO 21496-1 (Apple, Chrome) in one file. Programs
 * that know neither show the ordinary photo. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* photo: a complete JPEG, with its EXIF. map: gray JPEG of the gain map, 0..255 for 0..stops. Returns a malloc'ed file. */
uint8_t *ultrahdr_join(const uint8_t *photo, size_t photo_size, const uint8_t *map, size_t map_size, float stops, size_t *size);
#ifdef __cplusplus
}
#endif
