/* rnc: the places in Ratchet & Clank's eboot that the runner patches or reads, per game build.
 *
 * Two builds are known: 1.00 (the disc) and 1.09 (the last update, SDK 4.008). The eboot's SHA-256
 * (scripts/prepare.py writes it to analysis.json beside the image) names the build exactly; any
 * other build is handled as the nearest known one by its param.sfo APP_VER: before 01.09 as 1.00,
 * from 01.09 on as 1.09. Every site is then checked against that build's pattern, at its address in
 * an exact build and by a search of the image (one match only) in any other, so a site whose code
 * differs switches off only the feature that needs it, and nothing is ever patched blindly.
 *
 * A pattern is hex bytes and these tokens: ?? any byte; | a mark (the offsets the patch writes at,
 * in order); rN or rN+K four bytes of a rel32 whose target, the end of those bytes plus K (the size
 * of an immediate after them) plus the value, becomes ref[N] (N 0..3). */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *sha256, *version; int build; } known_builds[]={
    {"fdf72d683f305ab1a70adfe246e9ac1dbbd4ceb988b1327157b6bda55476697d","01.00",RNC_BUILD_100},
    {"d0bbf7a28ff633bf8f80379c00bd12209611cfcafcaaa39598263f34c366113b","01.09",RNC_BUILD_109},
};
static const char *const build_names[RNC_BUILDS]={"1.00","1.09"};

/* The sites, by RNC_SITE_*. Addresses are eboot offsets (image offset 0). */
static const RncSite sites[RNC_SITES]={
    /* Renderer init parameters' constructor: mov dword [rbx+0x24],2.0f (the pacer's vblanks per
     * frame n); [rbx+0x28],7.0f (the background throttle). The pacer's init copies +0x24 to its +0x1c. */
    [RNC_SITE_RENDER_PARAMS]={"renderer parameters (pacer n)",{
        {0x1788536,"c7 43 24 | 00 00 00 40 c7 43 28 00 00 e0 40"},
        {0x16f8deb,"c7 43 24 | 00 00 00 40 c7 43 28 00 00 e0 40"}}},
    /* Renderer init: lea rdi,[pacer]; mov rsi,rbx; call pacer init. ref0 the pacer object. */
    [RNC_SITE_PACER]={"frame pacer object",{
        {0x17885de,"84 c0 74 1a 48 8d 3d r0 48 89 de e8 r1"},
        {0x16f8e7e,"84 c0 74 1a 48 8d 3d r0 48 89 de e8 r1"}}},
    /* The engine clock's set-up: vmaxsd xmm1,xmm0,[1/60 s] (the shortest step). ref0 the double. */
    [RNC_SITE_CLOCK_FLOOR]={"engine clock step floor",{
        {0x171e7a1,"c5 fb 5f c1 c5 fb 5f 0d r0 c5 fb 10 55 e8 c5 fb 5f c2 c5 fb 11 4b 40 c5 fb 11 43 48"},
        {0x1699324,"c5 fb 5f c1 c5 fb 5f 0d r0 c5 fb 5f c2 c5 fb 11 4b 40 c5 fb 11 43 48"}}},
    /* The slow motion update: scaled frame time = nominal (1/30 s) x scale. ref0 the nominal float,
     * ref1 the scaled one. */
    [RNC_SITE_FRAME_TIME]={"nominal frame time",{
        {0x5ad13b,"48 8d 05 r0 c5 fa 59 00 48 8d 05 r1 c5 fa 11 00 5b"},
        {0x598df7,"48 b9 00 00 00 00 00 00 f0 3f 48 89 48 50 48 8d 05 r0 48 8d 0d r1 8b 00 89 01 c3"}}},
    /* The Scaleform UI tick (1.00 0x1886a40, 1.09 0x17da100): t = real dt + carry (ref0 the carry);
     * frames k = floor(t/ft + 0.5); skip when k x ft <= 0. Marks: the skip's condition byte (jbe),
     * the frame slot of t ([rbp+disp8]), then the Movie::Advance calls (two in 1.00, one in 1.09;
     * 1.09 captures the UI every frame on its own). */
    [RNC_SITE_UI_TICK]={"UI tick",{
        {0x1886a81,"c5 f2 58 15 r0 c5 ea 5e c8 c5 f2 58 0d ?? ?? ?? ?? c4 e3 79 0a c9 01 c5 fa 59 d9 c5 f0 57 c9 "
                   "c5 f8 2e d9 0f | 86 9b 00 00 00 c5 fa 11 55 | f4 48 8d 05 ?? ?? ?? ?? 80 38 00 74 58 48 8d 05 "
                   "?? ?? ?? ?? 8a 58 24 48 8b 3d ?? ?? ?? ?? 48 8b 07 c5 fa 59 05 ?? ?? ?? ?? c5 fa 5d c3 be 02 "
                   "00 00 00 31 d2 c5 fa 11 5d f0 | ff 90 c8 00 00 00 c5 fa 10 5d f0 80 fb 00 c5 fa 10 55 f4 74 "
                   "49 48 8b 3d ?? ?? ?? ?? 48 8b 07 be 01 00 00 00 ff 90 d0 00 00 00 eb 28 48 8b 3d ?? ?? ?? ?? "
                   "48 8b 07 c5 fa 59 05 ?? ?? ?? ?? c5 fa 5d c3 be 02 00 00 00 31 d2 c5 fa 11 5d f0 | ff 90 c8 "
                   "00 00 00"},
        {0x17da133,"c5 f2 58 15 r0 c5 ea 5e c8 c5 f2 58 0d ?? ?? ?? ?? c4 e3 79 0a c9 09 c5 f2 59 d8 c5 f0 57 c9 "
                   "c5 f8 2e d9 | 76 37 c5 fa 59 05 ?? ?? ?? ?? 48 8b 3d ?? ?? ?? ?? be 02 00 00 00 31 d2 c5 fa "
                   "11 55 | fc c5 fa 11 5d f8 48 8b 07 c5 fa 5d c3 | ff 90 c8 00 00 00 c5 fa 10 5d f8 c5 fa 10 "
                   "55 fc"}}},
    /* GFx MovieImpl::Advance (1.00 0x2375910): xmm2 = deltaT; the movie clock (r13 +0x258) +=
     * deltaT x 1e6 (ref0 the float 1e6). Marks: where the stub jump goes, where Advance goes on. */
    [RNC_SITE_GFX_CLOCK]={"GFx movie clock",{
        {0x2375d86,"c5 fa 10 54 24 18 | c5 ea 59 05 r0 c5 fa 10 1d ?? ?? ?? ?? c5 fa 5c cb c4 e1 fa 2c c1 48 bb "
                   "00 00 00 00 00 00 00 80 48 31 d8 c4 e1 fa 2c c8 c5 f8 2e c3 48 0f 43 c8 49 01 8d 58 02 00 00 "
                   "| c4 c1 6a 58 85 60 02 00 00"},
        {0x22e4f96,"c5 fa 10 54 24 50 | c5 ea 59 05 r0 c5 fa 10 1d ?? ?? ?? ?? 48 bb 00 00 00 00 00 00 00 80 c5 "
                   "fa 5c cb c4 e1 fa 2c c8 c4 e1 fa 2c c1 48 31 d8 c5 f8 2e c3 48 0f 43 c8 49 01 8d 58 02 00 00 "
                   "| c4 c1 6a 58 85 60 02 00 00"}}},
    /* The game mode switch (1.00 0x338d70): the new mode's name from the name table (ref0). */
    [RNC_SITE_MODE_NAMES]={"game mode names",{
        {0x338dc3,"83 f8 07 77 ?? 48 98 48 8d 0d r0 48 8b 34 c1 eb"},
        {0x31c1d0,"83 f8 07 77 ?? 48 98 48 8d 0d r0 48 8b 34 c1 eb"}}},
    /* ... stored in the current mode name pointer (ref0). */
    [RNC_SITE_MODE_NAME]={"game mode name",{
        {0x338df2,"48 8d 05 r0 48 89 30 48 8d 3d ?? ?? ?? ?? 31 c0 e8"},
        {0x31c1f0,"48 8d 05 r0 48 8d 3d ?? ?? ?? ?? 48 89 30 31 c0 e8"}}},
    /* The game state stack's push: count +0x10, then states[count] at +0x14 + 4 x count. */
    [RNC_SITE_STATE_PUSH]={"game state push",{
        {0x286c8,"41 8b 46 10 ff c0 41 89 46 10 48 98 41 89 5c 86 14"},
        {0x26a69,"49 63 46 10 48 8d 48 01 41 89 4e 10 48 8d 0d ?? ?? ?? ?? 41 89 5c 86 18"}}},
    /* The pause menu's push of its state: ref0 the state stack, ref1 the push. */
    [RNC_SITE_PAUSE_PUSH]={"pause menu state push",{
        {0x2f7daf,"8a 8b dc 00 00 00 0f be f1 48 8d 3d r0 e8 r1 48 89 df"},
        {0x2e230f,"8a 8b dc 00 00 00 48 8d 3d r0 0f be f1 e8 r1 48 89 df"}}},
    /* The render size. 1.00: RenderBuffers' default constructor stores 1920 to +0 and 1080 to +4
     * (marks; +0xa = round to 4) and Init takes them. 1.09: RenderBuffers::Init (0x16ee1c0) ignores
     * them: it takes 2560x1440 (the movabs, second mark) when the cached sceKernelIsNeoMode (the call
     * at the first mark, ref0) is 1, else the display viewport (the pacer object ref1 +0x10). */
    [RNC_SITE_RENDER_SIZE]={"render size",{
        {0x177ca90,"c7 07 | 80 07 00 00 c7 47 04 | 38 04 00 00 c6 47 08 00 c6 47 09 00 c6 47 0a 01"},
        {0x16ee1d2,"48 8b 5f 10 44 8a 6f 0a 41 89 f6 | e8 r0 83 f8 01 48 8d 05 r1 48 ba | 00 0a 00 00 a0 05 00 00 "
                   "4c 8d 25 ?? ?? ?? ?? 48 8d 3d ?? ?? ?? ?? 48 0f 45 50 10"}}},
    /* The display descriptor's constructor. 1.00: movabs rax,(1080<<32)|1920 into +0x18 (mark).
     * 1.09: +0x8..+0x27 copied from 32 read-only bytes (ref0; the size at ref0+0x10, read by this
     * constructor only). */
    [RNC_SITE_DISPLAY]={"display descriptor",{
        {0x1907be0,"c6 07 00 c6 47 01 00 c6 47 02 01 c6 47 03 00 c6 47 04 00 48 b8 ff 00 00 00 02 00 00 00 48 89 "
                   "47 08 48 b8 00 00 00 80 00 00 00 80 48 89 47 10 48 b8 | 80 07 00 00 38 04 00 00 48 89 47 18 48 "
                   "b8 c8 00 00 00 c8 00 00 00 48 89 47 20 48 c7 47 28 ff ff ff ff 48 b8 18 00 00 00 14 00 00 00 "
                   "48 89 47 30 c7 47 38 01 00 00 00 c3"},
        {0x184a820,"c5 fc 10 05 r0 48 b8 18 00 00 00 14 00 00 00 c6 07 00 c6 47 01 00 c6 47 02 01 c6 47 03 00 "
                   "c6 47 04 00 c5 fc 11 47 08 48 c7 47 28 ff ff ff ff 48 89 47 30 c7 47 38 01 00 00 00 c3"}}},
    /* 1.09 only: display init (0x184a920) takes 3840x2160 instead of the descriptor's size when
     * sceVideoOutGetResolutionStatus reports 1081 lines or more (the jb at the mark skips that). */
    [RNC_SITE_DISPLAY_RESOLUTION]={"display resolution override",{
        {0,NULL},
        {0x184a9e8,"81 bd ?? ?? ?? ?? 39 04 00 00 | 72 0e 48 b8 00 0f 00 00 70 08 00 00 48 89 43 48 48 8b 53 48"}}},
    /* The GPU heap's init: the "XMemGpu" budget (ref0 the name, ref1 the lookup) by the call at the
     * mark. 1.09 then adds 128 MiB, and 512 MiB more in Neo (PS4 Pro) mode or 640 MiB on a PS5. */
    [RNC_SITE_HEAP_BUDGET]={"GPU heap budget call",{
        {0x190871a,"4c 8d 25 r0 4c 89 e7 | e8 r1 89 c0 48 8d 44 03 ff"},
        {0x184b34f,"48 8d 3d r0 f6 c4 01 48 0f 45 0d ?? ?? ?? ?? 4c 8b 29 | e8 r1 48 89 c3"}}},
    /* The glow (bloom, lens flare) buffers' base size (runtime_render_size.c glow_install). 1.00:
     * BloomTarget::Init (0x1790b10) takes the source target's width and height (+0xf4, +0xf8; the
     * marks span both loads) and halves them for its first level. 1.09: the render targets' set-up
     * (0x16ee3f0) takes the render (or, from 1920 wide, the display) size, halves both when the width
     * is above 1920 (PS4 Pro 4K: cmp eax,0x781), and gives them to the radiance target (half) and
     * BloomTarget::Init (0x16fddd0); the marks span the compare and the halving. */
    [RNC_SITE_GLOW_SIZE]={"glow buffer size",{
        {0x1790b21,"48 89 55 b8 48 89 7d c0 | 8b 8e f4 00 00 00 8b b6 f8 00 00 00 | d1 f9 48 89 4d 90 8d 41 f8 44 8d 69 "
                   "07 41 83 e5 f0 83 f8 10"},
        {0x16ef1e3,"48 8b 84 24 c8 01 00 00 | 44 89 e3 41 89 c7 3d 81 07 00 00 7c 20 48 8b 84 24 c8 01 00 00 44 89 e3 "
                   "c1 eb 1f 44 01 e3 d1 fb 41 89 c7 41 c1 ef 1f 41 01 c7 41 d1 ff | 8b bc 24 b8 01 00 00"}}},
    /* rnc: the Display page (runtime_display_page.c). The game's GFx::ExternalInterface handler
     * Callback(this, movie, method, args, argc), whose vtable slot the page takes. */
    [RNC_SITE_UI_CALLBACK]={"UI ExternalInterface handler",{
        {0x1888820,"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 28 01 00 00 44 89 85 c4 fe ff ff 48 89 8d b8 "
                   "fe ff ff 48 89 d3 48 8b 05 ?? ?? ?? ?? 48 8b 00 48 89 45 d0 48 8d 05 ?? ?? ?? ?? f6 00 10"},
        {0x17dbe40,"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 28 01 00 00 48 8b 05 ?? ?? ?? ?? 48 89 8d b8 "
                   "fe ff ff 48 8d 0d ?? ?? ?? ?? 44 89 85 c4 fe ff ff 48 89 d3 48 8b 00 48 89 45 d0 f6 01 10"}}},
    /* Movie::SetExternalInterfaceRetVal(movie, value): impl (+0x18), its vtable +0x150. */
    [RNC_SITE_UI_RETVAL]={"UI ExternalInterface return value",{
        {0x2371c60,"48 8b 7f 18 48 8b 07 48 8b 80 50 01 00 00 ff e0"},
        {0x22e1470,"48 8b 7f 18 48 8b 07 48 8b 80 50 01 00 00 ff e0"}}},
    /* The UI manager's "localize": the localization table (ref0) and its lookup (ref1), which gives
     * the text of a key (UI_OPTIONS_ON ...). */
    [RNC_SITE_UI_LOCALIZE]={"UI localization lookup",{
        {0x188718d,"49 8b 36 48 8d 3d r0 e8 r1 c5 f9 76 c0"},
        {0x17da8ad,"49 8b 36 48 8d 3d r0 e8 r1 48 8b 3d ?? ?? ?? ?? c5 f9 76 c0"}}},
    /* rnc: the game's graphics options (runtime_graphics.c). The end
     * of the per-view post settings builder (1.00 0x17c92c0, 1.09 0x1734580): with the debug render
     * struct (ref0) it zeroes a setting of its output (a 0x20000-byte colour LUT, then the settings)
     * when the struct's switch is set: +0xdd tone map, +0xde bloom, +0xe0 the LUT, +0xe2 vignette,
     * +0xe3 depth of field, +0xe4 film grain, +0xd2/+0xd3 ambient occlusion / ambient shadow; then
     * MotionBlurEnable, RenderSettings (ref1) +1, 0 zeroes the motion blur exposure. */
    [RNC_SITE_POST_SWITCHES]={"post effect switches",{
        {0x17cafee,"48 8d 05 r0 80 b8 dd 00 00 00 00 0f 95 c1 44 08 e9 0f b6 c9 83 f9 01 75 0b 48 8b 4c 24 18 c7 01 "
                   "00 00 00 00 66 8b b0 de 00 00 00 40 84 f6 0f 95 c1 44 08 e9 0f b6 c9 83 f9 01 75 18 41 c7 84 24 "
                   "20 00 02 00 00 00 00 00 41 c7 84 24 30 00 02 00 00 00 00 00 8b 90 e0 00 00 00 48 8b 88 e0 00 00 "
                   "00 84 c9 0f 95 c3 44 08 eb 89 cf c1 ef 10 0f b6 db 83 fb 01 75 08 41 c7 04 24 00 00 00 00 40 84 "
                   "ff 0f 95 c3 44 08 eb 0f b6 fb 83 ff 01 75 0c 41 c7 84 24 5c 00 02 00 00 00 00 00 0f b7 f6 81 fe "
                   "ff 00 00 00 0f 97 c3 44 08 eb 0f b6 f3 83 fe 01 75 0c 41 c7 84 24 88 00 02 00 00 00 00 00 48 8d "
                   "35 r1 80 7e 01 00 0f 94 c3 44 08 eb 0f b6 f3 83 fe 01 75 0c 41 c7 84 24 a4 00 02 00 00 00 00 00 "
                   "81 fa ff ff ff 00 0f 97 c2 44 08 ea 0f b6 d2 83 fa 01 75 0c 41 c7 84 24 b0 00 02 00 00 00 00 00 "
                   "48 ba 00 00 00 00 ff 00 00 00 48 85 ca 0f 95 c2 44 08 ea 0f b6 d2 83 fa 01 75 0c 41 c7 84 24 b8 "
                   "00 02 00 00 00 00 00 48 ba 00 00 00 00 00 ff 00 00 48 85 ca 0f 95 c1 44 08 e9 0f b6 c9 83 f9 01 "
                   "75 0c 41 c7 84 24 c0 00 02 00 00 00 00 00 66 8b 80 d2 00 00 00 84 c0 0f 95 c1 44 08 e9 0f b6 c9 "
                   "83 f9 01 75 0c 41 c7 84 24 d4 00 02 00 00 00 00 00 0f b7 c0 3d ff 00 00 00 0f 97 c0 44 08 e8 0f "
                   "b6 c0 83 f8 01 75 0c 41 c7 84 24 dc 00 02 00 00 00 00 00"},
        {0x1735a1e,"4c 8d 25 r0 48 8b 9c 24 ?? ?? ?? ?? 48 89 df e8 ?? ?? ?? ?? 48 85 c0 74 18 48 89 df e8 ?? ?? ?? "
                   "?? ba 00 00 02 00 4c 89 ef 48 89 c6 e8 ?? ?? ?? ?? 41 80 bc 24 dd 00 00 00 00 0f 95 c0 44 08 f8 "
                   "a8 01 74 0b 48 8b 44 24 20 c7 00 00 00 00 00 66 41 8b 94 24 de 00 00 00 84 d2 0f 95 c0 44 08 f8 "
                   "a8 01 74 16 41 c7 85 20 00 02 00 00 00 00 00 41 c7 85 30 00 02 00 00 00 00 00 49 8b 84 24 e0 00 "
                   "00 00 41 8b 8c 24 e0 00 00 00 84 c0 89 c6 0f 95 c3 c1 ee 10 44 08 fb f6 c3 01 74 08 41 c7 45 00 "
                   "00 00 00 00 40 84 f6 0f 95 c3 44 08 fb f6 c3 01 74 0b 41 c7 85 5c 00 02 00 00 00 00 00 0f b7 d2 "
                   "81 fa ff 00 00 00 0f 97 c2 44 08 fa f6 c2 01 74 0b 41 c7 85 88 00 02 00 00 00 00 00 48 8d 15 r1 "
                   "80 7a 01 00 0f 94 c2 44 08 fa f6 c2 01 74 0b 41 c7 85 a4 00 02 00 00 00 00 00 81 f9 ff ff ff 00 "
                   "0f 97 c1 44 08 f9 f6 c1 01 74 0b 41 c7 85 b0 00 02 00 00 00 00 00 48 b9 00 00 00 00 ff 00 00 00 "
                   "48 85 c8 0f 95 c1 44 08 f9 f6 c1 01 74 0b 41 c7 85 b8 00 02 00 00 00 00 00 48 b9 00 00 00 00 00 "
                   "ff 00 00 48 85 c8 0f 95 c0 44 08 f8 a8 01 74 0b 41 c7 85 c0 00 02 00 00 00 00 00 66 41 8b 84 24 "
                   "d2 00 00 00 84 c0 0f 95 c1 44 08 f9 f6 c1 01 74 0b 41 c7 85 d4 00 02 00 00 00 00 00 0f b7 c0 3d "
                   "ff 00 00 00 0f 97 c0 44 08 f8 a8 01 74 0b 41 c7 85 dc 00 02 00 00 00 00 00"}}},
    /* The tone map's curve (1.00 in 0x17d0xxx, 1.09 0x173axxx): with tone mapping on, the debug
     * struct's (ref0) dword +0xec, when not 0, picks curve +0xec - 1 (0 Provia, the standard one,
     * 1 Velvia, high contrast, 2 Astia, low) over the atmosphere's (+0x20014). */
    [RNC_SITE_TONE_CURVE]={"tone curve override",{
        {0x17d0b61,"83 bb 00 00 02 00 00 74 15 48 8d 05 r0 8b 80 ec 00 00 00 85 c0 74 0d ff c8 eb 0f 4c 8d 3d ?? "
                   "?? ?? ?? eb 29 8b 83 14 00 02 00 83 f8 02"},
        {0x173ad31,"41 83 bf 00 00 02 00 00 74 15 48 8d 05 r0 8b 80 ec 00 00 00 85 c0 74 17 ff c8 eb 19"}}},
    /* The SSAO pass (render pass type 28, "Generate Interleaved AO", "Blur and Upsample"), called
     * through the renderer's pass table once per frame; the mark is its first byte (push rbp). */
    [RNC_SITE_SSAO_PASS]={"SSAO pass",{
        {0x184d820,"| 55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec f8 00 00 00 48 8b 05 ?? ?? ?? ?? 48 8b 00 48 89 "
                   "45 d0 48 8b 47 08 48 89 85 e8 fe ff ff 48 8d 05 ?? ?? ?? ?? 4c 8b b8 c8 01 00 00 4c 89 bd 48 ff ff "
                   "ff c6 80 98 02 00 00 01"},
        {0x17a7ac0,"| 55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 88 00 00 00 48 8b 05 ?? ?? ?? ?? 48 8d 0d ?? ?? "
                   "?? ?? 48 8d 1d ?? ?? ?? ?? 48 8b 00 48 89 45 d0 48 8b 47 08 4c 8b a9 c8 01 00 00 48 89 df c6 81 a9 "
                   "02 00 00 01"}}},
    /* The camera projection's SetFOV(projection, radians), each frame for the active camera: NaN,
     * infinity and <= ref1 are ignored, then vmaxss xmm0,[0.001] (the mark, 8 bytes; ref0 the 0.001)
     * and the store to +0x74. */
    [RNC_SITE_SET_FOV]={"camera field of view",{
        {0x18f38b0,"c5 f9 7e c0 89 c1 81 e1 00 00 80 7f 81 f9 00 00 80 7f 75 0a 89 c1 81 e1 ff ff 7f 00 75 23 25 ff "
                   "ff ff 7f 3d 00 00 80 7f 74 17 c5 f8 2e 05 r1 76 0d | c5 fa 5f 05 r0 c5 fa 11 47 74 c3"},
        {0x183ad00,"c5 f9 7e c0 89 c1 81 e1 00 00 80 7f 81 f9 00 00 80 7f 75 0a 89 c1 81 e1 ff ff 7f 00 75 23 c5 f8 "
                   "2e 05 r1 76 19 25 ff ff ff 7f 3d 00 00 80 7f 74 0d | c5 fa 5f 05 r0 c5 fa 11 47 74 c3"}}},
    /* Renderer init parameters' constructor (with RNC_SITE_RENDER_PARAMS): +0x14 = 1792, the largest
     * shadow map (the mark, the immediate) the 8192x4096 shadow atlas hands out. */
    [RNC_SITE_SHADOW_SIZE]={"shadow map size",{
        {0x1788516,"c7 43 10 02 00 00 00 c7 43 14 | 00 07 00 00 c7 43 18 80 00 00 00 c6 43 1c 00 c7 43 20 01 00 00 00"},
        {0x16f8dcb,"c7 43 10 02 00 00 00 c7 43 14 | 00 07 00 00 c7 43 18 80 00 00 00 c6 43 1c 00 c7 43 20 01 00 00 00"}}},
    /* The shadow atlas (BShadowMapManager; 1.00 0x4ba6260, 1.09 0x48b6140; dword +0 the largest
     * shadow map, from renderer params +0x14). Its reset (the first mark: mov rdi,[rdi+0x28]; jmp the
     * rect packer's reset), a stub returning 0, the 13 bytes of padding after it (the second mark),
     * another such stub, then the allocator, which reads the largest size from [rdi] at each request:
     * size <= 0 gives it, more is clamped to it. */
    [RNC_SITE_SHADOW_ATLAS]={"shadow atlas reset",{
        {0x186a8e0,"| 48 8b 7f 28 e9 ?? ?? ?? ?? 0f 1f 80 00 00 00 00 31 c0 c3 | 66 66 66 66 2e 0f 1f 84 00 00 00 00 00 "
                   "31 c0 c3 66 66 66 66 2e 0f 1f 84 00 00 00 00 00 55 48 89 e5 41 57 41 56 53 50 41 89 f6 48 63 07 48 "
                   "85 d2 48 0f 4e d0 48 39 c2 48 0f 4f d0"},
        {0x17c0fc0,"| 48 8b 7f 28 e9 ?? ?? ?? ?? 90 90 90 90 90 90 90 31 c0 c3 | 90 90 90 90 90 90 90 90 90 90 90 90 90 "
                   "31 c0 c3 90 90 90 90 90 90 90 90 90 90 90 90 90 55 48 89 e5 41 57 41 56 41 54 53 48 63 07 48 85 d2 "
                   "48 8b 7f 28 41 89 f6 b9 02 00 00 00 48 0f 4e d0 48 39 c2 48 0f 4f d0"}}},
    /* The frame's view set-up resets the atlas before the sun's partitions and the lights take their
     * rects again: lea rdi,[atlas] (ref0); call reset (ref1; the mark, its rel32). */
    [RNC_SITE_SHADOW_FRAME]={"shadow atlas frame start",{
        {0x176bee8,"48 89 d9 48 89 8d 70 fe ff ff 48 8d 3d r0 e8 | r1 48 8d 3d"},
        {0x16e09b8,"48 89 43 10 48 8d 3d r0 48 89 8d 70 fe ff ff e8 | r1 48 8d 3d"}}},
    /* BehaviorFlamethrowerAttack's aim inputs (+0x108, +0x10c; 1.00 in 0x77810, 1.09 in 0x76500):
     * k = 0.05 when [+0xad] and [+0xed], else 0.1, then input = (1 - k) input + k target once per
     * frame. Marks and refs: the three loads of k (ref0 0.05, ref1 and ref2 0.1, shared constants). */
    [RNC_SITE_BOT_AIM_BLEND]={"flamethrower bot aim blend",{
        {0x77f42,"74 14 41 80 bd ed 00 00 00 00 74 14 c5 fa 10 15 | r0 eb 12 c5 fa 10 15 | r1 eb 08 c5 fa 10 15 | r2 "
                 "c5 fa 10 05 ?? ?? ?? ?? c5 fa 5c da c4 c1 62 59 85 08 01 00 00 c5 f2 59 e2 c5 da 58 c0 c4 c1 7a 11 "
                 "85 08 01 00 00"},
        {0x76b83,"74 14 41 80 bd ed 00 00 00 00 74 14 c5 fa 10 1d | r0 eb 12 c5 fa 10 1d | r1 eb 08 c5 fa 10 1d | r2 "
                 "c5 d2 5c e3 c4 c1 5a 59 ad 08 01 00 00 c5 e2 59 c0 c5 e2 59 c9 c5 d2 58 c0 c4 c1 7a 11 85 08 01 00 "
                 "00 c4 c1 5a 59 a5 0c 01 00 00 c5 da 58 c9 c4 c1 7a 11 8d 0c 01 00 00"}}},
    /* Its flame sweep (1.00 0x782f0, 1.09 0x76eb0) while it neither sweeps nor aims ([+0x104], [+0xfc]
     * 0): p = 0.9 p + 0.1 x 0.5 once per frame. Marks and refs: the 0.9 and the 0.1 loads. */
    [RNC_SITE_BOT_SWEEP_RETURN]={"flamethrower bot sweep return",{
        {0x78420,"80 bb fc 00 00 00 00 75 14 c5 f2 59 0d | r0 c5 fa 59 05 | r1 c5 fa 58 c1 c5 fa 11 83 00 01 00 00"},
        {0x76fce,"c5 fa 5d 05 ?? ?? ?? ?? 75 14 c5 f2 59 0d | r0 c5 fa 59 05 | r1 c5 f2 58 c0 be 66 1d 38 b9"}}},
    /* HoverStateComponent's update (1.00 0xd4080, 1.09 0xd2030): the yaw turned since the last update
     * ([+0x64], one frame's) x 180/pi is the lean target, clamped to +-2.97. Mark and ref0: that
     * 180/pi's load. */
    [RNC_SITE_HOVER_LEAN]={"hover lean input",{
        {0xd40a2,"c5 fa 10 43 64 c5 fa 59 05 | r0 c7 43 64 00 00 00 00 8b 43 48 8d 48 fe 83 f9 02 0f 83"},
        {0xd2052,"c5 fa 10 43 64 c7 43 64 00 00 00 00 8b 43 48 c5 fa 59 05 | r0 8d 48 fe 83 f9 02 0f 83"}}},    /* BehaviorRangedAttackHeli's aim inputs (+0x128, +0x12c; 1.09 in 0x87020): x = 0.9 x + 0.1 target
     * once per frame. Marks and refs: the loads of the 0.1 and the 0.9 (1.00 the 0.9 first). The heli,
     * transport and turret code is the same bytes (1.09: heli and turret even the frame offsets), so
     * a build that is not an exact one finds them by a search only where they differ. */
    [RNC_SITE_HELI_AIM_BLEND]={"ranged attack (heli) aim blend",{
        {0x88062,"c5 fa 10 15 | r0 c4 c1 6a 59 86 28 01 00 00 c5 fa 10 1d | r1 c5 f2 59 e3 c5 da 58 c0 c4 c1 7a 11 "
                 "86 28 01 00 00 c4 c1 6a 59 96 2c 01 00 00 c4 e3 79 04 c9 01 c5 f2 59 cb c5 f2 58 ca c4 c1 7a 11 "
                 "8e 2c 01 00 00"},
        {0x874e3,"c5 fa 10 2d | r0 be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 4c ff ff ff c5 f2 59 ca c5 fa "
                 "58 85 48 ff ff ff c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d | r1 "
                 "c5 da 5d d0 c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 "
                 "62 59 8e 2c 01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00"}}},
    /* The same in BehaviorRangedAttackTransport (1.09 0x8a340). */
    [RNC_SITE_TRANSPORT_AIM_BLEND]={"ranged attack (transport) aim blend",{
        {0x8bc62,"c5 fa 10 15 | r0 c4 c1 6a 59 86 28 01 00 00 c5 fa 10 1d | r1 c5 f2 59 e3 c5 da 58 c0 c4 c1 7a 11 "
                 "86 28 01 00 00 c4 c1 6a 59 96 2c 01 00 00 c4 e3 79 04 c9 01 c5 f2 59 cb c5 f2 58 ca c4 c1 7a 11 "
                 "8e 2c 01 00 00"},
        {0x8a7fc,"c5 fa 10 2d | r0 be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 5c ff ff ff c5 f2 59 ca c5 fa "
                 "58 85 58 ff ff ff c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d | r1 "
                 "c5 da 5d d0 c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 "
                 "62 59 8e 2c 01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00"}}},
    /* The same in BehaviorRangedAttackTurret (1.09 0x8b0d0). */
    [RNC_SITE_TURRET_AIM_BLEND]={"ranged attack (turret) aim blend",{
        {0x8cfd2,"c5 fa 10 15 | r0 c4 c1 6a 59 86 28 01 00 00 c5 fa 10 1d | r1 c5 f2 59 e3 c5 da 58 c0 c4 c1 7a 11 "
                 "86 28 01 00 00 c4 c1 6a 59 96 2c 01 00 00 c4 e3 79 04 c9 01 c5 f2 59 cb c5 f2 58 ca c4 c1 7a 11 "
                 "8e 2c 01 00 00"},
        {0x8b593,"c5 fa 10 2d | r0 be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 4c ff ff ff c5 f2 59 ca c5 fa "
                 "58 85 48 ff ff ff c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d | r1 "
                 "c5 da 5d d0 c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 "
                 "62 59 8e 2c 01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00"}}},
    /* The same in BehaviorMeleeFlying (+0xa8, +0xac; 1.09 0xf8790). */
    [RNC_SITE_MELEE_FLYING_AIM_BLEND]={"flying melee aim blend",{
        {0xfaaf0,"c5 fa 10 15 | r0 c4 c1 6a 59 87 a8 00 00 00 c5 fa 10 1d | r1 c5 f2 59 e3 c5 da 58 c0 c4 c1 7a 11 "
                 "87 a8 00 00 00 c4 c1 6a 59 97 ac 00 00 00 c4 e3 79 04 c9 01 c5 f2 59 cb c5 f2 58 ca c4 c1 7a 11 "
                 "8f ac 00 00 00"},
        {0xf8ab7,"c5 fa 10 25 | r0 c5 ea 59 d5 c5 fa 10 2d ?? ?? ?? ?? c5 f2 58 cb c5 fa 10 1d ?? ?? ?? ?? c5 fa "
                 "58 c2 c5 fa 59 c3 c5 f2 59 cb c5 fa 10 1d | r1 c5 ca 5f c0 c5 ca 5f c9 c5 d2 5d d0 c4 c1 62 59 "
                 "84 24 a8 00 00 00 c5 d2 5d c9 c5 f2 59 cc c5 ea 59 d4 c5 f2 58 c0 c4 c1 7a 11 84 24 a8 00 00 00 "
                 "c4 c1 62 59 8c 24 ac 00 00 00 c5 ea 58 c9 c4 c1 7a 11 8c 24 ac 00 00 00"}}},
    /* rnc: the aim param race (runtime_frame_rate.c).
     * BehaviorFlamethrowerAttack's anim params (controller r14 / r12): its aim block (1.09 0x76500)
     * without [+0xad]: the calls (marks, ref = the param set, 1.00 0x19123d0, 1.09 0x18561e0) that
     * set 0xb9381d66, 0x18f48f09, 0x9de5bef1, 0x2be47be1. */
    [RNC_SITE_BOT_AIM_PARAMS]={"flamethrower bot aim params",{
        {0x78236,"be 66 1d 38 b9 4c 89 f7 e8 | r0 c4 c1 7a 10 85 10 01 00 00 c5 fa 59 05 ?? ?? ?? ?? c5 fa 5f 05 ?? "
                 "?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? be 09 8f f4 18 4c 89 f7 e8 | r1 c4 c1 7a 10 85 0c 01 00 00 be f1 "
                 "be e5 9d 4c 89 f7 e8 | r2 c4 c1 7a 10 85 14 01 00 00 c5 fa 59 05 ?? ?? ?? ?? be e1 7b e4 2b 4c 89 "
                 "f7 e8 | r3"},
        {0x76df4,"be 66 1d 38 b9 4c 89 e7 e8 | r0 c4 c1 7a 10 85 10 01 00 00 be 09 8f f4 18 4c 89 e7 c5 fa 59 05 "
                 "?? ?? ?? ?? c5 fa 5f 05 ?? ?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? e8 | r1 c4 c1 7a 10 85 0c 01 00 00 be "
                 "f1 be e5 9d 4c 89 e7 e8 | r2 c4 c1 7a 10 85 14 01 00 00 be e1 7b e4 2b 4c 89 e7 c5 fa 59 05 ?? ?? "
                 "?? ?? e8 | r3"}}},
    /* ... with [+0xad]: 0xb9381d66, 0x18f48f09 (0x9de5bef1 jumps to the call above). */
    [RNC_SITE_BOT_AIM_PARAMS_ALT]={"flamethrower bot aim params (sweep aim)",{
        {0x78020,"be 66 1d 38 b9 4c 89 f7 e8 | r0 c4 c1 7a 10 85 08 01 00 00 c5 fa 5c 0d ?? ?? ?? ?? c5 fa 10 15 ?? "
                 "?? ?? ?? c5 f2 59 ca c5 fa 59 c2 c5 fa 58 c1 c4 c1 7a 58 85 10 01 00 00 c5 fa 59 05 ?? ?? ?? ?? c5 "
                 "fa 5f 05 ?? ?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? be 09 8f f4 18 4c 89 f7 e8 | r1"},
        {0x76c39,"be 66 1d 38 b9 4c 89 e7 e8 | r0 c4 c1 7a 10 85 08 01 00 00 be 09 8f f4 18 4c 89 e7 c5 fa 59 05 "
                 "?? ?? ?? ?? c5 fa 58 05 ?? ?? ?? ?? c4 c1 7a 58 85 10 01 00 00 c5 fa 59 05 ?? ?? ?? ?? c5 fa 5f 05 "
                 "?? ?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? e8 | r1"}}},
    /* Its flame sweep (1.09 0x76eb0): 0xb9381d66 = the sweep, 0x18f48f09. */
    [RNC_SITE_BOT_SWEEP_PARAMS]={"flamethrower bot sweep params",{
        {0x78445,"be 66 1d 38 b9 4c 89 f7 e8 | r0 c5 fa 10 83 00 01 00 00 c5 fa 5c 0d ?? ?? ?? ?? c5 fa 10 15 ?? ?? "
                 "?? ?? c5 f2 59 ca c5 fa 59 c2 c5 fa 58 c1 c5 fa 58 83 10 01 00 00 c5 fa 59 05 ?? ?? ?? ?? c5 fa 5f "
                 "05 ?? ?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? be 09 8f f4 18 4c 89 f7 e8 | r1"},
        {0x76fec,"be 66 1d 38 b9 4c 89 f7 c5 fa 11 83 00 01 00 00 e8 | r0 c5 fa 10 0d ?? ?? ?? ?? c5 fa 10 05 ?? ?? "
                 "?? ?? be 09 8f f4 18 4c 89 f7 c5 f2 58 8b 10 01 00 00 c5 fa 59 83 00 01 00 00 c5 fa 58 c1 c5 fa 59 "
                 "05 ?? ?? ?? ?? c5 fa 5f 05 ?? ?? ?? ?? c5 fa 5d 05 ?? ?? ?? ?? e8 | r1"}}},
    /* TargetingAimAngle's type registration: ref0 its name ("TargetingAimAngle"), ref1 its type. */
    [RNC_SITE_AIM_ANGLE_TYPE]={"TargetingAimAngle type",{
        {0x299eb7c,"48 8d 1d r0 be 20 83 b8 ed 48 89 df e8 ?? ?? ?? ?? 48 8d 3d r1 39 47 7c"},
        {0xedd006,"48 8d 1d r0 c5 fc 57 c0 be 20 83 b8 ed 48 89 df 49 8b 06 48 89 44 24 38 c5 fc 11 44 24 10 c5 fc "
                  "11 04 24 e8 ?? ?? ?? ?? 48 8d 3d r1 39 47 7c"}}},
    /* An actor's TargetingAimAngle (actor in rdi): ref1 the lookup at +0x80 when the word at +0x88 is
     * set, ref3 at +0x58 otherwise; ref0, ref2 its type. */
    [RNC_SITE_AIM_ANGLE_LOOKUP]={"TargetingAimAngle lookup",{
        {0x44060,"66 83 bf 88 00 00 00 00 74 12 48 83 ef 80 48 8d 35 r0 e8 r1 eb 10 48 83 c7 58 48 8d 35 r2 e8 r3"},
        {0x42f9f,"66 83 bf 88 00 00 00 00 74 12 48 8d 35 r0 48 83 ef 80 e8 r1 eb 10 48 8d 35 r2 48 83 c7 58 e8 r3"}}},
    /* Its update (a worker job in the frame's 4th phase): each component whose +0x19 & 3 is 1 goes to
     * the aim writer (ref0, 1.00 0xf083b0, 1.09 0xedca80). */
    [RNC_SITE_AIM_ANGLE_UPDATE]={"TargetingAimAngle update",{
        {0x299ed96,"8a 47 19 24 03 0f b6 c0 83 f8 01 75 0a c5 fa 10 45 ec e8 r0"},
        {0xedd206,"8a 47 19 24 03 0f b6 c0 83 f8 01 75 0a c5 fa 10 45 ec e8 r0"}}},
    /* The writer does nothing when the byte +0xe9 is set, or +0xe8 is 0 and the weight +0xd4 <= 0. */
    [RNC_SITE_AIM_ANGLE_GATE]={"TargetingAimAngle gate",{
        {0xf083d3,"80 bb e9 00 00 00 00 0f 85 ?? ?? ?? ?? 80 bb e8 00 00 00 00 75 ?? c5 f0 57 c9 c5 f8 2e 8b d4 00 "
                  "00 00 0f 83"},
        {0xedcaab,"80 bb e9 00 00 00 00 0f 85 ?? ?? ?? ?? 80 bb e8 00 00 00 00 75 ?? c5 f0 57 c9 c5 f8 2e 8b d4 00 "
                  "00 00 0f 83"}}},
    /* ... else it writes the controller of the handle at +0xc8 (ref0 the handle lookup) ... */
    [RNC_SITE_AIM_ANGLE_TARGET]={"TargetingAimAngle controller",{
        {0xf0858d,"c5 fa 11 83 dc 00 00 00 48 8d bb c8 00 00 00 e8 r0 49 89 c6 c7 45 d4 00 00 00 00 49 8d 7e 68"},
        {0xedcc2e,"48 8d bb c8 00 00 00 c5 fa 59 8b e0 00 00 00 c5 fa 11 8b d8 00 00 00 c5 fa 59 83 e4 00 00 00 c5 "
                  "fa 11 83 dc 00 00 00 e8 r0 49 89 c6"}}},
    /* ... and, last, the params named at +0x7c and +0x8c (ref0 the param set). */
    [RNC_SITE_AIM_ANGLE_HASHES]={"TargetingAimAngle params",{
        {0xf0886c,"8b 73 7c 4c 89 f7 e8 r0 8b b3 8c 00 00 00"},
        {0xedcf1e,"8b 73 7c 4c 89 f7 e8 r0 8b b3 8c 00 00 00"}}},
    /* The other phase-3 writers of the aim params TargetingAimAngle (or a subclass: LookAtTarget,
     * LookAtHero) may own; each family is a site of its own, so one that differs is left alone. */
    /* BehaviorRangedAttack's aim params (1.09 0x83030; also ConstructorFlame's and Hover's, which jumps
     * there): 0xb9381d66 = its +0x128, 0x9de5bef1 = +0x12c on its controller (marks, refs = the param set). */
    [RNC_SITE_RANGED_AIM_PARAMS]={"ranged attack aim params",{
        {0x84735,"c4 c1 7a 11 8f 2c 01 00 00 be 66 1d 38 b9 4c 89 ef e8 | r0 c4 c1 7a 10 87 2c 01 00 00 be f1 be "
                 "e5 9d 4c 89 ef e8 | r1 48 8b 03 48 3b 45 d0"},
        {0x83e86,"c4 c1 7a 11 8f 2c 01 00 00 be 66 1d 38 b9 4c 89 f7 e8 | r0 c4 c1 7a 10 87 2c 01 00 00 be f1 be "
                 "e5 9d 4c 89 f7 e8 | r1 48 8b 03 48 3b 45 d0"}}},
    /* BehaviorRangedAttackHeli's (1.09 0x87020): the same two on its own controller, then on the controller
     * of the actor a component of its own names (the call between). */
    [RNC_SITE_HELI_AIM_PARAMS]={"ranged attack (heli) aim params",{
        {0x880ac,"be 66 1d 38 b9 48 89 df e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 9d 48 89 df e8 | r1 49 "
                 "8b 7e 08 66 83 bf 88 00 00 00 00 74 12 48 83 ef 80 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? eb 10 48 "
                 "83 c7 58 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? 48 89 c3 48 89 df e8 ?? ?? ?? ?? 89 85 58 ff ff ff "
                 "48 8d bd 58 ff ff ff e8 ?? ?? ?? ?? 48 85 c0 74 78 48 89 df e8 ?? ?? ?? ?? 89 85 50 ff ff ff 48 "
                 "8d bd 50 ff ff ff e8 ?? ?? ?? ?? 66 83 b8 88 00 00 00 00 74 15 48 83 e8 80 48 8d 35 ?? ?? ?? ?? "
                 "48 89 c7 e8 ?? ?? ?? ?? eb 10 48 8d 78 58 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? 48 89 c3 c4 c1 7a "
                 "10 86 28 01 00 00 be 66 1d 38 b9 48 89 df e8 | r2 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 9d 48 "
                 "89 df e8 | r3 49 8b 04 24 48 3b 45 d0"},
        {0x874eb,"be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 4c ff ff ff c5 f2 59 ca c5 fa 58 85 48 ff ff ff "
                 "c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d ?? ?? ?? ?? c5 da 5d d0 "
                 "c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 62 59 8e 2c "
                 "01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00 e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 "
                 "9d 48 89 df e8 | r1 49 8b 7e 08 66 83 bf 88 00 00 00 00 74 12 48 8d 35 ?? ?? ?? ?? 48 83 ef 80 "
                 "e8 ?? ?? ?? ?? eb 10 48 8d 35 ?? ?? ?? ?? 48 83 c7 58 e8 ?? ?? ?? ?? 48 89 c3 48 89 df e8 ?? ?? "
                 "?? ?? 48 8d bd 58 ff ff ff 89 85 58 ff ff ff e8 ?? ?? ?? ?? 48 85 c0 74 7b 48 89 df e8 ?? ?? ?? "
                 "?? 48 8d bd 50 ff ff ff 89 85 50 ff ff ff e8 ?? ?? ?? ?? 66 83 b8 88 00 00 00 00 74 15 48 8d 35 "
                 "?? ?? ?? ?? 48 83 e8 80 48 89 c7 e8 ?? ?? ?? ?? eb 13 48 8d 35 ?? ?? ?? ?? 48 83 c0 58 48 89 c7 "
                 "e8 ?? ?? ?? ?? c4 c1 7a 10 86 28 01 00 00 48 89 c3 be 66 1d 38 b9 48 89 df e8 | r2 c4 c1 7a 10 "
                 "86 2c 01 00 00 be f1 be e5 9d 48 89 df e8 | r3 49 8b 07 48 3b 45 d0"}}},
    /* BehaviorRangedAttackTransport's (1.09 0x8a340): its own controller only. */
    [RNC_SITE_TRANSPORT_AIM_PARAMS]={"ranged attack (transport) aim params",{
        {0x8bca3,"c4 c1 7a 11 8e 2c 01 00 00 be 66 1d 38 b9 48 89 df e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be "
                 "e5 9d 48 89 df e8 | r1 49 8b 04 24 48 3b 45 d0"},
        {0x8a804,"be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 5c ff ff ff c5 f2 59 ca c5 fa 58 85 58 ff ff ff "
                 "c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d ?? ?? ?? ?? c5 da 5d d0 "
                 "c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 62 59 8e 2c "
                 "01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00 e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 "
                 "9d 48 89 df e8 | r1"}}},
    /* BehaviorRangedAttackTurret's (1.09 0x8b0d0): own controller, then the one of the actor
     * named at +0x1c0 of a component of its own. */
    [RNC_SITE_TURRET_AIM_PARAMS]={"ranged attack (turret) aim params",{
        {0x8d01c,"be 66 1d 38 b9 48 89 df e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 9d 48 89 df e8 | r1 49 "
                 "8b 7e 08 66 83 bf 88 00 00 00 00 74 12 48 83 ef 80 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? eb 10 48 "
                 "83 c7 58 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? 48 89 c3 8b 83 c0 01 00 00 89 85 58 ff ff ff 48 8d "
                 "bd 58 ff ff ff e8 ?? ?? ?? ?? 48 85 c0 74 76 8b 83 c0 01 00 00 89 85 50 ff ff ff 48 8d bd 50 ff "
                 "ff ff e8 ?? ?? ?? ?? 66 83 b8 88 00 00 00 00 74 15 48 83 e8 80 48 8d 35 ?? ?? ?? ?? 48 89 c7 e8 "
                 "?? ?? ?? ?? eb 10 48 8d 78 58 48 8d 35 ?? ?? ?? ?? e8 ?? ?? ?? ?? 48 89 c3 c4 c1 7a 10 86 28 01 "
                 "00 00 be 66 1d 38 b9 48 89 df e8 | r2 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 9d 48 89 df e8 | "
                 "r3 49 8b 04 24 48 3b 45 d0"},
        {0x8b59b,"be 66 1d 38 b9 48 89 df c5 f2 58 c8 c5 fa 58 85 4c ff ff ff c5 f2 59 ca c5 fa 58 85 48 ff ff ff "
                 "c5 e2 5f c9 c5 da 5d c9 c5 f2 59 cd c5 fa 59 c2 c5 e2 5f c0 c5 fa 10 1d ?? ?? ?? ?? c5 da 5d d0 "
                 "c4 c1 62 59 86 28 01 00 00 c5 ea 59 d5 c5 f2 58 c0 c4 c1 7a 11 86 28 01 00 00 c4 c1 62 59 8e 2c "
                 "01 00 00 c5 f2 58 ca c4 c1 7a 11 8e 2c 01 00 00 e8 | r0 c4 c1 7a 10 86 2c 01 00 00 be f1 be e5 "
                 "9d 48 89 df e8 | r1 49 8b 7e 08 66 83 bf 88 00 00 00 00 74 12 48 8d 35 ?? ?? ?? ?? 48 83 ef 80 "
                 "e8 ?? ?? ?? ?? eb 10 48 8d 35 ?? ?? ?? ?? 48 83 c7 58 e8 ?? ?? ?? ?? 48 89 c3 48 8d bd 58 ff ff "
                 "ff 8b 83 c0 01 00 00 89 85 58 ff ff ff e8 ?? ?? ?? ?? 48 85 c0 74 79 8b 83 c0 01 00 00 48 8d bd "
                 "50 ff ff ff 89 85 50 ff ff ff e8 ?? ?? ?? ?? 66 83 b8 88 00 00 00 00 74 15 48 8d 35 ?? ?? ?? ?? "
                 "48 83 e8 80 48 89 c7 e8 ?? ?? ?? ?? eb 13 48 8d 35 ?? ?? ?? ?? 48 83 c0 58 48 89 c7 e8 ?? ?? ?? "
                 "?? c4 c1 7a 10 86 28 01 00 00 48 89 c3 be 66 1d 38 b9 48 89 df e8 | r2 c4 c1 7a 10 86 2c 01 00 "
                 "00 be f1 be e5 9d 48 89 df e8 | r3 49 8b 07 48 3b 45 d0"}}},
    /* StateSnagglebeastFlames' (1.09 0x509a0): +0x224, +0x228. */
    [RNC_SITE_SNAGGLEBEAST_AIM_PARAMS]={"Snagglebeast flames aim params",{
        {0x51a9d,"c4 c1 7a 11 86 28 02 00 00 c4 c1 7a 10 86 24 02 00 00 be 66 1d 38 b9 48 89 df e8 | r0 c4 c1 7a "
                 "10 86 28 02 00 00 be f1 be e5 9d 48 89 df e8 | r1 49 8b 07 48 3b 45 d8"},
        {0x512f0,"c4 c1 7a 11 87 28 02 00 00 be 66 1d 38 b9 4c 89 f7 c4 c1 7a 10 87 24 02 00 00 e8 | r0 c4 c1 7a "
                 "10 87 28 02 00 00 be f1 be e5 9d 4c 89 f7 e8 | r1 49 8b 04 24 48 3b 45 d8"}}},
    /* BehaviorMeleeFlying's (1.09 0xf8790): +0xa8, +0xac; the second is a tail jump (1.09: 0xb9381d66
     * loaded before the blend). */
    [RNC_SITE_MELEE_FLYING_AIM_PARAMS]={"flying melee aim params",{
        {0xfab11,"c4 c1 7a 11 87 a8 00 00 00 c4 c1 6a 59 97 ac 00 00 00 c4 e3 79 04 c9 01 c5 f2 59 cb c5 f2 58 ca "
                 "c4 c1 7a 11 8f ac 00 00 00 be 66 1d 38 b9 4c 89 f7 e8 | r0 c4 c1 7a 10 87 ac 00 00 00 be f1 be "
                 "e5 9d 4c 89 f7 48 83 c4 38 5b 41 5e 41 5f 5d e9 | r1"},
        {0xf8a72,"be 66 1d 38 b9 4c 89 f7 c5 f2 5c 4d dc c5 f2 59 da c5 e2 58 dc c4 e3 79 0a db 09 c5 ca 5c c0 c5 "
                 "c8 57 f6 c5 fa 59 d2 c5 e2 59 dd c5 ea 58 d4 c5 fa 10 25 ?? ?? ?? ?? c4 e3 79 0a d2 09 c5 f2 58 "
                 "cc c5 fa 58 c4 c5 fa 10 25 ?? ?? ?? ?? c5 ea 59 d5 c5 fa 10 2d ?? ?? ?? ?? c5 f2 58 cb c5 fa 10 "
                 "1d ?? ?? ?? ?? c5 fa 58 c2 c5 fa 59 c3 c5 f2 59 cb c5 fa 10 1d ?? ?? ?? ?? c5 ca 5f c0 c5 ca 5f "
                 "c9 c5 d2 5d d0 c4 c1 62 59 84 24 a8 00 00 00 c5 d2 5d c9 c5 f2 59 cc c5 ea 59 d4 c5 f2 58 c0 c4 "
                 "c1 7a 11 84 24 a8 00 00 00 c4 c1 62 59 8c 24 ac 00 00 00 c5 ea 58 c9 c4 c1 7a 11 8c 24 ac 00 00 "
                 "00 e8 | r0 c4 c1 7a 10 84 24 ac 00 00 00 be f1 be e5 9d 4c 89 f7 48 83 c4 50 5b 41 5c 41 5e 41 "
                 "5f 5d e9 | r1"}}},
    /* The text's icon tags (1.00 0x309ad0, 1.09 0x2f2fb0) turn each [TAG] into its <img> HTML scaled to
     * the font: h = clamp(size x 0.95, MinHeight, MaxHeight), width = Width x h / Height, from the
     * IconMap entry (this + n x 0x298: name +0xe0, Width +0x360, Height +0x364). The mark is the load of
     * Width (vcvtsi2ss xmm2,xmm0,[rbx+r12+0x360]); rax, rcx and the flags are dead there. */
    [RNC_SITE_ICON_WIDTH]={"text icon width",{
        {0x309fed,"c4 a1 7a 2a 9c 23 64 03 00 00 | c4 a1 7a 2a 94 23 60 03 00 00 42 8b 8c 23 68 03 00 00 42 8b 84 "
                  "23 6c 03 00 00"},
        {0x2f34ad,"c4 a1 7a 2a 9c 23 64 03 00 00 | c4 a1 7a 2a 94 23 60 03 00 00 c5 fa 10 8d 3c db ff ff 42 8b "
                  "8c 23 68 03 00 00 42 8b 84 23 6c 03 00 00"}}},
    /* rnc: the camera shake's kick cadence (runtime_frame_rate.c).
     * The shake advance (1.00 0x18eec70, 1.09 0x1836e90; shake in rdi, game dt in xmm0): time +0x1cc
     * and +0x1d0 += dt, then phase +0x1c8 += dt x Frequency (+0x20). Mark: that vmulss (5 bytes). */
    [RNC_SITE_SHAKE_PHASE]={"camera shake phase step",{
        {0x18eec70,"c5 fa 10 57 08 c5 fa 10 8f cc 01 00 00 c5 fa 10 1d ?? ?? ?? ?? c5 f8 2e da 74 19 c5 fa 10 9f dc 01 "
                   "00 00 c5 e2 58 5f 0c c5 ea 58 d3 b0 01 c5 f8 2e ca 73 33 c5 f2 58 c8 c5 fa 11 8f cc 01 00 00 c5 fa "
                   "58 8f d0 01 00 00 c5 fa 11 8f d0 01 00 00 | c5 fa 59 47 20 c5 fa 58 87 c8 01 00 00 c5 fa 11 87 c8 "
                   "01 00 00 31 c0 c3"},
        {0x1836e90,"c5 fa 10 57 08 c5 fa 10 8f cc 01 00 00 c5 fa 10 1d ?? ?? ?? ?? c5 f8 2e da 74 15 c5 ea 58 97 dc 01 "
                   "00 00 b0 01 c5 ea 58 57 0c c5 f8 2e ca 73 33 c5 f2 58 c8 31 c0 c5 fa 11 8f cc 01 00 00 c5 fa 58 8f "
                   "d0 01 00 00 c5 fa 11 8f d0 01 00 00 | c5 fa 59 47 20 c5 fa 58 87 c8 01 00 00 c5 fa 11 87 c8 01 00 "
                   "00 c3"}}},
    /* The shake's apply without curves (1.00 0x18ef5e0, 1.09 0x1837790): when phase >= 1.0 (ref0) it
     * kicks (ref1: 1.00 0x18ee8a0, 1.09 0x1836ad0): a new random target, eased to over the next phase. */
    [RNC_SITE_SHAKE_KICK]={"camera shake kick",{
        {0x18ef60b,"c5 fa 10 83 c8 01 00 00 c5 fa 10 0d r0 c5 f8 2e c8 73 ?? 48 89 df e8 r1"},
        {0x18377b0,"c5 fa 10 0d r0 49 89 f6 48 8b 00 48 89 45 d0 c5 fa 10 83 c8 01 00 00 c5 f8 2e c8 73 ?? 48 89 df "
                   "e8 r1"}}},
    /* ... and the kick sets the phase back to 0 (not phase - 1: a kick waits for a whole frame). */
    [RNC_SITE_SHAKE_RESET]={"camera shake kick reset",{
        {0x18eec09,"c7 83 c8 01 00 00 00 00 00 00 c5 fa 10 45 88 c5 fa 11 83 e0 01 00 00"},
        {0x1836e3c,"c7 83 c8 01 00 00 00 00 00 00 c5 fa 11 93 e0 01 00 00"}}},
    /* The renderer's start-up sets the aspect mode (debug render struct +0x10; 1.00 0x4a3d670, 1.09
     * 0x474f4b0) to 2, 16:9: the mark is the immediate. 1.00 also loads the struct (ref0). */
    [RNC_SITE_ASPECT_MODE]={"aspect mode default",{
        {0x178c2ce,"48 8d 05 r0 c7 40 04 00 00 00 00 c7 40 10 | 02 00 00 00 c7 40 50 00 00 00 00 c7 40 60 00 00 00 00"},
        {0x16fa897,"c7 40 04 00 00 00 00 c7 40 10 | 02 00 00 00 c7 40 50 00 00 00 00 c7 40 60 00 00 00 00"}}},
    /* The main loop fits the viewport into the display: modes 1-3 take the ratio table's entry (ref1:
     * 0, 4:3, 16:9, 2.4), any other the display's own ratio. ref0 the struct holding the mode at +0x10. */
    [RNC_SITE_ASPECT_FIT]={"viewport aspect fit",{
        {0x183e0bd,"48 8d 05 r0 48 63 40 10 8d 48 ff 83 f9 02 77 ?? 48 8d 0d r1"},
        {0x179b6a7,"48 8d 0d r0 48 8d 35 ?? ?? ?? ?? c5 fa 10 15 ?? ?? ?? ?? 48 63 49 10 48 8b 46 10 8d 51 ff 83 fa 02 "
                   "77 ?? 48 8d 15 r1"}}},
    /* SetPerspective(view, near xmm0, fov xmm2, aspect xmm3, ...) (1.00 0x177fea0, 1.09 0x16f18f0), from
     * every camera's view set-up: right = tan(fov/2) x near, top = right / aspect, so the horizontal
     * field of view is the one kept (the aspect is the view's: the viewport's ratio for the scene).
     * The mark is the rel32 of its call to tanf (ref0); the aspect's frame slot (1.00 [rbp-0x88],
     * 1.09 [rbp-0x30]) is stored before it and divides its result after it. The bytes before the
     * function keep the pattern apart from the copy below. */
    [RNC_SITE_PERSPECTIVE]={"camera perspective",{
        {0x177fe99,"0f 1f 80 00 00 00 00 55 48 89 e5 41 57 41 56 41 54 53 48 81 ec 80 00 00 00 41 89 d7 c5 fa 11 bd "
                   "7c ff ff ff c5 fa 11 75 80 c5 fa 11 6d 8c c5 fa 11 65 88 c5 fa 11 9d 78 ff ff ff c5 fa 11 4d 84 c5 "
                   "fa 11 85 74 ff ff ff 49 89 f6 48 89 fb 4c 8b 25 ?? ?? ?? ?? 49 8b 04 24 48 89 45 d8 c5 ea 59 05 "
                   "?? ?? ?? ?? c5 fa 10 0d ?? ?? ?? ?? c5 f2 c2 ca 01 c5 fa 10 15 ?? ?? ?? ?? c5 f0 54 d2 c5 f0 55 "
                   "c0 c5 f8 56 c2 e8 | r0 c5 fa 5e 8d 78 ff ff ff"},
        {0x16f18ee,"90 90 55 48 89 e5 41 57 41 56 53 48 83 ec 38 c5 fa 11 7d d4 c5 fa 11 75 d8 c5 fa 11 6d e4 c5 "
                   "fa 11 65 e0 c5 fa 11 5d d0 c5 fa 11 4d dc c5 fa 10 0d ?? ?? ?? ?? c5 fa 11 45 cc c5 ea 59 05 ?? "
                   "?? ?? ?? 41 89 d7 49 89 f6 48 89 fb c5 f2 c2 ca 01 c5 fa 10 15 ?? ?? ?? ?? c5 f0 55 c0 c5 f0 54 "
                   "d2 c5 f8 56 c2 e8 | r0 c5 fa 5e 4d d0"}}},
    /* Its copy that also keeps the view's matrices (1.00 0x1780890, 1.09 0x16f22d0; one view set-up
     * jumps to it): the same, the aspect at [rbp-0x88] (1.09 [rbp-0x80]). */
    [RNC_SITE_PERSPECTIVE_COPY]={"camera perspective (copy)",{
        {0x178088e,"90 90 55 48 89 e5 41 57 41 56 41 54 53 48 81 ec 80 00 00 00 41 89 d7 c5 fa 11 bd 7c ff ff ff c5 "
                   "fa 11 75 80 c5 fa 11 6d 8c c5 fa 11 65 88 c5 fa 11 9d 78 ff ff ff c5 fa 11 4d 84 c5 fa 11 85 74 ff "
                   "ff ff 49 89 f6 48 89 fb 4c 8b 25 ?? ?? ?? ?? 49 8b 04 24 48 89 45 d8 c5 ea 59 05 ?? ?? ?? ?? c5 "
                   "fa 10 0d ?? ?? ?? ?? c5 f2 c2 ca 01 c5 fa 10 15 ?? ?? ?? ?? c5 f0 54 d2 c5 f0 55 c0 c5 f8 56 c2 "
                   "e8 | r0 c5 fa 5e 8d 78 ff ff ff"},
        {0x16f22ce,"90 90 55 48 89 e5 41 57 41 56 41 54 53 48 81 ec 80 00 00 00 c5 fa 11 4d 8c c5 fa 10 0d ?? ?? ?? "
                   "?? c5 fa 11 85 7c ff ff ff c5 ea 59 05 ?? ?? ?? ?? 4c 8b 25 ?? ?? ?? ?? 41 89 d7 c5 fa 11 7d 84 c5 "
                   "fa 11 75 88 c5 fa 11 6d 94 c5 fa 11 65 90 c5 fa 11 5d 80 49 89 f6 48 89 fb c5 f2 c2 ca 01 c5 fa "
                   "10 15 ?? ?? ?? ?? 49 8b 04 24 c5 f0 55 c0 c5 f0 54 d2 48 89 45 d8 c5 f8 56 c2 e8 | r0 c5 fa 5e 4d "
                   "80"}}},
    /* 1.09's movie draw handler (0x16f7bef): the corner (xmm1, xmm2) and size (xmm4, xmm3: the command's
     * +0x8/+0xc, or the viewport's when +0x14 is 0) times viewport width (eax; rax = height << 32 | width)
     * x 1/1920 (ref0) above 1920, stored at [rbp-0x58], -0x5c, -0x60, -0x54. Marks: the compare, the
     * code after the stores. 1.00 has no such step (runtime_render_size.c's movie draw size). */
    [RNC_SITE_MOVIE_SCALE]={"movie draw scale",{
        {0,NULL},
        {0x16f7bab,"c4 c1 7a 10 0f c4 c1 7a 10 57 04 41 83 7f 14 00 48 8b 41 10 c5 f8 57 c0 c5 fa 2a c0 74 17 c4 c1 "
                   "7a 10 67 08 c4 c1 7a 10 5f 0c eb 18 66 0f 1f 84 00 00 00 00 00 48 89 c1 c5 f8 28 e0 48 c1 e9 20 c5 "
                   "fa 2a d9 | 3d 81 07 00 00 7c 3a c5 fa 59 05 r0 c5 fa 59 c9 c5 fa 59 d2 c5 fa 59 e4 c5 fa 59 db c5 "
                   "fa 11 4d a8 c5 fa 11 55 a4 c5 fa 11 65 a0 c5 fa 11 5d ac eb 20 66 66 66 2e 0f 1f 84 00 00 00 00 00 "
                   "c5 fa 11 65 a0 c5 fa 11 5d ac c5 fa 11 55 a4 c5 fa 11 4d a8 | be 04 00 00 00"}}},
    /* The hero camera's update (1.00 0x1bdd90, 1.09 0x1bcca0; rbx the camera): after TurnRates (the
     * call) and its rates in degrees, it asks the camera's takeover (vtable +0xc0; rdi, rsi, xmm2 dt)
     * whether a behaviour drives the camera this frame (the follow while the hero moves and the right
     * stick rests): then the turn below is skipped. Mark: that call (6 bytes). */
    [RNC_SITE_HERO_CAMERA_TAKEOVER]={"hero camera takeover",{
        {0x1bde6e,"e8 ?? ?? ?? ?? c5 fa 10 0d ?? ?? ?? ?? c5 f2 59 45 dc c5 fa 11 45 dc c5 f2 59 4d d8 c5 fa 11 "
                  "4d d8 48 8b 03 48 89 df 4c 89 f6 c5 fa 10 55 d4 | ff 90 c0 00 00 00 84 c0 0f 85 ?? ?? ?? ??"},
        {0x1bcd7e,"e8 ?? ?? ?? ?? c5 fa 10 0d ?? ?? ?? ?? c5 fa 10 55 d4 48 89 df 4c 89 f6 c5 f2 59 45 dc c5 f2 "
                  "59 4d d8 c5 fa 11 45 dc c5 fa 11 4d d8 48 8b 03 | ff 90 c0 00 00 00 84 c0 0f 85 ?? ?? ?? ??"}}},
    /* The hero camera's turn ((camera, dt), from its update when no behaviour took over; the camera
     * of play, of the L2 strafe/aim and of the hero's other stick configs): yaw +0x29c += dt x yaw
     * speed +0x2a4, wrapped, held in [+0x2b4, +0x2b8]; pitch +0x2a0 += dt x pitch speed +0x2a8 within
     * [+0x2ac, +0x2b0] radians (eased back when outside). Mark: its first 5 bytes, push rbp;
     * mov rbp,rsp; push rbx. */
    [RNC_SITE_HERO_CAMERA_TURN]={"hero camera turn",{
        {0x1be600,"| 55 48 89 e5 53 50 c5 f8 28 d8 48 89 fb c5 e2 59 83 a4 02 00 00 c5 fa 58 83 9c 02 00 00 c5 fa "
                  "59 0d ?? ?? ?? ?? c5 f2 58 0d ?? ?? ?? ?? c4 e3 79 0a c9 01 c5 f2 59 0d ?? ?? ?? ?? c5 fa 58 c1 "
                  "c5 fa 5f 83 b4 02 00 00 c5 fa 5d 83 b8 02 00 00 c5 fa 11 83 9c 02 00 00 c5 fa 10 83 a0 02 00 "
                  "00 c5 fa 10 8b ac 02 00 00 c5 f8 2e c1 72 12 c5 fa 10 93 b0 02 00 00 c5 f8 2e c2 0f 86 93 00 "
                  "00 00"},
        {0x1bd4b0,"| 55 48 89 e5 53 50 48 89 fb c5 f8 28 d8 c5 e2 59 83 a4 02 00 00 c5 fa 58 83 9c 02 00 00 c5 fa "
                  "59 0d ?? ?? ?? ?? c5 f2 58 0d ?? ?? ?? ?? c4 e3 79 0a c9 09 c5 f2 59 0d ?? ?? ?? ?? c5 fa 58 c1 "
                  "c5 fa 5f 83 b4 02 00 00 c5 fa 5d 83 b8 02 00 00 c5 fa 11 83 9c 02 00 00 c5 fa 10 83 a0 02 00 "
                  "00 c5 fa 10 8b ac 02 00 00 c5 f8 2e c1 72 12 c5 fa 10 93 b0 02 00 00 c5 f8 2e c2 0f 86 93 00 "
                  "00 00"}}},
    /* The player options' getter (user index -> options; 4 users of 0x60 bytes from ref0 + 0x10):
     * invert camera horizontal at +8, vertical at +9 (the CONTROL page's rows, ApplyOptions ids 6
     * and 0). */
    [RNC_SITE_PLAYER_OPTIONS]={"player options",{
        {0x53a640,"31 c0 83 ff 04 48 63 cf 48 0f 42 c1 48 8d 04 40 48 c1 e0 05 48 8d 0d r0 48 8d 44 01 10 c3"},
        {0x51c090,"48 8d 15 r0 31 c0 83 ff 04 48 63 cf 48 0f 42 c1 48 8d 04 40 48 c1 e0 05 48 8d 44 02 10 c3"}}},
    /* A level load's start (1.00 0x4d9c80, 1.09 0x4c0e50): the level's asset id to
     * RCPS4MacroSystem's current level (ref0 the macro object, ref1 the setter). */
    [RNC_SITE_LEVEL_SET]={"level load start",{
        {0x4d9ca5,"48 89 df e8 ?? ?? ?? ?? 48 8d 3d r0 48 89 c6 e8 r1 48 8d 3d ?? ?? ?? ?? 48 83 c4 08 5b 5d e9"},
        {0x4c0e75,"48 89 df e8 ?? ?? ?? ?? 48 8d 3d r0 48 89 c6 e8 r1 48 8d 3d ?? ?? ?? ?? 48 83 c4 08 5b 5d e9"}}},
    /* ... the setter (1.00 0x4ed610, 1.09 0x4d5630): the LevelEnum stored at macro +0x18. */
    [RNC_SITE_LEVEL_STORE]={"current level store",{
        {0x4ed61e,"44 8b 73 18 48 8d bb e8 00 00 00 e8 ?? ?? ?? ?? 31 c9 48 85 c0 74 02 8b 08 89 4b 18"},
        {0x4d5642,"45 8b 77 18 49 8d bf e8 00 00 00 e8 ?? ?? ?? ?? 45 31 e4 48 85 c0 74 03 44 8b 20 45 39 "
                  "e6 45 89 67 18"}}},
    /* The game mode switch (1.00 0x338d70, 1.09 0x31c170), rbx the game object: the requested
     * mode (+0x140, -1 none) and the current mode object (+0x130) loaded, then "nothing
     * requested" jumps to the current mode's update. Marks: the load, the jump. */
    [RNC_SITE_MODE_SWITCH]={"game mode switch",{
        {0x338d81,"e8 ?? ?? ?? ?? | 48 63 83 40 01 00 00 48 8b bb 30 01 00 00 48 83 f8 ff | 74 3d 4c 8b b4 c3 "
                  "f8 00 00 00"},
        {0x31c181,"e8 ?? ?? ?? ?? | 48 8b 8b 40 01 00 00 48 8b bb 30 01 00 00 48 89 c8 48 c1 e8 20 83 f9 ff "
                  "| 0f 84 ?? ?? ?? ?? 48 63 c9 4c 8b b4 cb f8 00 00 00"}}},
};

/* --- which build ------------------------------------------------------------------------------ */

/* APP_VER "MM.mm" as MM*100+mm, or -1. */
static int app_number(const char *v) {
    if (!v || !(v[0]>='0' && v[0]<='9' && v[1]>='0' && v[1]<='9' && v[2]=='.' && v[3]>='0' && v[3]<='9' &&
                v[4]>='0' && v[4]<='9')) return -1;
    return ((v[0]-'0')*10+(v[1]-'0'))*100+(v[3]-'0')*10+(v[4]-'0');
}
int rnc_build_choose(const char *app_version, const char *sha256, int *exact) {
    *exact=0;
    for (size_t i=0;sha256 && i<sizeof(known_builds)/sizeof(*known_builds);++i)
        if (!strcmp(sha256,known_builds[i].sha256)) { *exact=1; return known_builds[i].build; }
    const int n=app_number(app_version);
    return n>=109 ? RNC_BUILD_109 : RNC_BUILD_100;
}
const char *rnc_build_name(int build) { return build>=0 && build<RNC_BUILDS ? build_names[build] : "?"; }

static int build=RNC_BUILD_100, build_exact;
static char game_version[96]="unknown";
int rnc_build(void) { return build; }
int rnc_build_exact(void) { return build_exact; }
const char *runtime_game_version(void) { return game_version; }

/* The eboot's SHA-256 scripts/prepare.py put in analysis.json beside the image (`out`, 65 bytes). */
static int eboot_sha256(const char *image_path, char *out) {
    char path[4096];
    const char *slash=strrchr(image_path,'/'), *back=strrchr(image_path,'\\');
    if (back>slash) slash=back;
    const int dir=slash ? (int)(slash-image_path)+1 : 0;
    snprintf(path,sizeof(path),"%.*sanalysis.json",dir,image_path);
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    char head[4096];
    const size_t n=fread(head,1,sizeof(head)-1,f);
    fclose(f);
    head[n]=0;
    const char *sha=strstr(head,"\"source_sha256\": \"");
    if (!sha || strspn(sha+18,"0123456789abcdef")<64) return 0;
    memcpy(out,sha+18,64); out[64]=0;
    return 1;
}

/* The game's build: the log's first "Game:" line names it, so a bug report says which one. */
void runtime_game_identify(const char *title_id, const char *app_version, const char *app0, const char *image_path) {
    (void)app0;
    char sha[65]="";
    const int have_sha=eboot_sha256(image_path,sha);
    build=rnc_build_choose(app_version,have_sha ? sha : NULL,&build_exact);
    snprintf(game_version,sizeof(game_version),"%s %s",title_id[0] ? title_id : "?",app_version[0] ? app_version : "?");
    printf("Game: %s version %s, eboot sha256 %s\n",title_id[0] ? title_id : "?",app_version[0] ? app_version : "unknown",
           have_sha ? sha : "unknown");
    if (build_exact) {
        const char *known=build_names[build];
        printf("Game: build %s, one of the two this runner supports (1.00 and 1.09)\n",known);
        if (app_version[0] && app_number(app_version)!=(known[0]-'0')*100+(known[2]-'0')*10+(known[3]-'0'))
            printf("Game: param.sfo says %s but the eboot is %s's: the dump mixes files of two versions\n",app_version,known);
    } else {
        printf("Game %s: not 1.00 or 1.09; using %s handling (features whose code differs are off; errors in "
               "this version are not handled)\n",app_version[0] ? app_version : "of unknown version",build_names[build]);
    }
}

/* --- patterns --------------------------------------------------------------------------------- */

typedef struct {
    unsigned char bytes[512], mask[512];
    size_t length;
    unsigned marks, mark[4];
    struct { int used; unsigned at, tail; } ref[4];
} Pattern;
static int parse(const char *text, Pattern *p) {
    memset(p,0,sizeof(*p));
    for (const char *s=text;*s;) {
        while (*s==' ') ++s;
        if (!*s) break;
        if (*s=='|') {
            if (p->marks==4) return 0;
            p->mark[p->marks++]=(unsigned)p->length; ++s; continue;
        }
        if (p->length+4>sizeof(p->bytes)) return 0;
        if (s[0]=='r' && s[1]>='0' && s[1]<='3') {
            const int k=s[1]-'0';
            p->ref[k].used=1; p->ref[k].at=(unsigned)p->length; s+=2;
            if (*s=='+' && s[1]>='0' && s[1]<='9') { p->ref[k].tail=(unsigned)(s[1]-'0'); s+=2; }
            p->length+=4; /* mask 0 */
            continue;
        }
        if (s[0]=='?' && s[1]=='?') { ++p->length; s+=2; continue; }
        char hex[3]={s[0],s[1],0}, *end;
        const long v=strtol(hex,&end,16);
        if (end!=hex+2) return 0;
        p->bytes[p->length]=(unsigned char)v; p->mask[p->length++]=1; s+=2;
    }
    return p->length>0;
}
static int match_at(const unsigned char *image, uint64_t size, const Pattern *p, uint64_t at) {
    if (at>size || p->length>size-at) return 0;
    for (size_t i=0;i<p->length;++i) if (p->mask[i] && image[at+i]!=p->bytes[i]) return 0;
    return 1;
}
/* Matches of p in the image, up to 2 (the first in *found). */
static int search(const unsigned char *image, uint64_t size, const Pattern *p, uint64_t *found) {
    size_t first=0;
    while (first<p->length && !p->mask[first]) ++first;
    if (first==p->length || size<p->length) return 0;
    int count=0;
    for (uint64_t at=0;at+p->length<=size;++at) {
        const unsigned char *hit=memchr(image+at+first,p->bytes[first],size-at-first);
        if (!hit) break;
        at=(uint64_t)(hit-image)-first;
        if (at+p->length>size) break;
        if (match_at(image,size,p,at)) { if (!count) *found=at; if (++count==2) break; }
    }
    return count;
}
static uint64_t rel_target(const unsigned char *image, uint64_t at, unsigned tail) {
    int32_t d; memcpy(&d,image+at,4);
    return at+4+tail+(uint64_t)(int64_t)d;
}

int rnc_site_match(const unsigned char *image, uint64_t size, int build_index, int exact, const RncSite *site,
                   RncSiteMatch *m, const char **why) {
    memset(m,0,sizeof(*m));
    Pattern p;
    const RncSiteAt *v=&site->at[build_index];
    if (!v->pattern) { *why="not in this build"; return -1; }
    if (!parse(v->pattern,&p)) { *why="bad pattern (runner bug)"; return -1; }
    uint64_t at=v->at;
    if (!match_at(image,size,&p,at)) {
        if (exact) { *why="its code differs"; return -1; }
        const int n=search(image,size,&p,&at);
        if (n!=1) { *why=n ? "its pattern matches more than once" : "its code differs"; return -1; }
    }
    m->at=at; m->build=build_index; m->marks=p.marks;
    for (unsigned i=0;i<p.marks;++i) m->mark[i]=p.mark[i];
    for (int k=0;k<4;++k) if (p.ref[k].used) m->ref[k]=rel_target(image,at+p.ref[k].at,p.ref[k].tail);
    return 0;
}
int rnc_site(const unsigned char *image, uint64_t size, int index, RncSiteMatch *m, const char *who) {
    const char *why="no such site";
    if (index>=0 && index<RNC_SITES && !rnc_site_match(image,size,build,build_exact,&sites[index],m,&why)) return 0;
    printf("%s: %s not found in game %s (%s handling: %s)\n",who,index>=0 && index<RNC_SITES ? sites[index].name : "?",
           game_version,build_names[build],why);
    return -1;
}
const RncSite *rnc_site_table(void) { return sites; }

/* --check-sites: every site in this image, one line each; the count of missing ones. */
int rnc_sites_report(const unsigned char *image, uint64_t size) {
    int missing=0;
    for (int i=0;i<RNC_SITES;++i) {
        RncSiteMatch m;
        const char *why="";
        if (!sites[i].at[build].pattern) { printf("SITE: %s not in this build\n",sites[i].name); continue; }
        if (rnc_site_match(image,size,build,build_exact,&sites[i],&m,&why)) {
            printf("SITE MISSING: %s (%s)\n",sites[i].name,why);
            ++missing;
            continue;
        }
        printf("SITE: %s at 0x%llx",sites[i].name,(unsigned long long)m.at);
        for (int k=0;k<4;++k) if (m.ref[k]) printf(" ref%d 0x%llx",k,(unsigned long long)m.ref[k]);
        putchar('\n');
    }
    printf("Sites: %d of %d found (%s handling%s)\n",RNC_SITES-missing,RNC_SITES,build_names[build],
           build_exact ? "" : ", not an exact build");
    return missing;
}
