// SPDX-License-Identifier: BSD-2-Clause-Patent
#define main vtplay_main
#include "vtplay.c"
#undef main
#include "vtreal.h"
static struct clip the;
bool clip_load(const char *name,struct info *i) {if (!load(name,&the)) return false;*i=(struct info){the.name,the.codec,the.width,the.height,the.ten,the.units};return true;}
void clip_unit(uint32_t unit,const uint8_t **p,uint32_t *n) {*p=the.data+the.unit[unit].at;*n=the.unit[unit].bytes;}
bool clip_sync(uint32_t unit) {return is_sync(&the,unit);}
CMFormatDescriptionRef clip_format(void) {return format_of(&the);}
CMSampleBufferRef clip_sample(uint32_t unit,CMFormatDescriptionRef d) {return sample_of(&the,unit,d,unit,0);}
unsigned clip_parts(const uint8_t *p,size_t n,struct part *out,unsigned most) {return nals(p,n,(struct nal *)(void *)out,most);}
int clip_kind(const struct part *part) {const unsigned k=kind_of(&the,(const struct nal *)(const void *)part);return is_marker(&the,k) ? 1 : is_set(&the,k) ? 2 : 0;}
