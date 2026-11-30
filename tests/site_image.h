/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test images for the site table (src/runtime_sites.c, included by the test): a site's pattern as
 * it stands in one build, written at that build's address with its wildcards untouched and its rel32s
 * aimed at the targets given. Needs no game dump. */
#ifndef RNC_SITE_IMAGE_H
#define RNC_SITE_IMAGE_H
#include <assert.h>
#include <string.h>

/* The highest end of any site in `build`, plus room for the data its rel32s name. */
static inline uint64_t site_image_size(int build_index) {
    uint64_t end=0;
    for (int i=0;i<RNC_SITES;++i) {
        Pattern p;
        const RncSiteAt *v=&sites[i].at[build_index];
        if (v->pattern && parse(v->pattern,&p) && v->at+p.length>end) end=v->at+p.length;
    }
    return end;
}
/* Writes site `index` of `build` into `image` at `at` (its address when 0), ref N aimed at
 * targets[N], its wildcards left as they are (sites that overlap, as in the game, keep each other's
 * bytes); returns where it went. */
static inline uint64_t place_site_at(unsigned char *image, int index, int build_index, uint64_t at, const uint64_t *targets) {
    Pattern p;
    const RncSiteAt *v=&sites[index].at[build_index];
    assert(v->pattern && parse(v->pattern,&p));
    if (!at) at=v->at;
    for (size_t i=0;i<p.length;++i) if (p.mask[i]) image[at+i]=p.bytes[i];
    for (int k=0;k<4;++k) {
        if (!p.ref[k].used) continue;
        assert(targets);
        const int64_t d=(int64_t)targets[k]-(int64_t)(at+p.ref[k].at+4+p.ref[k].tail);
        const int32_t rel=(int32_t)d;
        assert(rel==d);
        memcpy(image+at+p.ref[k].at,&rel,4);
    }
    return at;
}
static inline uint64_t place_site(unsigned char *image, int index, int build_index, const uint64_t *targets) {
    return place_site_at(image,index,build_index,0,targets);
}
/* The game is `build` (exactly, or by its APP_VER). */
static inline void use_build(int build_index, int exact) { build=build_index; build_exact=exact; }
#endif
