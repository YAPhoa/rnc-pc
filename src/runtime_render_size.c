/* Ratchet & Clank's output and render sizes (settings.ini output_resolution, upscaler,
 * upscale_quality).
 *
 * The renderer's init parameters (constructor 0x17884e0, from engine init 0x1870e8e) hold two
 * descriptors the game fills with 1920x1080:
 * - RenderBuffers (+0x30, default constructor 0x177ca90: width/height immediates, +0xa = round to
 *   4). Renderer init 0x1788710 hands it to RenderBuffers::Init 0x177cac0, which sizes every
 *   render-size target (G-buffer, HDR scene, velocity, tone map, SMAA, ...) and the live size
 *   +0x2644/+0x2648 that the main loop's size check (0x183e027) keeps.
 * - The display (+0x4c, constructor 0x1907be0: `movabs rax,(1080<<32)|1920` at 0x1907c0f into
 *   +0x18). Display init 0x1907ee0 makes the two video out buffers that size
 *   (sceVideoOutSetBufferAttribute 0x19081df) and the display state 0x4a49a60 follows it: the
 *   display depth-stencil, the width of the horizontal cubic scale target, the Scaleform viewport
 *   (UI update 0x1886bcd sets it to the display size every frame).
 * Every one of those targets comes from the GPU heap g_GarlicHeap (0x4edb9a8), which 0x19086b0
 * creates once with the "XMemGpu" memory budget (lookup 0xe93530, call at 0x1908724): 0x48d00000
 * bytes in the engine's VA slot 1 (0x1080000000, 2 GiB). A render target that does not fit gets
 * a NULL address (0x1908830 returns 0, the game's log is compiled out). Above 1080p the heap is
 * made as large as its slot allows, so no other pool moves, and the direct memory pool grows by
 * the same amount (runtime_memory_raise_pool).
 *
 * 1.09 (the sites' addresses there are in runtime_sites.c) differs in three places:
 * - RenderBuffers::Init (0x16ee1c0) never reads the default descriptor's size: it takes 2560x1440
 *   when the cached sceKernelIsNeoMode (PS4 Pro mode) says 1, else the display viewport. The patch
 *   makes that test always take the fixed size and writes the render size there.
 * - The display descriptor's size comes from 32 read-only bytes the constructor copies (read by it
 *   alone), and display init then switches to 3840x2160 when the video out reports 1081 lines or
 *   more; the patch writes the size into those bytes and drops that switch.
 * - The heap's init adds 128 MiB to the budget, 512 MiB more in Pro mode (640 MiB on a PS5, which
 *   the runtime never is): the stub's floor is that much lower, so the heap still ends at
 *   HEAP_BYTES.
 *
 * Bink videos (the title screen's backdrop, the logos, full-screen cutscenes) are drawn by the
 * render command the movie player queues each frame (1.00 0x1821535: plane textures, the video's
 * width and height as floats at +0x8/+0xc, +0x14 = 1 "at the video's own size"). Its handler (1.00
 * 0x1786900, the PS_YCrCbToRGBNoPixelAlpha quad, then PS_White below the video) draws the video
 * 1:1 in pixels from the viewport's corner. 1.09's handler (0x16f7bef) multiplies the rectangle by
 * viewport width / 1920 once the viewport is wider than 1920; 1.00 has no such step, so above
 * 1080p its videos covered only the top-left 1920x1080. The movie patch gives 1.00 1.09's step:
 * the handler's two loads of the size call a stub that returns them times viewport width / 1920.
 * (The rectangle's corner, +0x0/+0x4, is always 0 in the queued command, so it needs no scale.)
 *
 * The glow (bloom and its lens flare) is built in
 * buffers sized from a base the game derives from the render size: 1.00's BloomTarget::Init halves
 * the scene's size for its first level (1080p: 960x544, then five halvings), and 1.09 does the same
 * from the render targets' set-up, which also halves the base above 1920 wide (the PS4 Pro's 4K:
 * 3840 -> 1920, the 1080p chain again). Its kernels are in texels of those buffers, so the glow's
 * reach on screen goes with 1920 / base: at 1440p 1.00 drew it 0.75x as wide as at 1080p and 1.09
 * 1.5x (2560 halved to 1280), and with an upscaler's smaller render size wider still. Whenever the
 * output or render size is not 1080p the glow patch makes the base 1920 wide (the height in the
 * same proportion), so the glow is the game's 1080p one at every size; 1.09's radiance capture,
 * from the same base, is then 960x540 as at 1080p.
 *
 * Every site's bytes are checked before anything is written: another build of the game keeps
 * 1920x1080 everywhere. */
#include "runtime.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The patch sites, each a site of runtime_sites.c (its bytes and address per build, the marks the
 * patch writes at) and what it is here. A site that does not match turns off only what needs it:
 * the render size needs SITE_RENDER, display sizes above 1080p need all of them. */
typedef struct { const char *what; int site; } OutputSite;
enum { SITE_RENDER, SITE_DISPLAY, SITE_RESOLUTION, SITE_HEAP, SITE_COUNT };
static const OutputSite output_sites[SITE_COUNT]={
    [SITE_RENDER]={"RenderBuffers size",RNC_SITE_RENDER_SIZE},
    [SITE_DISPLAY]={"display descriptor",RNC_SITE_DISPLAY},
    [SITE_RESOLUTION]={"display resolution override",RNC_SITE_DISPLAY_RESOLUTION}, /* 1.09 only */
    [SITE_HEAP]={"GPU heap budget call",RNC_SITE_HEAP_BUDGET},
};
/* 1.09's display descriptor bytes (its constructor copies them to +0x8..+0x27): 0xff/2, the
 * VideoOut formats, 1920x1080 at +0x10, 200x200. */
static const unsigned char display_data[32]={
    0xff,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x80,0x00,0x00,0x00,0x80,
    0x80,0x07,0x00,0x00,0x38,0x04,0x00,0x00,0xc8,0x00,0x00,0x00,0xc8,0x00,0x00,0x00};
/* The movie draw handler's size loads (1.00 0x1786ab7): if the command's +0x14 is set, w = +0x8
 * (mark 0, the patch: call the stub, then jmp to mark 1), h = +0xc; else the viewport's size from
 * the display state (ref0, +0x10 width, +0x14 height); then h is stored (mark 1). 1.09 scales the
 * rectangle itself, so it has no such site. Its own table, not runtime_sites.c's: only this file
 * uses it, and a mismatch turns off only the movie scale. */
static const RncSite movie_site={"movie draw size",{
    {0x1786ab7,"41 83 7c 24 14 00 74 21 | c4 c1 7a 10 44 24 08 c5 fa 11 45 a8 c4 c1 7a 10 44 24 0c eb 30 "
               "66 66 66 2e 0f 1f 84 00 00 00 00 00 48 8d 05 r0 48 8b 40 10 c5 f8 57 c0 c5 fa 2a c0 c5 fa 11 "
               "45 a8 48 c1 e8 20 c5 f8 57 c0 c5 fa 2a c0 | c5 fa 11 45 ac"},
    {0,NULL}}};
/* Where the movie stub goes in the stub space, after the heap's; its bytes, then the float 1/1920. */
enum { MOVIE_STUB_AT=0x20, MOVIE_STUB_CODE=40, MOVIE_STUB_BYTES=44 };
/* Where the glow stub goes (1.00), after the movie's; its bytes. */
enum { GLOW_STUB_AT=0x50, GLOW_STUB_BYTES=31 };
/* Where runtime_aspect.c's stubs go (a display that is not 16:9), after the glow's. */
enum { ASPECT_STUB_AT=0x80 };
/* The largest display: 3840x2160's pixels (the GPU heap's size), up to 5120 wide (32:9 at 1440). */
#define MAX_PIXELS (INT64_C(3840)*2160)
#define MAX_WIDTH 5120
/* 1.09's GPU heap additions to the budget: always, and in Pro mode. */
#define HEAP_PATCH_BYTES UINT32_C(0x8000000)
#define HEAP_NEO_BYTES UINT32_C(0x20000000)

/* Whether `site` is in this image as this code was made for (its refs' data checked too). */
static int site_found(const unsigned char *image, uint64_t size, int site, RncSiteMatch *m, int quiet) {
    const char *why="";
    if (quiet ? rnc_site_match(image,size,rnc_build(),rnc_build_exact(),&rnc_site_table()[output_sites[site].site],m,&why)
              : rnc_site(image,size,output_sites[site].site,m,"Output")) return 0;
    if (site==SITE_DISPLAY && m->build==RNC_BUILD_109)
        return m->ref[0]<=size-sizeof(display_data) && !memcmp(image+m->ref[0],display_data,sizeof(display_data));
    return 1;
}
/* The sites the display size needs in this build (1.00 has no resolution override). */
static int needed(int site) { return site!=SITE_RESOLUTION || rnc_build()==RNC_BUILD_109; }

/* Every engine page size (16 KiB, 2 MiB) divides it and it stays below 2^31, so the heap fills
 * its 2 GiB slot and no offset in it reaches the sign bit. */
#define HEAP_BYTES UINT32_C(0x7fe00000)
#define HEAP_BOOT_BYTES UINT32_C(0x48d00000) /* the budget seen at boot */

int rnc_output_supported(const unsigned char *image, uint64_t size) {
    RncSiteMatch m;
    for (int i=0;i<SITE_COUNT;++i) if (needed(i) && !site_found(image,size,i,&m,1)) return 0;
    return 1;
}

static uint64_t growth; /* set by rnc_output_install */
uint64_t rnc_output_heap_growth(void) { return growth; }

static void put32(unsigned char *at, uint32_t v) { memcpy(at,&v,4); }
/* The rel32 of a call ending at `from_end` to `to`; 0 when it does not reach. */
static int rel32(const unsigned char *from_end, const unsigned char *to, int32_t *out) {
    const int64_t d=(int64_t)((intptr_t)to-(intptr_t)from_end);
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    *out=(int32_t)d;
    return 1;
}

/* Videos above 1080p (1.00): the movie draw handler's size loads call a stub at `stub` (`stub_size`
 * bytes, within rel32 reach) that returns w and h times the viewport's width / 1920, as 1.09's
 * handler does. A display that is not 16:9 gives `fit` (runtime_aspect.c's stub, 1.00's movie draw
 * fitted into a centred 16:9 box): the loads call it instead. 1 when patched; 0 when the build scales
 * its videos itself (1.09) or the code is not the one this was made for (nothing changes: videos keep
 * their 1080p size). */
static int movie_install(unsigned char *image, uint64_t size, unsigned char *stub, size_t stub_size, unsigned char *fit) {
    RncSiteMatch m;
    const char *why="";
    if (!movie_site.at[rnc_build()].pattern) return 0;
    if (rnc_site_match(image,size,rnc_build(),rnc_build_exact(),&movie_site,&m,&why)) {
        printf("Output: the movie draw size is not the code this was made for (%s); videos stay 1920x1080\n",why);
        return 0;
    }
    unsigned char *at=image+m.at+m.mark[0], *s=stub+MOVIE_STUB_AT;
    int32_t to_stub=0, to_display=0, to_scale=0;
    const int64_t back=(int64_t)m.mark[1]-(int64_t)(m.mark[0]+7);
    if (fit) {
        if (!rel32(at+5,fit,&to_stub) || !rnc_aspect_movie_display(fit,image+m.ref[0])) {
            printf("Output: no stub space within reach of the movie draw; videos stay 1920x1080\n");
            return 0;
        }
        at[0]=0xe8; put32(at+1,(uint32_t)to_stub);
        at[5]=0xeb; at[6]=(unsigned char)(int8_t)back;
        printf("Output: videos fitted into the viewport's 16:9 box (movie draw 0x%" PRIx64 ")\n",m.at);
        return 1;
    }
    if (stub_size<MOVIE_STUB_AT+MOVIE_STUB_BYTES || !rel32(at+5,s,&to_stub) || !rel32(s+7,image+m.ref[0],&to_display) ||
        !rel32(s+20,s+MOVIE_STUB_CODE,&to_scale)) {
        printf("Output: no stub space within reach of the movie draw; videos stay 1920x1080\n");
        return 0;
    }
    /* lea rax,[display]; vcvtsi2ss xmm1,xmm1,[rax+0x10]; vmulss xmm1,xmm1,[1/1920];
     * vmulss xmm0,xmm1,[r12+8]; vmovss [rbp-0x58],xmm0; vmulss xmm0,xmm1,[r12+0xc]; ret */
    static const unsigned char code[MOVIE_STUB_CODE]={
        0x48,0x8d,0x05,0,0,0,0, 0xc5,0xf2,0x2a,0x48,0x10, 0xc5,0xf2,0x59,0x0d,0,0,0,0,
        0xc4,0xc1,0x72,0x59,0x44,0x24,0x08, 0xc5,0xfa,0x11,0x45,0xa8, 0xc4,0xc1,0x72,0x59,0x44,0x24,0x0c, 0xc3};
    const float scale=1.0f/1920.0f;
    memcpy(s,code,sizeof(code));
    put32(s+3,(uint32_t)to_display);
    put32(s+16,(uint32_t)to_scale);
    memcpy(s+MOVIE_STUB_CODE,&scale,4);
    /* call stub; jmp to the store of h (rel8: the handler's own jmp reached it from 14 bytes on) */
    at[0]=0xe8; put32(at+1,(uint32_t)to_stub);
    at[5]=0xeb; at[6]=(unsigned char)(int8_t)back;
    printf("Output: videos scaled to the viewport (movie draw 0x%" PRIx64 ")\n",m.at);
    return 1;
}

/* The glow's base size (RNC_SITE_GLOW_SIZE) becomes 1920 wide, its height in proportion: the
 * game's 1080p glow at any output or render size. 1.09: the set-up's compare and halving (eax the
 * width, r12d the height; r15d and ebx out) become width 1920, height h x 1920 / w. 1.00: the two
 * loads in BloomTarget::Init call a stub (`stub`, `stub_size` bytes, within rel32 reach) that
 * returns the same in ecx and esi (rdx, the third argument, is kept: the first level reads it). 1
 * when patched; 0 when the code is not the one this was made for (the glow keeps the game's size). */
static int glow_install(unsigned char *image, uint64_t size, unsigned char *stub, size_t stub_size) {
    RncSiteMatch m;
    if (rnc_site(image,size,RNC_SITE_GLOW_SIZE,&m,"Output")) {
        printf("Output: the glow (bloom, lens flare) keeps the game's size for this render size\n");
        return 0;
    }
    unsigned char *at=image+m.at+m.mark[0];
    if (m.build==RNC_BUILD_109) {
        /* mov ecx,eax; mov eax,r12d; imul eax,eax,1920; cdq; idiv ecx; mov ebx,eax; mov r15d,1920;
         * jmp to the code after the halving (rcx and rdx are dead there) */
        static const unsigned char code[22]={0x89,0xc1, 0x44,0x89,0xe0, 0x69,0xc0,0x80,0x07,0x00,0x00, 0x99, 0xf7,0xf9,
                                             0x89,0xc3, 0x41,0xbf,0x80,0x07,0x00,0x00};
        memcpy(at,code,sizeof(code));
        at[22]=0xeb; at[23]=(unsigned char)(int8_t)((int64_t)m.mark[1]-(int64_t)(m.mark[0]+24));
    } else {
        unsigned char *s=stub+GLOW_STUB_AT;
        int32_t to_stub=0;
        if (!stub || stub_size<GLOW_STUB_AT+GLOW_STUB_BYTES || !rel32(at+5,s,&to_stub)) {
            printf("Output: no stub space within reach of the glow's size; it keeps the game's size\n");
            return 0;
        }
        /* push rdx; mov ecx,[rsi+0xf4]; mov eax,[rsi+0xf8]; imul eax,eax,1920; cdq; idiv ecx;
         * mov esi,eax; mov ecx,1920; pop rdx; ret */
        static const unsigned char code[GLOW_STUB_BYTES]={0x52, 0x8b,0x8e,0xf4,0x00,0x00,0x00, 0x8b,0x86,0xf8,0x00,0x00,0x00,
                                                         0x69,0xc0,0x80,0x07,0x00,0x00, 0x99, 0xf7,0xf9, 0x89,0xc6,
                                                         0xb9,0x80,0x07,0x00,0x00, 0x5a, 0xc3};
        static const unsigned char nop7[7]={0x0f,0x1f,0x80,0x00,0x00,0x00,0x00};
        memcpy(s,code,sizeof(code));
        at[0]=0xe8; put32(at+1,(uint32_t)to_stub);
        memcpy(at+5,nop7,sizeof(nop7));
    }
    printf("Output: the glow (bloom, lens flare) is sized as at 1080p, from a 1920-wide base (glow buffer size 0x%" PRIx64 ")\n",m.at);
    return 1;
}

/* Rewrites the eboot (at image offset 0, `size` bytes) for `width` x `height` display buffers and
 * `render_width` x `render_height` RenderBuffers. Above 1920x1080 the GPU heap's budget call goes
 * through a stub written to `stub` (`stub_size` bytes, within rel32 reach of the image, still
 * writable) that makes the heap at least HEAP_BYTES. 0 when patched or nothing needs to change,
 * -1 when a size is out of range or a site it needs is not the code this was made for (nothing
 * changes). The render size alone needs only SITE_RENDER. Whenever a size changes, the glow is
 * sized as at 1080p too (glow_install; 1.00's stub also goes in `stub`), or keeps the game's size
 * when its site differs. rnc_output_heap_growth then says how much more GPU heap than 1.00's at
 * 1080p the game makes. */
int rnc_output_install(unsigned char *image, uint64_t size, int width, int height,
                       int render_width, int render_height, unsigned char *stub, size_t stub_size) {
    const int display=width!=1920 || height!=1080, render=render_width!=1920 || render_height!=1080;
    const int neo=runtime_kernel_neo_mode(), build=rnc_build();
    growth=build==RNC_BUILD_109 && neo ? HEAP_PATCH_BYTES+HEAP_NEO_BYTES : 0; /* Pro mode's own heap */
    if (width<1920 || height<1080 || width>MAX_WIDTH || height>2160 || (int64_t)width*height>MAX_PIXELS || width%4 ||
        height%4) {
        printf("Output: %dx%d is outside 1920x1080 to 3840x2160's pixels, %d wide at most (multiples of 4); the game "
               "renders at 1920x1080\n",width,height,MAX_WIDTH);
        return -1;
    }
    if (render_width<64 || render_height<64 || render_width>width || render_height>height) {
        printf("Output: render size %dx%d is outside 64x64 to %dx%d; the game renders at 1920x1080\n",
               render_width,render_height,width,height);
        return -1;
    }
    /* (1.09 in Pro mode renders 2560x1440 on its own and keeps it; a set size replaces it.) */
    if (!display && !render) return 0;
    RncSiteMatch m[SITE_COUNT];
    for (int i=0;i<SITE_COUNT;++i)
        if ((display || i==SITE_RENDER) && needed(i) && !site_found(image,size,i,&m[i],0)) {
            printf("Output: the %s is not the code this was made for; the game renders at 1920x1080\n",output_sites[i].what);
            return -1;
        }
    /* call <budget lookup>; cmp eax,floor; jae done; mov eax,floor; done: ret */
    enum { STUB_BYTES=18 };
    if (display) {
        const uint32_t floor=build==RNC_BUILD_109 ? HEAP_BYTES-HEAP_PATCH_BYTES-(neo ? HEAP_NEO_BYTES : 0) : HEAP_BYTES;
        unsigned char *call=image+m[SITE_HEAP].at+m[SITE_HEAP].mark[0];
        const unsigned char *lookup=image+m[SITE_HEAP].ref[1];
        int32_t back=0, there=0;
        if (!stub || stub_size<STUB_BYTES || !rel32(stub+5,lookup,&back) || !rel32(call+5,stub,&there)) {
            printf("Output: no stub space within reach of the game's code; it renders at 1920x1080\n");
            return -1;
        }
        stub[0]=0xe8; put32(stub+1,(uint32_t)back);
        stub[5]=0x3d; put32(stub+6,floor);
        stub[10]=0x73; stub[11]=0x05;
        stub[12]=0xb8; put32(stub+13,floor);
        stub[17]=0xc3;
        put32(call+1,(uint32_t)there);
        const uint64_t imm=((uint64_t)(uint32_t)height<<32)|(uint32_t)width;
        if (build==RNC_BUILD_109) {
            memcpy(image+m[SITE_DISPLAY].ref[0]+0x10,&imm,8);
            image[m[SITE_RESOLUTION].at+m[SITE_RESOLUTION].mark[0]]=0xeb; /* jb -> jmp: keep the set size */
        } else {
            memcpy(image+m[SITE_DISPLAY].at+m[SITE_DISPLAY].mark[0],&imm,8);
        }
        growth=HEAP_BYTES-HEAP_BOOT_BYTES;
        printf("Output: display buffers %dx%d (display descriptor 0x%" PRIx64 "); GPU heap XMemGpu at least %u MiB "
               "(budget call 0x%" PRIx64 ")\n",width,height,m[SITE_DISPLAY].at,(unsigned)(HEAP_BYTES>>20),
               (uint64_t)(call-image));
        unsigned char *fit=NULL; /* rnc: not 16:9: the scene fills it, Hor+; videos in a 16:9 box */
        if (stub_size>ASPECT_STUB_AT) rnc_aspect_install(image,size,width,height,stub+ASPECT_STUB_AT,stub_size-ASPECT_STUB_AT,&fit);
        else if ((int64_t)width*9!=(int64_t)height*16) puts("Aspect: no stub space; the game keeps its 16:9 picture");
        movie_install(image,size,stub,stub_size,fit);
    }
    const RncSiteMatch *r=&m[SITE_RENDER];
    if (build==RNC_BUILD_109) {
        /* mov eax,1 for the Pro mode call: the fixed size is taken; then (h<<32)|w as that size. */
        static const unsigned char take_fixed[5]={0xb8,0x01,0x00,0x00,0x00};
        const uint64_t imm=((uint64_t)(uint32_t)render_height<<32)|(uint32_t)render_width;
        memcpy(image+r->at+r->mark[0],take_fixed,5);
        memcpy(image+r->at+r->mark[1],&imm,8);
    } else {
        put32(image+r->at+r->mark[0],(uint32_t)render_width);
        put32(image+r->at+r->mark[1],(uint32_t)render_height);
    }
    printf("Output: the game renders at %dx%d (RenderBuffers size 0x%" PRIx64 ")\n",render_width,render_height,r->at);
    glow_install(image,size,stub,stub_size);
    return 0;
}
