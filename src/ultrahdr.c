#include "ultrahdr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint8_t *p; size_t n; } Out;
static void put(Out *o, const void *d, size_t n) { memcpy(o->p + o->n, d, n); o->n += n; }
static void u16(Out *o, unsigned v) { uint8_t b[2] = { v >> 8, v }; put(o, b, 2); }
static void u32(Out *o, uint32_t v) { uint8_t b[4] = { v >> 24, v >> 16, v >> 8, v }; put(o, b, 4); }
static void segment(Out *o, int marker, const char *name, size_t name_size, const void *d, size_t n) { uint8_t b[2] = { 0xff, marker }; put(o, b, 2); u16(o, 2 + name_size + n); put(o, name, name_size); put(o, d, n); }
#define XMP "http://ns.adobe.com/xap/1.0/"
#define ISO "urn:iso:std:iso:ts:21496:-1"
/* where new segments may go: behind the JFIF and EXIF ones that have to come first */
static size_t after_head(const uint8_t *j, size_t n) { size_t i = 2; while (i + 4 < n && j[i] == 0xff && (j[i + 1] == 0xe0 || j[i + 1] == 0xe1)) i += 2 + (j[i + 2] << 8 | j[i + 3]); return i; }

uint8_t *ultrahdr_join(const uint8_t *photo, size_t np, const uint8_t *map, size_t nm, float stops, size_t *size)
{
	if (np < 4 || nm < 4) return NULL; Out o = { malloc(np + nm + 8192), 0 }, m = { malloc(nm + 4096), 0 }; if (!o.p || !m.p) { free(o.p); free(m.p); return NULL; }
	char x[2048]; int k; const int S = lrintf(stops * 10000); /* whole numbers: %f writes a comma under a Russian locale, and readers want a point */
	/* ---- the map with its numbers: gain = stops * value, both offsets 1/64, full effect on a screen that has that much headroom */
	k = snprintf(x, sizeof x, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\" hdrgm:GainMapMin=\"0\" hdrgm:GainMapMax=\"%d.%04d\" hdrgm:Gamma=\"1\" hdrgm:OffsetSDR=\"0.015625\" hdrgm:OffsetHDR=\"0.015625\" hdrgm:HDRCapacityMin=\"0\" hdrgm:HDRCapacityMax=\"%d.%04d\" hdrgm:BaseRenditionIsHDR=\"False\"/></rdf:RDF></x:xmpmeta>", S / 10000, S % 10000, S / 10000, S % 10000);
	size_t h = after_head(map, nm); put(&m, map, h); segment(&m, 0xe1, XMP, sizeof XMP, x, k);
	{ uint8_t b[80]; Out i = { b, 0 }; u16(&i, 0); u16(&i, 0); b[i.n++] = 0x40; /* one channel, in the photo's own primaries */
	  u32(&i, 0); u32(&i, 1); u32(&i, S); u32(&i, 10000);                                   /* headroom of the photo and of the HDR rendition */
	  u32(&i, 0); u32(&i, 1); u32(&i, S); u32(&i, 10000); u32(&i, 1); u32(&i, 1); u32(&i, 1); u32(&i, 64); u32(&i, 1); u32(&i, 64); segment(&m, 0xe2, ISO, sizeof ISO, b, i.n); }
	put(&m, map + h, nm - h);
	/* ---- the photo: what follows it, twice, and the index of pictures */
	h = after_head(photo, np); put(&o, photo, h);
	k = snprintf(x, sizeof x, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\"><Container:Directory><rdf:Seq><rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li><rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" Item:Length=\"%zu\"/></rdf:li></rdf:Seq></Container:Directory></rdf:Description></rdf:RDF></x:xmpmeta>", m.n);
	segment(&o, 0xe1, XMP, sizeof XMP, x, k); segment(&o, 0xe2, ISO, sizeof ISO, "\0\0\0\0", 4);
	{ uint8_t b[96]; Out i = { b, 0 }; const size_t tiff = o.n + 8 /* marker, length, "MPF\0" */, all = 8 + 2 + 3 * 12 + 4 + 32, first = o.n + 8 + all + (np - h);
	  put(&i, "MM\0*", 4); u32(&i, 8); u16(&i, 3); u16(&i, 0xb000); u16(&i, 7); u32(&i, 4); put(&i, "0100", 4); u16(&i, 0xb001); u16(&i, 4); u32(&i, 1); u32(&i, 2); u16(&i, 0xb002); u16(&i, 7); u32(&i, 32); u32(&i, 8 + 2 + 36 + 4); u32(&i, 0);
	  u32(&i, 0x20030000); u32(&i, first); u32(&i, 0); u32(&i, 0); u32(&i, 0); u32(&i, m.n); u32(&i, first - tiff); u32(&i, 0); segment(&o, 0xe2, "MPF", 4, b, i.n); }
	put(&o, photo + h, np - h); put(&o, m.p, m.n); free(m.p); *size = o.n; return o.p;
}
