// SPDX-License-Identifier: BSD-2-Clause-Patent
// What vtreal.cpp uses of vtplay.c: the same declarations, seen from C++ and from vtreal_clip.c.
#include <CoreMedia/CoreMedia.h>
#include <stdbool.h>
#include <stdint.h>
struct part {const uint8_t *p; size_t n;};
struct info {const char *name; uint32_t codec,width,height,ten,units;};
bool clip_load(const char *name,struct info *i);                                // one at a time
void clip_unit(uint32_t unit,const uint8_t **p,uint32_t *n);
bool clip_sync(uint32_t unit);
CMFormatDescriptionRef clip_format(void);
CMSampleBufferRef clip_sample(uint32_t unit,CMFormatDescriptionRef d);
unsigned clip_parts(const uint8_t *p,size_t n,struct part *out,unsigned most);
int clip_kind(const struct part *part);                                         // 1 a marker, 2 a parameter set, else 0
