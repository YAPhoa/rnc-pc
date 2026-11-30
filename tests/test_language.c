/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The game's language choice (src/runtime_language.c), in both known builds: the none/na allow mask
 * and the European edition's eu one take the languages this copy runs (rnc_languages), their id
 * bounds (0x15, 0x14) become 0x17 for ids past them, a chosen voice language fills the voice table
 * and the default voice, and nothing else changes; on other code, or with the game's language tables
 * not the ones the runner reasons with, nothing changes and the runner keeps to the North American
 * five (rnc_languages_limit). */
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_language.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdlib.h>

static unsigned languages=0x242042, limited;
static int voice;
unsigned rnc_languages(void) { return languages; }
int rnc_voice_language(void) { return voice; }
void rnc_languages_limit(unsigned mask) { languages&=mask; ++limited; }

/* Writes language site `i` of `b` at its address. */
static void place(unsigned char *image, int i, int b) {
    Pattern p;
    assert(parse(language_sites[i].at[b].pattern,&p));
    for (size_t k=0;k<p.length;++k) if (p.mask[k]) image[language_sites[i].at[b].at+k]=p.bytes[k];
}
static uint64_t image_size(int b) {
    uint64_t end=0;
    for (int i=0;i<LANGUAGE_SITES;++i) {
        Pattern p;
        assert(parse(language_sites[i].at[b].pattern,&p));
        if (language_sites[i].at[b].at+p.length>end) end=language_sites[i].at[b].at+p.length;
    }
    return end+16;
}

/* Whether `image` differs from `before` only inside the n spans {at, length}. */
static int only_changed(const unsigned char *image, const unsigned char *before, uint64_t size, int n,
                        const uint64_t spans[][2]) {
    for (uint64_t k=0;k<size;++k) {
        int inside=0;
        for (int i=0;i<n;++i) inside|=k>=spans[i][0] && k<spans[i][0]+spans[i][1];
        if (!inside && image[k]!=before[k]) return 0;
    }
    return 1;
}

static void test_build(int b) {
    const uint64_t size=image_size(b);
    unsigned char *image=calloc(1,size), *before=malloc(size);
    assert(image && before);
    for (int i=0;i<LANGUAGE_SITES;++i) place(image,i,b);
    use_build(b,1);
    const uint64_t imm=language_sites[0].at[b].at+6; /* after cmp, ja, mov's opcode */
    const uint64_t bound=language_sites[0].at[b].at+2; /* cmp ebx,imm8 */
    const uint64_t eu_imm=language_sites[4].at[b].at+6, eu_bound=language_sites[4].at[b].at+2;
    const uint64_t masks[][2]={{imm,4},{bound,1},{eu_imm,4},{eu_bound,1}};
    uint32_t v;
    memcpy(before,image,size);
    /* The European fourteen: the eu branch's own mask stays, the na one takes them; neither bound
     * moves (none is past 0x14). */
    languages=0x11f9fc; limited=0;
    assert(rnc_language_install(image,size)==0 && !limited);
    memcpy(&v,image+eu_imm,4);
    assert(v==0x11f9fc && image[eu_bound]==0x14);
    memcpy(&v,image+imm,4);
    assert(v==(0x242042u|0x11f9fc) && image[bound]==0x15);
    assert(only_changed(image,before,size,1,masks));
    memcpy(image,before,size);
    /* The North American five: the na mask stays; the eu one takes us, pt, br and la, and as la (21)
     * is past its 0x14, its bound becomes 0x17. */
    languages=0x242042; limited=0;
    assert(rnc_language_install(image,size)==0 && !limited);
    memcpy(&v,image+imm,4);
    assert(v==0x242042 && image[bound]==0x15);
    memcpy(&v,image+eu_imm,4);
    assert(v==(0x11f9fcu|0x242042) && image[eu_bound]==0x17);
    assert(only_changed(image,before,size,4,masks));
    memcpy(image,before,size);
    /* Japanese (9) and Korean (10) found: both masks take them, the bounds stay. */
    languages=1u<<9|1u<<10;
    assert(rnc_language_install(image,size)==0);
    memcpy(&v,image+imm,4);
    assert(v==(0x242042u|1u<<9|1u<<10) && image[bound]==0x15);
    memcpy(&v,image+eu_imm,4);
    assert(v==(0x11f9fcu|1u<<9|1u<<10) && image[eu_bound]==0x14);
    {
        const uint64_t imms[][2]={{imm,4},{eu_imm,4}};
        assert(only_changed(image,before,size,2,imms));
    }
    memcpy(image,before,size);
    /* Korean (10) and Traditional Chinese (23): the masks take them and both bounds are 0x17, the
     * game's own for its as/cn branches; nothing past the game's 23 ids. */
    languages=0x242042|1u<<10|1u<<23|1u<<24;
    assert(rnc_language_install(image,size)==0);
    memcpy(&v,image+imm,4);
    assert(v==(0x242042u|1u<<10|1u<<23) && image[bound]==0x17);
    memcpy(&v,image+eu_imm,4);
    assert(v==(0x11f9fcu|0x242042|1u<<10|1u<<23) && image[eu_bound]==0x17);
    assert(only_changed(image,before,size,4,masks));
    memcpy(image,before,size);
    /* French voices (6) chosen: every voice table entry and the default voice are 6; the rest stays. */
    languages=0; voice=6;
    assert(rnc_language_install(image,size)==0);
    const uint64_t table=language_sites[1].at[b].at, fallback=language_sites[3].at[b].at+6;
    for (int i=0;i<VOICE_ENTRIES;++i) { memcpy(&v,image+table+4*i,4); assert(v==6); }
    memcpy(&v,image+fallback,4);
    assert(v==6);
    {
        const uint64_t voices[][2]={{table,4*VOICE_ENTRIES},{fallback,4}};
        assert(only_changed(image,before,size,2,voices));
    }
    memcpy(image,before,size);
    voice=0;
    /* A voice table other than the runner's: nothing changes, the runner keeps the shipped five. */
    image[language_sites[1].at[b].at+4]=0x02; /* gb with its own voices */
    languages=0x242042|1u<<2; limited=0;
    assert(rnc_language_install(image,size)==-1 && limited==1 && languages==0x242042);
    image[language_sites[1].at[b].at+4]=0x01;
    assert(!memcmp(image,before,size));
    /* Other code at either mask: the same. */
    for (int site=0;site<=4;site+=4) {
        const uint64_t at=language_sites[site].at[b].at+2;
        image[at]=0x16;
        languages=0x242042|1u<<2; limited=0;
        assert(rnc_language_install(image,size)==-1 && limited==1 && languages==0x242042);
        image[at]=before[at];
        assert(!memcmp(image,before,size));
    }
    free(image);
    free(before);
}

int main(void) {
    test_build(RNC_BUILD_100);
    test_build(RNC_BUILD_109);
    puts("language: ok");
    return 0;
}
