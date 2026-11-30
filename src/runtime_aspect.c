/* rnc: Ratchet & Clank on a display that is not 16:9 (settings.ini output_resolution 3440x1440,
 * or auto on an ultrawide monitor; runtime_render_size.c makes the display buffers that size).
 *
 * The game fits its viewport into the display by an aspect mode (the debug render struct +0x10; 1.00
 * 0x4a3d670, 1.09 0x474f4b0): 1, 2 and 3 take 4:3, 16:9 and 2.4 from a table and pillarbox or
 * letterbox the rest, 0 takes the display's own ratio. The renderer's start-up sets 2, so on a 21:9
 * display the whole game is a 16:9 picture between black bars; photo mode and the full-screen movie
 * player switch to 0 while they run and put the old mode back. Here the start-up sets 0, so the scene
 * fills the display. (A mode change of the ratio re-makes every render-size target, ResizeSharedBuffers:
 * with 0 from the start the movie player's switch to 0 changes nothing.)
 *
 * The scene's projection keeps a horizontal field of view: SetPerspective (1.00 0x177fea0, 1.09
 * 0x16f18f0, and a copy of it, 1.00 0x1780890, 1.09 0x16f22d0) takes right = tan(fov/2) x near and
 * top = right / aspect, the aspect being the view's (the viewport's ratio for the scene). On a wider
 * display that keeps the 16:9 width and cuts the top and bottom (Vert-). Hor+ keeps the 16:9 height
 * and shows more at the sides: on a display wider than 16:9 each function's call to tanf goes to a
 * stub that multiplies tan(fov/2) by max(1, aspect x 9/16) while the aspect mode is 0. Then right =
 * tan x near x aspect x 9/16 and top = right / aspect = tan x near x 9/16, as at 16:9. Views no wider
 * than 16:9 (shadow maps and cube maps are square) and other modes (photo mode keeps 0; a set 16:9 or
 * 2.4 keeps the game's framing) are left as they were. The culling frustum, LOD and post effects come
 * from that projection, so they follow. A display narrower than 16:9 (16:10) needs no stub: the kept
 * horizontal field of view shows more at the top and bottom (Vert+).
 *
 * Full-screen videos and the title screen's Bink backdrop are 16:9: their draw command (the movie
 * player's, each frame) gives a size in 1080p pixels, which 1.09's handler scales by viewport width /
 * 1920 (1.00's through runtime_render_size.c's stub). In a 21:9 viewport that is 2560x1440 at the top
 * left. Here both builds map the 1920x1080 canvas into the largest 16:9 box centred in the viewport
 * (scale min(w / 1920, h / 1080)): videos are pillarboxed (or letterboxed), never stretched. 1.09's
 * scale step calls the stub; 1.00's size loads call the same kind of stub (runtime_render_size.c aims
 * it at the display state), which also moves the command's corner, 0 in every queued command.
 *
 * The Scaleform UI (menus, HUD, subtitles) is laid out by the game for the display size it reads
 * each frame; nothing here changes it. 16:9 displays change nothing, and every site's bytes are
 * checked first: a site that differs leaves the game's 16:9 picture (one log line says so). */
#include "runtime.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The stubs, at `stub` (RNC_ASPECT_STUB_BYTES). hor: one per SetPerspective (tanf, the aspect mode
 * and the aspect's frame slot written at install). movie100 / movie109: the movie draws' 16:9 box.
 * fit: their shared box. Then the constants. */
enum { HOR0=0x00, HOR1=0x33, HOR_TANF=0x05, HOR_MODE=0x0f, HOR_ASPECT=0x1a, MOVIE100=0x66, MOVIE100_DISPLAY=0x69,
       MOVIE109=0xb2 };
static const unsigned char block[RNC_ASPECT_STUB_BYTES]={
    /* hor0, hor1: sub rsp,8; call tanf; add rsp,8; cmp dword [mode],0; jne ret;
     * vmovss xmm1,[rbp+aspect]; vmulss xmm1,xmm1,[9/16]; vmaxss xmm1,xmm1,[1.0]; vmulss xmm0,xmm0,xmm1; ret */
    0x48,0x83,0xec,0x08, 0xe8,0,0,0,0, 0x48,0x83,0xc4,0x08, 0x83,0x3d,0,0,0,0,0x00, 0x75,0x1c,
    0xc5,0xfa,0x10,0x8d,0,0,0,0, 0xc5,0xf2,0x59,0x0d,0x1e,0x01,0x00,0x00, 0xc5,0xf2,0x5f,0x0d,0x1a,0x01,0x00,0x00,
    0xc5,0xfa,0x59,0xc1, 0xc3,
    0x48,0x83,0xec,0x08, 0xe8,0,0,0,0, 0x48,0x83,0xc4,0x08, 0x83,0x3d,0,0,0,0,0x00, 0x75,0x1c,
    0xc5,0xfa,0x10,0x8d,0,0,0,0, 0xc5,0xf2,0x59,0x0d,0xeb,0x00,0x00,0x00, 0xc5,0xf2,0x5f,0x0d,0xe7,0x00,0x00,0x00,
    0xc5,0xfa,0x59,0xc1, 0xc3,
    /* movie100 (r12 the command): lea rax,[display]; vcvtsi2ss xmm5,xmm5,[rax+0x10]; vcvtsi2ss xmm6,xmm6,[rax+0x14];
     * call fit; [r12] = [r12] x s + x; [r12+4] = [r12+4] x s + y; [rbp-0x58] = [r12+8] x s; xmm0 = [r12+0xc] x s; ret */
    0x48,0x8d,0x05,0,0,0,0, 0xc5,0xd2,0x2a,0x68,0x10, 0xc5,0xca,0x2a,0x70,0x14, 0xe8,0x8b,0x00,0x00,0x00,
    0xc4,0xc1,0x7a,0x59,0x0c,0x24, 0xc5,0xf2,0x58,0xcd, 0xc4,0xc1,0x7a,0x11,0x0c,0x24,
    0xc4,0xc1,0x7a,0x59,0x4c,0x24,0x04, 0xc5,0xf2,0x58,0xce, 0xc4,0xc1,0x7a,0x11,0x4c,0x24,0x04,
    0xc4,0xc1,0x7a,0x59,0x4c,0x24,0x08, 0xc5,0xfa,0x11,0x4d,0xa8, 0xc4,0xc1,0x7a,0x59,0x44,0x24,0x0c, 0xc3,
    /* movie109 (rax the viewport h<<32|w; xmm1, xmm2 the corner; xmm4, xmm3 the size; r15 the command):
     * vcvtsi2ss xmm5,xmm5,eax; shr rax,32; vcvtsi2ss xmm6,xmm6,eax; call fit; cmp dword [r15+0x14],0; jne 1f;
     * vmovss xmm4,[1920.0]; vmovss xmm3,[1080.0]; 1: xmm1 = xmm1 x s + x; xmm2 = xmm2 x s + y; xmm4 x= s;
     * xmm3 x= s; [rbp-0x58] = xmm1; [rbp-0x5c] = xmm2; [rbp-0x60] = xmm4; [rbp-0x54] = xmm3; ret */
    0xc5,0xd2,0x2a,0xe8, 0x48,0xc1,0xe8,0x20, 0xc5,0xca,0x2a,0xf0, 0xe8,0x44,0x00,0x00,0x00,
    0x41,0x83,0x7f,0x14,0x00, 0x75,0x10, 0xc5,0xfa,0x10,0x25,0x7a,0x00,0x00,0x00, 0xc5,0xfa,0x10,0x1d,0x76,0x00,0x00,0x00,
    0xc5,0xf2,0x59,0xc8, 0xc5,0xf2,0x58,0xcd, 0xc5,0xea,0x59,0xd0, 0xc5,0xea,0x58,0xd6, 0xc5,0xda,0x59,0xe0,
    0xc5,0xe2,0x59,0xd8, 0xc5,0xfa,0x11,0x4d,0xa8, 0xc5,0xfa,0x11,0x55,0xa4, 0xc5,0xfa,0x11,0x65,0xa0,
    0xc5,0xfa,0x11,0x5d,0xac, 0xc3,
    /* fit (xmm5, xmm6 the viewport's size): s = min(w / 1920, h / 1080) in xmm0; the box's corner,
     * ((w - 1920 s) / 2, (h - 1080 s) / 2), in xmm5, xmm6; ret */
    0xc5,0xd2,0x5e,0x05,0x3d,0x00,0x00,0x00, 0xc5,0xca,0x5e,0x3d,0x39,0x00,0x00,0x00, 0xc5,0xfa,0x5d,0xc7,
    0xc5,0xfa,0x59,0x3d,0x29,0x00,0x00,0x00, 0xc5,0xd2,0x5c,0xef, 0xc5,0xd2,0x59,0x2d,0x25,0x00,0x00,0x00,
    0xc5,0xfa,0x59,0x3d,0x19,0x00,0x00,0x00, 0xc5,0xca,0x5c,0xf7, 0xc5,0xca,0x59,0x35,0x11,0x00,0x00,0x00, 0xc3,
    /* 9/16, 1.0, 1920.0, 1080.0, 0.5 */
    0x00,0x00,0x10,0x3f, 0x00,0x00,0x80,0x3f, 0x00,0x00,0xf0,0x44, 0x00,0x00,0x87,0x44, 0x00,0x00,0x00,0x3f};
/* The aspect's frame slot in each SetPerspective (RNC_SITE_PERSPECTIVE, then _COPY), per build. */
static const int32_t aspect_slot[RNC_BUILDS][2]={{-0x88,-0x88},{-0x30,-0x80}};

static void aspect_put32(unsigned char *at, uint32_t v) { memcpy(at,&v,4); }
/* The rel32 of a field that sits at `field` (its instruction ending `tail` bytes after it) to `to`,
 * in `out`; 0 when out of reach. */
static int rel_to(const unsigned char *field, unsigned tail, const void *to, uint32_t *out) {
    const int64_t d=(int64_t)((intptr_t)to-(intptr_t)(field+4+tail));
    if (d<INT32_MIN || d>INT32_MAX) return 0;
    *out=(uint32_t)(int32_t)d;
    return 1;
}

/* 1.09's movie draw: the scale step calls movie109, then jumps past the stores. 1 when patched. */
static int movie_scale_install(unsigned char *image, uint64_t size, unsigned char *stub) {
    RncSiteMatch m;
    uint32_t rel;
    if (rnc_site(image,size,RNC_SITE_MOVIE_SCALE,&m,"Aspect")) return 0;
    unsigned char *at=image+m.at+m.mark[0];
    const int64_t back=(int64_t)m.mark[1]-(int64_t)(m.mark[0]+7);
    if (back>127 || !rel_to(at+1,0,stub+MOVIE109,&rel)) {
        puts("Aspect: the movie draw is out of the stub's reach; videos keep the game's size");
        return 0;
    }
    at[0]=0xe8; aspect_put32(at+1,rel);
    at[5]=0xeb; at[6]=(unsigned char)(int8_t)back;
    return 1;
}

/* The scene's patches into `code` (the stubs as they will sit at `stub`): the aspect mode's immediate
 * in *mode_at, the SetPerspective calls' rel32 fields and values in view_at / call_rel (wide only).
 * 1 when every site is the code this was made for and within reach. */
static int scene_sites(unsigned char *image, uint64_t size, int wide, unsigned char *stub, unsigned char *code,
                       unsigned char **mode_at, unsigned char **view_at, uint32_t *call_rel) {
    RncSiteMatch mode, fit, view[2];
    if (rnc_site(image,size,RNC_SITE_ASPECT_MODE,&mode,"Aspect") || rnc_site(image,size,RNC_SITE_ASPECT_FIT,&fit,"Aspect"))
        return 0;
    float ratios[4]={0};
    if (fit.ref[1]<=size-sizeof(ratios)) memcpy(ratios,image+fit.ref[1],sizeof(ratios));
    if (ratios[2]!=16.0f/9.0f || ratios[3]!=2.4f || (mode.ref[0] && mode.ref[0]!=fit.ref[0]) || fit.ref[0]>size-0x14) {
        puts("Aspect: the aspect modes are not the ones this was made for");
        return 0;
    }
    *mode_at=image+mode.at+mode.mark[0];
    if (!wide) return 1;
    if (rnc_site(image,size,RNC_SITE_PERSPECTIVE,&view[0],"Aspect") ||
        rnc_site(image,size,RNC_SITE_PERSPECTIVE_COPY,&view[1],"Aspect") || view[0].ref[0]!=view[1].ref[0])
        return 0; /* both SetPerspectives, or neither */
    for (int i=0;i<2;++i) {
        const unsigned at=i ? HOR1 : HOR0;
        uint32_t tanf, mode_rel;
        view_at[i]=image+view[i].at+view[i].mark[0];
        if (!rel_to(view_at[i],0,stub+at,&call_rel[i]) || !rel_to(stub+at+HOR_TANF,0,image+view[i].ref[0],&tanf) ||
            !rel_to(stub+at+HOR_MODE,1,image+fit.ref[0]+0x10,&mode_rel)) {
            puts("Aspect: no stub space within reach of SetPerspective");
            return 0;
        }
        aspect_put32(code+at+HOR_TANF,tanf);
        aspect_put32(code+at+HOR_MODE,mode_rel);
        aspect_put32(code+at+HOR_ASPECT,(uint32_t)aspect_slot[rnc_build()][i]);
    }
    return 1;
}

int rnc_aspect_install(unsigned char *image, uint64_t size, int width, int height, unsigned char *stub,
                       size_t stub_size, unsigned char **movie_fit) {
    *movie_fit=NULL;
    const int64_t w9=(int64_t)width*9, h16=(int64_t)height*16;
    const int wide=w9>h16;
    if (w9==h16) return 0;
    if (!stub || stub_size<RNC_ASPECT_STUB_BYTES) {
        puts("Aspect: no stub space; the game keeps its 16:9 picture");
        return -1;
    }
    unsigned char code[sizeof(block)], *mode_at=NULL, *view_at[2]={NULL,NULL};
    uint32_t call_rel[2]={0,0};
    memcpy(code,block,sizeof(block));
    const int scene=scene_sites(image,size,wide,stub,code,&mode_at,view_at,call_rel);
    memcpy(stub,code,sizeof(code));
    if (scene) {
        if (wide) for (int i=0;i<2;++i) aspect_put32(view_at[i],call_rel[i]);
        aspect_put32(mode_at,0); /* aspect mode 0: the display's ratio */
        printf("Aspect: the picture fills %dx%d (aspect mode 0 at 0x%" PRIx64 ")%s\n",width,height,
               (uint64_t)(mode_at-image),wide ? ", Hor+ field of view (SetPerspective's tanf calls)" : ", more height in view");
    } else {
        printf("Aspect: the game keeps its 16:9 picture in %dx%d\n",width,height);
    }
    /* Videos: whichever mode is set, the movie player switches to the display's ratio while it plays. */
    if (rnc_build()==RNC_BUILD_109) {
        if (movie_scale_install(image,size,stub)) puts("Aspect: videos fitted into the viewport's 16:9 box (movie draw scale)");
    } else {
        *movie_fit=stub+MOVIE100;
    }
    return scene ? 0 : -1;
}

/* The 1.00 movie stub's display state (its lea's rel32, movie_fit + 3) aimed at `display`; 0 when out of reach. */
int rnc_aspect_movie_display(unsigned char *movie_fit, const unsigned char *display) {
    uint32_t rel;
    unsigned char *field=movie_fit+(MOVIE100_DISPLAY-MOVIE100);
    if (!rel_to(field,0,display,&rel)) return 0;
    aspect_put32(field,rel);
    return 1;
}
