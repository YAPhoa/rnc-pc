/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 1.09's SSE4a INSERTQs (src/runtime_sse4a.c), with no game dump: each replacement gives the bits
 * its site goes on to use, as INSERTQ would (a model of it, and the instruction itself when this
 * CPU has SSE4a), on random values; the patch rewrites the five sites of 1.09 and nothing else,
 * none in 1.00, also when the build is only found by a search, and leaves a site whose code
 * differs as it is. */
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_sse4a.c"
#include "../src/runtime_sites.c"
#include <assert.h>
#include <cpuid.h>
#include <stdlib.h>

typedef struct { uint64_t lo, hi; } Xmm;

/* INSERTQ xmm, xmm, len, idx on the low qword (the high one is undefined after it). */
static uint64_t insertq_model(uint64_t dst, uint64_t src, unsigned len, unsigned idx) {
    const uint64_t field=len==64 ? ~0ull : (1ull<<len)-1, mask=field<<idx;
    return (dst&~mask)|((src<<idx)&mask);
}
static uint64_t next_random(uint64_t *s) { *s^=*s<<13; *s^=*s>>7; *s^=*s<<17; return *s; }
static int has_sse4a(void) {
    unsigned a,b,c,d;
    return __get_cpuid(0x80000001,&a,&b,&c,&d) && (c>>6&1);
}

/* The replacement bytes run on registers loaded from dst and src; the result is the dst register. */
#define RUN2(bytes, dreg, sreg)                                                                   \
    __asm__ volatile("movdqu %1, %%" dreg "\n\tmovdqu %2, %%" sreg "\n\t.byte " bytes "\n\t"      \
                     "movdqu %%" dreg ", %0" : "=m"(out) : "m"(dst), "m"(src) : dreg, sreg)
static Xmm blend_20(Xmm dst, Xmm src) { Xmm out; RUN2("0x66,0x0f,0x3a,0x0e,0xd0,0x07","xmm2","xmm0"); return out; }
static Xmm blend_23(Xmm dst, Xmm src) { Xmm out; RUN2("0x66,0x0f,0x3a,0x0e,0xd3,0x07","xmm2","xmm3"); return out; }
static Xmm blend_31(Xmm dst, Xmm src) { Xmm out; RUN2("0x66,0x0f,0x3a,0x0e,0xd9,0x07","xmm3","xmm1"); return out; }
static Xmm unpack_01(Xmm dst, Xmm src) { Xmm out; RUN2("0xc5,0xf9,0x61,0xc1,0x66,0x90","xmm0","xmm1"); return out; }
static Xmm insertq_23(Xmm dst, Xmm src) { Xmm out; RUN2("0xf2,0x0f,0x78,0xd3,0x30,0x00","xmm2","xmm3"); return out; }
static Xmm insertq_01(Xmm dst, Xmm src) { Xmm out; RUN2("0xf2,0x0f,0x78,0xc1,0x10,0x10","xmm0","xmm1"); return out; }

static void test_semantics(void) {
    /* The bytes the patch writes are the ones run here. */
    assert(!memcmp(replacements[0],(const unsigned char[]){0x66,0x0f,0x3a,0x0e,0xd0,0x07},6));
    assert(!memcmp(replacements[1],(const unsigned char[]){0x66,0x0f,0x3a,0x0e,0xd3,0x07},6));
    assert(!memcmp(replacements[2],(const unsigned char[]){0x66,0x0f,0x3a,0x0e,0xd9,0x07},6));
    assert(!memcmp(replacements[3],replacements[1],6));
    assert(!memcmp(replacements[4],(const unsigned char[]){0xc5,0xf9,0x61,0xc1,0x66,0x90},6));
    const int real=has_sse4a();
    uint64_t seed=0x726e632d73736534ull;
    for (int i=0;i<10000;++i) {
        const Xmm dst={next_random(&seed),next_random(&seed)}, src={next_random(&seed),next_random(&seed)};
        const uint64_t wide=insertq_model(dst.lo,src.lo,48,0), narrow=insertq_model(dst.lo,src.lo,16,16);
        /* skinning: the low qword (vpunpcklqdq reads it); pblendw keeps the high one */
        assert(blend_20(dst,src).lo==wide && blend_23(dst,src).lo==wide && blend_31(dst,src).lo==wide);
        assert(blend_23(dst,src).hi==dst.hi);
        /* 0x17f6455: the low dword (vmovd eax, xmm0) */
        assert((uint32_t)unpack_01(dst,src).lo==(uint32_t)narrow);
        if (real) {
            assert(insertq_23(dst,src).lo==wide);
            assert((uint32_t)insertq_01(dst,src).lo==(uint32_t)narrow && insertq_01(dst,src).lo==narrow);
        }
    }
    printf("sse4a: replacements match INSERTQ%s\n",real ? " (and the instruction on this CPU)" : " (model only: no SSE4a here)");
}

/* An image with each 1.09 site's pattern at its address; its size. */
static unsigned char *site_image(uint64_t *size, uint64_t shift) {
    uint64_t end=0;
    for (int i=0;i<INSERTQ_SITES;++i) {
        Pattern p;
        assert(parse(insertq_sites[i].at[RNC_BUILD_109].pattern,&p));
        if (insertq_sites[i].at[RNC_BUILD_109].at+p.length>end) end=insertq_sites[i].at[RNC_BUILD_109].at+p.length;
    }
    *size=end+shift+64;
    unsigned char *image=calloc(1,*size);
    assert(image);
    for (int i=0;i<INSERTQ_SITES;++i) {
        Pattern p;
        assert(parse(insertq_sites[i].at[RNC_BUILD_109].pattern,&p));
        memcpy(image+insertq_sites[i].at[RNC_BUILD_109].at+shift,p.bytes,p.length);
    }
    return image;
}

/* Whether image differs from before exactly in the six bytes of each site in `which` (a mask), with
 * that site's replacement, the sites shifted by `shift`. */
static int rewritten_exactly(const unsigned char *image, const unsigned char *before, uint64_t size, unsigned which,
                             uint64_t shift) {
    unsigned char *want=malloc(size);
    assert(want);
    memcpy(want,before,size);
    for (int i=0;i<INSERTQ_SITES;++i)
        if (which>>i&1) memcpy(want+insertq_sites[i].at[RNC_BUILD_109].at+shift,replacements[i],INSERTQ_SIZE);
    const int same=!memcmp(image,want,size);
    free(want);
    return same;
}

static void test_sites(void) {
    uint64_t size;
    for (int exact=1;exact>=0;--exact) {
        const uint64_t shift=exact ? 0 : 0x40; /* an unknown build: found by a search */
        unsigned char *image=site_image(&size,shift), *before=malloc(size);
        assert(before);
        memcpy(before,image,size);
        build=RNC_BUILD_109; build_exact=exact;
        assert(rnc_sse4a_install(image,size)==INSERTQ_SITES);
        assert(rewritten_exactly(image,before,size,0x1f,shift));
        /* a second run finds no INSERTQ left */
        assert(rnc_sse4a_install(image,size)==0 && rewritten_exactly(image,before,size,0x1f,shift));
        free(image); free(before);
    }
    /* 1.00 has no such sites: nothing changes. */
    unsigned char *image=site_image(&size,0), *before=malloc(size);
    assert(before);
    memcpy(before,image,size);
    build=RNC_BUILD_100; build_exact=1;
    assert(rnc_sse4a_install(image,size)==0 && !memcmp(image,before,size));
    /* Code that differs at a site (here the byte after mode 1's INSERTQ): that site is left alone. */
    image[insertq_sites[0].at[RNC_BUILD_109].at+6]^=0xff;
    memcpy(before,image,size);
    build=RNC_BUILD_109; build_exact=1;
    assert(rnc_sse4a_install(image,size)==INSERTQ_SITES-1);
    assert(rewritten_exactly(image,before,size,0x1e,0));
    free(image); free(before);
}

int main(void) {
    test_semantics();
    test_sites();
    puts("sse4a: ok");
    return 0;
}
