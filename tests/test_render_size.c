/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The output and render size patch (src/runtime_render_size.c), in both known builds: another
 * build's bytes, sizes outside 1920x1080 to 3840x2160, render sizes above the output and stubs out
 * of reach are left alone; otherwise only the render size (1.00: RenderBuffers' immediates; 1.09:
 * Init's fixed size, taken always), the display size and, above 1080p, the GPU heap's budget call
 * and its stub change (1.09: also its 4K switch, and a floor lowered by its own additions; 1.00:
 * also the movie draw's size loads, which call a stub scaling them by the viewport width / 1920).
 * Whenever a size changes, the glow's base size becomes 1920 wide (1.09: the set-up's compare and
 * halving rewritten; 1.00: BloomTarget::Init's loads call a stub). A site that does not match turns
 * off only what needs it. */
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_render_size.c"
#include "../src/runtime_aspect.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdlib.h>

static int neo_mode;
int runtime_kernel_neo_mode(void) { return neo_mode; }

/* Where each build keeps what the sites name: the budget lookup, "XMemGpu", 1.09's display bytes,
 * its cached Pro mode query and the pacer object. */
typedef struct { uint64_t lookup, name, display, neo, pacer; } BuildData;
static const BuildData data_of[RNC_BUILDS]={
    {0xe93530,0x2ef2f2c,0,0,0},
    {0xe63b40,0x2ba22ae,0x2ba21a0,0x1f83410,0x475bc08},
};

/* Where the 1.00 test image keeps the movie draw's display state (any place in the image). */
#define MOVIE_DISPLAY UINT64_C(0x100)
/* Where the test image keeps what the aspect sites name: the debug render struct (the aspect mode at
 * +0x10), the viewport ratio table, tanf, 1.09's 1/1920. */
#define ASPECT_STRUCT UINT64_C(0x1000)
#define ASPECT_RATIOS UINT64_C(0x2000)
#define ASPECT_TANF UINT64_C(0x3000)
#define ASPECT_SCALE UINT64_C(0x4000)

static uint32_t read_u32(const unsigned char *image, size_t at) { uint32_t v; memcpy(&v,image+at,4); return v; }
static uint64_t read_u64(const unsigned char *image, size_t at) { uint64_t v; memcpy(&v,image+at,8); return v; }
static int32_t read_i32(const unsigned char *at) { int32_t v; memcpy(&v,at,4); return v; }

/* Only the bytes in [skip[i], skip[i]+len[i]) may differ. */
static void only_changed(const unsigned char *image, const unsigned char *before, uint64_t size,
                         const uint64_t *skip, const unsigned *len, int n) {
    for (uint64_t i=0;i<size;++i) {
        int allowed=0;
        for (int k=0;k<n;++k) if (i>=skip[k] && i<skip[k]+len[k]) allowed=1;
        if (!allowed) assert(image[i]==before[i]);
    }
}

/* Writes the movie draw site's 1.00 pattern at `at`, ref0 aimed at MOVIE_DISPLAY; its match. */
static RncSiteMatch place_movie(unsigned char *image, uint64_t at) {
    Pattern p;
    assert(parse(movie_site.at[RNC_BUILD_100].pattern,&p) && p.marks==2 && p.ref[0].used);
    for (size_t i=0;i<p.length;++i) image[at+i]=p.mask[i] ? p.bytes[i] : 0;
    const int32_t rel=(int32_t)((int64_t)MOVIE_DISPLAY-(int64_t)(at+p.ref[0].at+4));
    memcpy(image+at+p.ref[0].at,&rel,4);
    RncSiteMatch m={.at=at,.marks=2,.mark={p.mark[0],p.mark[1]},.ref={MOVIE_DISPLAY}};
    return m;
}
/* The movie patch at `m`: call the stub, jmp to the store of h; the stub's code, the display state
 * it reads and its 1/1920. */
static void check_movie(const unsigned char *image, const unsigned char *stub, const RncSiteMatch *m) {
    const unsigned char *at=image+m->at+m->mark[0], *s=stub+MOVIE_STUB_AT;
    assert(at[0]==0xe8 && at+5+read_i32(at+1)==s);
    assert(at[5]==0xeb && at+7+(int8_t)at[6]==image+m->at+m->mark[1]);
    static const unsigned char code[MOVIE_STUB_CODE]={
        0x48,0x8d,0x05,0,0,0,0, 0xc5,0xf2,0x2a,0x48,0x10, 0xc5,0xf2,0x59,0x0d,0,0,0,0,
        0xc4,0xc1,0x72,0x59,0x44,0x24,0x08, 0xc5,0xfa,0x11,0x45,0xa8, 0xc4,0xc1,0x72,0x59,0x44,0x24,0x0c, 0xc3};
    assert(!memcmp(s,code,3) && !memcmp(s+7,code+7,9) && !memcmp(s+20,code+20,MOVIE_STUB_CODE-20));
    assert(s+7+read_i32(s+3)==image+m->ref[0]);
    assert(s+20+read_i32(s+16)==s+MOVIE_STUB_CODE);
    float scale; memcpy(&scale,s+MOVIE_STUB_CODE,4);
    assert(scale==1.0f/1920.0f && scale*2560.0f>1.3333f && scale*2560.0f<1.3334f);
}
static int movie_unpatched(const unsigned char *image, const unsigned char *before, const unsigned char *stub,
                           const RncSiteMatch *m) {
    for (int i=0;i<MOVIE_STUB_BYTES;++i) if (stub[MOVIE_STUB_AT+i]) return 0;
    Pattern p;
    assert(parse(movie_site.at[RNC_BUILD_100].pattern,&p));
    return !memcmp(image+m->at,before+m->at,p.length);
}

/* The glow patch at `m`. 1.09: width 1920 and h x 1920 / w in r15d / ebx, then a jmp past the
 * halving. 1.00: a call to the stub (and a 7-byte nop) in place of the two loads; the stub. */
static void check_glow(const unsigned char *image, const unsigned char *stub, const RncSiteMatch *m) {
    const unsigned char *at=image+m->at+m->mark[0];
    if (m->build==RNC_BUILD_109) {
        static const unsigned char code[22]={0x89,0xc1, 0x44,0x89,0xe0, 0x69,0xc0,0x80,0x07,0x00,0x00, 0x99, 0xf7,0xf9,
                                             0x89,0xc3, 0x41,0xbf,0x80,0x07,0x00,0x00};
        assert(!memcmp(at,code,sizeof(code)));
        assert(at[22]==0xeb && at+24+(int8_t)at[23]==image+m->at+m->mark[1]);
        return;
    }
    const unsigned char *s=stub+GLOW_STUB_AT;
    assert(at[0]==0xe8 && at+5+read_i32(at+1)==s);
    static const unsigned char nop7[7]={0x0f,0x1f,0x80,0x00,0x00,0x00,0x00};
    assert(!memcmp(at+5,nop7,7) && at+12==image+m->at+m->mark[1]);
    static const unsigned char code[GLOW_STUB_BYTES]={0x52, 0x8b,0x8e,0xf4,0x00,0x00,0x00, 0x8b,0x86,0xf8,0x00,0x00,0x00,
                                                     0x69,0xc0,0x80,0x07,0x00,0x00, 0x99, 0xf7,0xf9, 0x89,0xc6,
                                                     0xb9,0x80,0x07,0x00,0x00, 0x5a, 0xc3};
    assert(!memcmp(s,code,sizeof(code)));
    assert(GLOW_STUB_AT>=MOVIE_STUB_AT+MOVIE_STUB_BYTES); /* clear of the movie stub */
}
/* What the glow patch writes in the image (1.00: also its stub, outside the image). */
static unsigned glow_len(const RncSiteMatch *m) { return m->build==RNC_BUILD_109 ? 24 : 12; }
static int glow_unpatched(const unsigned char *image, const unsigned char *before, const unsigned char *stub,
                          const RncSiteMatch *m) {
    for (int i=0;i<GLOW_STUB_BYTES;++i) if (stub[GLOW_STUB_AT+i]) return 0;
    return !memcmp(image+m->at,before+m->at,m->mark[1]);
}

static int b; /* the build under test */
static RncSiteMatch at[SITE_COUNT], movie, glow;
static void game_code(unsigned char *image) {
    const BuildData *d=&data_of[b];
    const uint64_t heap[]={d->name,d->lookup}, display[]={d->display}, render[]={d->neo,d->pacer};
    place_site(image,RNC_SITE_RENDER_SIZE,b,render);
    place_site(image,RNC_SITE_DISPLAY,b,display);
    place_site(image,RNC_SITE_HEAP_BUDGET,b,heap);
    if (b==RNC_BUILD_109) {
        place_site(image,RNC_SITE_DISPLAY_RESOLUTION,b,NULL);
        memcpy(image+d->display,display_data,sizeof(display_data));
    } else {
        movie=place_movie(image,movie_site.at[RNC_BUILD_100].at);
    }
    place_site(image,RNC_SITE_GLOW_SIZE,b,NULL);
    const uint64_t aspect[]={ASPECT_STRUCT,ASPECT_RATIOS}, tanf[]={ASPECT_TANF}, scale[]={ASPECT_SCALE};
    const float ratios[4]={0.0f,4.0f/3.0f,16.0f/9.0f,2.4f};
    memcpy(image+ASPECT_RATIOS,ratios,sizeof(ratios));
    place_site(image,RNC_SITE_ASPECT_MODE,b,aspect);
    place_site(image,RNC_SITE_ASPECT_FIT,b,aspect);
    place_site(image,RNC_SITE_PERSPECTIVE,b,tanf);
    place_site(image,RNC_SITE_PERSPECTIVE_COPY,b,tanf);
    if (b==RNC_BUILD_109) place_site(image,RNC_SITE_MOVIE_SCALE,b,scale);
    for (int i=0;i<SITE_COUNT;++i) if (needed(i)) assert(site_found(image,UINT64_MAX>>1,i,&at[i],1));
    const char *why="";
    assert(!rnc_site_match(image,UINT64_MAX>>1,b,1,&rnc_site_table()[RNC_SITE_GLOW_SIZE],&glow,&why));
    assert(glow.marks==2 && glow.mark[1]-glow.mark[0]==(b==RNC_BUILD_109 ? 45u : 12u));
}
/* Where the patch writes the render width (and the height 4 bytes on, 1.09: one 8-byte size). */
static uint64_t render_w(void) { return at[SITE_RENDER].at+at[SITE_RENDER].mark[b==RNC_BUILD_109 ? 1 : 0]; }
static uint64_t render_h(void) { return b==RNC_BUILD_109 ? render_w()+4 : at[SITE_RENDER].at+at[SITE_RENDER].mark[1]; }
static uint64_t display_at(void) {
    return b==RNC_BUILD_109 ? data_of[b].display+0x10 : at[SITE_DISPLAY].at+at[SITE_DISPLAY].mark[0];
}
static uint64_t heap_call(void) { return at[SITE_HEAP].at+at[SITE_HEAP].mark[0]; }

/* The stub: call the budget lookup, then at least `floor` (cmp eax; jae; mov eax; ret). */
static void check_stub(const unsigned char *image, const unsigned char *stub, uint32_t floor) {
    assert(stub[0]==0xe8 && stub+5+read_i32(stub+1)==image+data_of[b].lookup);
    assert(stub[5]==0x3d && read_u32(stub,6)==floor);
    assert(stub[10]==0x73 && stub[11]==0x05);
    assert(stub[12]==0xb8 && read_u32(stub,13)==floor && stub[17]==0xc3);
    assert(image[heap_call()]==0xe8 && image+heap_call()+5+read_i32(image+heap_call()+1)==stub);
}
static void check_render(const unsigned char *image, uint32_t w, uint32_t h) {
    assert(read_u32(image,render_w())==w && read_u32(image,render_h())==h);
    if (b==RNC_BUILD_109) { /* mov eax,1 where the Pro mode query was called */
        const unsigned char *call=image+at[SITE_RENDER].at+at[SITE_RENDER].mark[0];
        assert(call[0]==0xb8 && read_u32(call,1)==1);
    }
}
/* What the render patch writes: 1.00 the two immediates, 1.09 the call and the 8-byte size. */
static int render_skips(uint64_t *skip, unsigned *len) {
    if (b==RNC_BUILD_109) {
        skip[0]=at[SITE_RENDER].at+at[SITE_RENDER].mark[0]; len[0]=5; skip[1]=render_w(); len[1]=8;
    } else {
        skip[0]=render_w(); len[0]=4; skip[1]=render_h(); len[1]=4;
    }
    return 2;
}

/* A display that is not 16:9 (runtime_aspect.c): the aspect mode's default becomes 0, both
 * SetPerspectives call their Hor+ stub when it is wider (tanf, the aspect mode and the aspect's slot
 * aimed), and the movie draw fits videos into a 16:9 box (1.00: the size loads call movie100, aimed
 * at the display state; 1.09: the scale step calls movie109). */
static RncSiteMatch aspect_site(const unsigned char *image, uint64_t size, int site) {
    RncSiteMatch m;
    const char *why="";
    assert(!rnc_site_match(image,size,b,1,&rnc_site_table()[site],&m,&why));
    return m;
}
static const unsigned char *target(const unsigned char *field, unsigned tail) { return field+4+tail+read_i32(field); }
static void check_aspect(const unsigned char *image, const unsigned char *before, uint64_t size,
                         const unsigned char *stub, int wide, int scene, int fitted) {
    const unsigned char *s=stub+ASPECT_STUB_AT;
    const RncSiteMatch mode=aspect_site(before,size,RNC_SITE_ASPECT_MODE);
    assert(read_u32(image,mode.at+mode.mark[0])==(scene ? 0u : 2u));
    for (int i=0;i<2;++i) {
        const RncSiteMatch v=aspect_site(before,size,i ? RNC_SITE_PERSPECTIVE_COPY : RNC_SITE_PERSPECTIVE);
        const unsigned char *call=image+v.at+v.mark[0], *h=s+(i ? HOR1 : HOR0);
        if (!(wide && scene)) { assert(!memcmp(call,before+v.at+v.mark[0],4)); continue; }
        assert(target(call,0)==h);
        assert(!memcmp(h,block+(i ? HOR1 : HOR0),HOR_TANF) && target(h+HOR_TANF,0)==image+ASPECT_TANF);
        assert(target(h+HOR_MODE,1)==image+ASPECT_STRUCT+0x10 && (int32_t)read_u32(h,HOR_ASPECT)==aspect_slot[b][i]);
        assert(!memcmp(h+HOR_ASPECT+4,block+(i ? HOR1 : HOR0)+HOR_ASPECT+4,0x33-HOR_ASPECT-4));
    }
    if (!fitted) { /* 16:9: no stub, the movie draw as before (1.00: the 1/1920 scale stub) */
        for (int i=0;i<RNC_ASPECT_STUB_BYTES;++i) assert(s[i]==0);
        if (b==RNC_BUILD_109) {
            const RncSiteMatch m=aspect_site(before,size,RNC_SITE_MOVIE_SCALE);
            assert(!memcmp(image+m.at,before+m.at,m.mark[1]));
        } else {
            check_movie(image,stub,&movie);
        }
        return;
    }
    if (b==RNC_BUILD_109) {
        const RncSiteMatch m=aspect_site(before,size,RNC_SITE_MOVIE_SCALE);
        const unsigned char *at=image+m.at+m.mark[0];
        assert(at[0]==0xe8 && target(at+1,0)==s+MOVIE109);
        assert(at[5]==0xeb && at+7+(int8_t)at[6]==image+m.at+m.mark[1]);
    } else {
        const unsigned char *at=image+movie.at+movie.mark[0];
        assert(at[0]==0xe8 && target(at+1,0)==s+MOVIE100 && target(s+MOVIE100_DISPLAY,0)==image+MOVIE_DISPLAY);
        assert(at[5]==0xeb && at+7+(int8_t)at[6]==image+movie.at+movie.mark[1]);
    }
    assert(!memcmp(s+MOVIE100+7,block+MOVIE100+7,sizeof(block)-MOVIE100-7)); /* the movie stubs, fit, constants */
}
/* What the aspect patches may write in the image, after the 1440p list's own (`n` entries). */
static int aspect_skips(const unsigned char *before, uint64_t size, uint64_t *skip, unsigned *len, int n, int wide) {
    const RncSiteMatch mode=aspect_site(before,size,RNC_SITE_ASPECT_MODE);
    skip[n]=mode.at+mode.mark[0]; len[n++]=4;
    for (int i=0;wide && i<2;++i) {
        const RncSiteMatch v=aspect_site(before,size,i ? RNC_SITE_PERSPECTIVE_COPY : RNC_SITE_PERSPECTIVE);
        skip[n]=v.at+v.mark[0]; len[n++]=4;
    }
    if (b==RNC_BUILD_109) {
        const RncSiteMatch m=aspect_site(before,size,RNC_SITE_MOVIE_SCALE);
        skip[n]=m.at+m.mark[0]; len[n++]=7;
    }
    return n;
}
static void test_aspect(unsigned char *image, const unsigned char *before, uint64_t size, unsigned char *stub) {
    static const int shapes[][3]={{2560,1080,1},{3440,1440,1},{5120,1440,1},{3840,1080,1},{1920,1200,0},{2560,1600,0}};
    for (size_t k=0;k<sizeof(shapes)/sizeof(*shapes);++k) {
        const int w=shapes[k][0], h=shapes[k][1], wide=shapes[k][2];
        memcpy(image,before,size);
        memset(stub,0,4096);
        assert(rnc_output_install(image,size,w,h,w,h,stub,4096)==0);
        assert(read_u64(image,display_at())==(((uint64_t)h<<32)|(uint32_t)w));
        check_render(image,w,h);
        check_aspect(image,before,size,stub,wide,1,1);
        uint64_t skip[16]; unsigned len[16];
        int n=render_skips(skip,len);
        skip[n]=display_at(); len[n++]=8;
        skip[n]=heap_call()+1; len[n++]=4;
        if (b==RNC_BUILD_109) { skip[n]=at[SITE_RESOLUTION].at+at[SITE_RESOLUTION].mark[0]; len[n++]=1; }
        else { skip[n]=movie.at+movie.mark[0]; len[n++]=7; }
        skip[n]=glow.at+glow.mark[0]; len[n++]=glow_len(&glow);
        n=aspect_skips(before,size,skip,len,n,wide);
        only_changed(image,before,size,skip,len,n);
        for (int i=0;i<MOVIE_STUB_BYTES;++i) assert(stub[MOVIE_STUB_AT+i]==0); /* the 16:9 movie scale stub is not used */
    }
    /* An upscaler's render size at 21:9: the same, the render size its own. */
    memcpy(image,before,size);
    memset(stub,0,4096);
    assert(rnc_output_install(image,size,3440,1440,2296,960,stub,4096)==0);
    check_render(image,2296,960);
    check_aspect(image,before,size,stub,1,1,1);
    /* 16:9 above 1080p: nothing of it (the 1440p test's only_changed holds with the aspect sites placed). */
    memcpy(image,before,size);
    memset(stub,0,4096);
    assert(rnc_output_install(image,size,3200,1800,3200,1800,stub,4096)==0);
    check_aspect(image,before,size,stub,0,0,0);
    /* Out of range: wider than 5120, more pixels than 4K, taller than 2160. */
    memcpy(image,before,size);
    assert(rnc_output_install(image,size,5124,1440,5124,1440,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,5120,2160,5120,2160,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,2560,2400,2560,2400,stub,4096)==-1 && !memcmp(before,image,size));
    /* A SetPerspective that differs: the game keeps its 16:9 picture (mode 2, no Hor+); videos still fit. */
    {
        const RncSiteMatch v=aspect_site(before,size,RNC_SITE_PERSPECTIVE_COPY);
        memcpy(image,before,size);
        memset(stub,0,4096);
        image[v.at+3]^=0xff;
        assert(rnc_output_install(image,size,2560,1080,2560,1080,stub,4096)==0);
        image[v.at+3]^=0xff;
        check_aspect(image,before,size,stub,1,0,1);
    }
    /* Another ratio table: the same. */
    {
        memcpy(image,before,size);
        memset(stub,0,4096);
        const float other=2.35f;
        memcpy(image+ASPECT_RATIOS+12,&other,4);
        assert(rnc_output_install(image,size,2560,1080,2560,1080,stub,4096)==0);
        memcpy(image+ASPECT_RATIOS+12,before+ASPECT_RATIOS+12,4);
        check_aspect(image,before,size,stub,1,0,1);
    }
    /* Another build of the same version (sites searched): found once each, patched alike. */
    memcpy(image,before,size);
    memset(stub,0,4096);
    use_build(b,0);
    assert(rnc_output_install(image,size,2560,1080,2560,1080,stub,4096)==0);
    use_build(b,1);
    check_aspect(image,before,size,stub,1,1,1);
    /* No room for the stubs: the picture stays 16:9; the output still changes. */
    memcpy(image,before,size);
    memset(stub,0,4096);
    assert(rnc_output_install(image,size,2560,1080,2560,1080,stub,ASPECT_STUB_AT+RNC_ASPECT_STUB_BYTES-1)==0);
    {
        const RncSiteMatch mode=aspect_site(before,size,RNC_SITE_ASPECT_MODE);
        assert(read_u32(image,mode.at+mode.mark[0])==2);
        for (int i=0;i<RNC_ASPECT_STUB_BYTES-1;++i) assert(stub[ASPECT_STUB_AT+i]==0);
    }
}

static void test_build(int build_index) {
    b=build_index;
    use_build(b,1);
    neo_mode=0;
    uint64_t size=site_image_size(b)+0x100;
    if (data_of[b].display+0x100>size) size=data_of[b].display+0x100;
    unsigned char *image=calloc(1,size+4096), *before=malloc(size), *stub=image+size;
    assert(image && before);
    assert(HEAP_BYTES%(2u<<20)==0 && HEAP_BYTES<UINT32_C(0x80000000));

    /* Another build: nothing changes. */
    assert(!rnc_output_supported(image,size));
    assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==-1);
    assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==-1);
    game_code(image);
    assert(rnc_output_supported(image,size));
    use_build(!b,1);
    assert(!rnc_output_supported(image,size));
    use_build(b,1);
    assert(!rnc_output_supported(image,heap_call()+2)); /* not read past the end */
    memcpy(before,image,size);

    /* Out of range: nothing changes. */
    assert(rnc_output_install(image,size,3844,2160,1920,1080,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,1600,900,1600,900,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,2562,1440,1920,1080,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,1920,1080,32,720,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,1920,1080,2560,1440,stub,4096)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,2560,1440,3840,2160,stub,4096)==-1 && !memcmp(before,image,size));
    /* Above 1080p without room for the stub, or out of rel32 reach: nothing changes. */
    assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,17)==-1 && !memcmp(before,image,size));
    assert(rnc_output_install(image,size,2560,1440,2560,1440,NULL,4096)==-1 && !memcmp(before,image,size));
    unsigned char *far=(unsigned char *)((uintptr_t)image+(UINT64_C(1)<<33)); /* never written */
    assert(rnc_output_install(image,size,2560,1440,2560,1440,far,4096)==-1 && !memcmp(before,image,size));

    /* The game's own sizes: nothing to do. */
    assert(rnc_output_install(image,size,1920,1080,1920,1080,stub,4096)==0 && !memcmp(before,image,size));
    assert(rnc_output_heap_growth()==0);

    /* 1080p with an upscaler: the render size and the glow, no heap stub (1.00: the glow's). */
    uint64_t skip[8]; unsigned len[8];
    assert(rnc_output_install(image,size,1920,1080,1128,632,stub,4096)==0);
    check_render(image,1128,632);
    check_glow(image,stub,&glow);
    {
        int n=render_skips(skip,len);
        skip[n]=glow.at+glow.mark[0]; len[n++]=glow_len(&glow);
        only_changed(image,before,size,skip,len,n);
    }
    assert(stub[0]==0 && rnc_output_heap_growth()==0);
    memset(stub,0,4096);
    /* Patched once, the bytes are no longer the original: a second install is refused. */
    assert(rnc_output_install(image,size,1920,1080,960,540,stub,4096)==-1 && read_u32(image,render_w())==1128);
    assert(!rnc_output_supported(image,size));

    /* Only the render size site matches: the render size still works, display sizes do not. */
    memcpy(image,before,size);
    image[heap_call()-1]^=0xff;
    assert(!rnc_output_supported(image,size));
    assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==-1 && !memcmp(image+render_w(),before+render_w(),4));
    assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==0);
    check_render(image,1280,720);
    memcpy(image,before,size);
    image[at[SITE_DISPLAY].at+0x20]^=0xff;
    assert(rnc_output_install(image,size,3840,2160,3840,2160,stub,4096)==-1 && !memcmp(image+render_w(),before+render_w(),4));
    image[at[SITE_RENDER].at]^=0xff; /* and without it, nothing */
    assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==-1 && !memcmp(image+render_w(),before+render_w(),4));
    assert(stub[0]==0);
    if (b==RNC_BUILD_109) {
        /* 1.09: display bytes that are not the expected ones, or no 4K switch: no display size. */
        memcpy(image,before,size);
        image[data_of[b].display+0x11]^=0xff;
        assert(!rnc_output_supported(image,size) && rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==-1);
        memcpy(image,before,size);
        image[at[SITE_RESOLUTION].at+at[SITE_RESOLUTION].mark[0]]=0x73;
        assert(!rnc_output_supported(image,size) && rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==-1);
    }

    /* 1440p native: display 2560x1440, the game renders at it, the heap grows. */
    const uint32_t floor=b==RNC_BUILD_109 ? HEAP_BYTES-HEAP_PATCH_BYTES : HEAP_BYTES;
    memcpy(image,before,size);
    assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==0);
    assert(read_u64(image,display_at())==((UINT64_C(1440)<<32)|2560));
    check_render(image,2560,1440);
    check_stub(image,stub,floor);
    assert(rnc_output_heap_growth()==HEAP_BYTES-HEAP_BOOT_BYTES);
    {
        int n=render_skips(skip,len);
        skip[n]=display_at(); len[n++]=8;
        skip[n]=heap_call()+1; len[n++]=4;
        if (b==RNC_BUILD_109) { skip[n]=at[SITE_RESOLUTION].at+at[SITE_RESOLUTION].mark[0]; len[n++]=1; }
        else { skip[n]=movie.at+movie.mark[0]; len[n++]=7; }
        skip[n]=glow.at+glow.mark[0]; len[n++]=glow_len(&glow);
        only_changed(image,before,size,skip,len,n);
        check_glow(image,stub,&glow);
        if (b==RNC_BUILD_109) assert(image[at[SITE_RESOLUTION].at+at[SITE_RESOLUTION].mark[0]]==0xeb);
        /* Videos: 1.00 scales them through the stub; 1.09 does it itself, so nothing is written. */
        if (b==RNC_BUILD_100) check_movie(image,stub,&movie);
        else for (int i=0;i<MOVIE_STUB_BYTES;++i) assert(stub[MOVIE_STUB_AT+i]==0);
    }

    if (b==RNC_BUILD_100) {
        /* 1080p (an upscaler's render size only): videos keep their size, no stub. */
        memcpy(image,before,size);
        memset(stub,0,4096);
        assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==0 && movie_unpatched(image,before,stub,&movie));
        /* Movie draw bytes that differ: the output still changes, the videos do not. */
        memcpy(image,before,size);
        memset(stub,0,4096);
        image[movie.at+0x30]^=0xff;
        assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==0);
        assert(read_u64(image,display_at())==((UINT64_C(1440)<<32)|2560));
        image[movie.at+0x30]^=0xff;
        assert(movie_unpatched(image,before,stub,&movie));
        /* Room for the heap stub only: the output changes, the videos do not. */
        memcpy(image,before,size);
        memset(stub,0,4096);
        assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,MOVIE_STUB_AT+MOVIE_STUB_BYTES-1)==0);
        check_stub(image,stub,floor);
        assert(movie_unpatched(image,before,stub,&movie) && glow_unpatched(image,before,stub,&glow));
        /* Room for the movie's but not the glow's: the glow keeps the game's size. */
        memcpy(image,before,size);
        memset(stub,0,4096);
        assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,GLOW_STUB_AT+GLOW_STUB_BYTES-1)==0);
        check_movie(image,stub,&movie);
        assert(glow_unpatched(image,before,stub,&glow));
        /* Another 1.0x build (handled as 1.00, sites searched): the movie draw is found where it is. */
        memcpy(image,before,size);
        memset(stub,0,4096);
        uint64_t moved=movie.at+0x100;
        memset(image+movie.at,0,0x60);
        RncSiteMatch elsewhere=place_movie(image,moved);
        use_build(b,0);
        assert(rnc_output_install(image,size,3840,2160,2560,1440,stub,4096)==0);
        check_movie(image,stub,&elsewhere);
        use_build(b,1);
        memcpy(image,before,size);
        memset(stub,0,4096);
    }

    /* Glow code that differs: the sizes still change, the glow keeps the game's size. */
    memcpy(image,before,size);
    memset(stub,0,4096);
    image[glow.at+glow.mark[0]+2]^=0xff;
    assert(rnc_output_install(image,size,2560,1440,2560,1440,stub,4096)==0);
    check_render(image,2560,1440);
    image[glow.at+glow.mark[0]+2]^=0xff;
    assert(glow_unpatched(image,before,stub,&glow));
    /* Another build of the same version (sites searched): the glow is found where it is. */
    memcpy(image,before,size);
    memset(stub,0,4096);
    {
        uint64_t moved=glow.at+0x100;
        memset(image+glow.at,0,glow.mark[1]+8);
        place_site_at(image,RNC_SITE_GLOW_SIZE,b,moved,NULL);
        use_build(b,0);
        RncSiteMatch elsewhere;
        const char *why="";
        assert(!rnc_site_match(image,size,b,0,&rnc_site_table()[RNC_SITE_GLOW_SIZE],&elsewhere,&why) && elsewhere.at==moved);
        assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==0);
        check_glow(image,stub,&elsewhere);
        use_build(b,1);
    }

    /* 4K output, 2560x1440 render (DLSS/FSR quality). */
    memcpy(image,before,size);
    memset(stub,0,4096);
    assert(rnc_output_install(image,size,3840,2160,2560,1440,stub,4096)==0);
    assert(read_u64(image,display_at())==((UINT64_C(2160)<<32)|3840));
    check_render(image,2560,1440);
    check_stub(image,stub,floor);
    check_glow(image,stub,&glow);

    /* 4K native (DLAA, FSR native AA). */
    memcpy(image,before,size);
    assert(rnc_output_install(image,size,3840,2160,3840,2160,stub,4096)==0);
    assert(read_u64(image,display_at())==((UINT64_C(2160)<<32)|3840));
    check_render(image,3840,2160);
    check_stub(image,stub,floor);

    /* Pro mode (render_resolution=4k): 1.09 grows its own heap by 640 MiB and renders 2560x1440 at
     * 1080p, which it keeps; a set size replaces it, and above 1080p the floor leaves room for its
     * additions. */
    neo_mode=1;
    memcpy(image,before,size);
    assert(rnc_output_install(image,size,1920,1080,1920,1080,stub,4096)==0);
    if (b==RNC_BUILD_109) {
        assert(rnc_output_heap_growth()==HEAP_PATCH_BYTES+HEAP_NEO_BYTES && !memcmp(before,image,size));
        assert(rnc_output_install(image,size,1920,1080,1280,720,stub,4096)==0);
        check_render(image,1280,720);
        memcpy(image,before,size);
        assert(rnc_output_install(image,size,3840,2160,3840,2160,stub,4096)==0);
        check_stub(image,stub,HEAP_BYTES-HEAP_PATCH_BYTES-HEAP_NEO_BYTES);
    } else {
        assert(rnc_output_heap_growth()==0 && !memcmp(before,image,size));
    }
    neo_mode=0;

    test_aspect(image,before,size,stub);

    free(image);
    free(before);
}

int main(void) {
    test_build(RNC_BUILD_100);
    test_build(RNC_BUILD_109);
    puts("render size: ok");
    return 0;
}
