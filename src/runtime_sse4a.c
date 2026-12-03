/* rnc: the game's SSE4a instructions, which only AMD CPUs have (the PS4's Jaguar among them).
 *
 * 1.09's eboot has five INSERTQ (1.00 has none): one in each mode of the CPU vertex skinning
 * (1.09 0x1792220, 0x1792450, 0x17928b0, 0x1793c90), which packs a skinned position's three words
 * with the vertex's other fields, and one at the end of a function returning a 32-bit value
 * (0x17f6455). On an Intel CPU each is an invalid opcode and the game stops at the first. Each
 * becomes an SSE4.1/AVX instruction of the same length that gives the bits the code goes on to use,
 * on every CPU, so one code path runs everywhere. The rewrite keeps instruction bounds, and it runs
 * before the Windows red-zone pass takes its copy of the code (probe.c), so that pass still decodes
 * these functions; the skinning loops keep two floats in the red zone.
 *
 * insertq xA, xB, 48, 0 (dst bits 47:0 = src bits 47:0, 63:48 kept, 127:64 undefined) becomes
 * pblendw xA, xB, 0x07 (words 0-2 from src, the others kept): the skinning reads only the low
 * qword (vpunpcklqdq) and loads the register again for the next vertex. At 0x17f6455,
 * insertq xmm0, xmm1, 16, 16 (dst bits 31:16 = src bits 15:0) is followed by vmovd eax, xmm0 and
 * the return: vpunpcklwd xmm0, xmm0, xmm1 gives the same low dword (word 0 of xmm0, word 0 of
 * xmm1), and a two-byte nop fills the rest. */
#include "runtime.h"
#include <stdio.h>
#include <string.h>

enum { INSERTQ_SITES = 5, INSERTQ_SIZE = 6 };
/* Each site: the instruction and some of the code after it (1.09 only; 1.00 has no SSE4a). */
static const RncSite insertq_sites[INSERTQ_SITES]={
    {"skinning mode 1 insertq",{{0},{0x17923de,"f2 0f 78 d0 30 00 c5 f8 28 e3 c5 d0 59 dc"}}},
    {"skinning mode 2 insertq",{{0},{0x1792691,"f2 0f 78 d3 30 00 c5 d8 58 c9"}}},
    {"skinning mode 3 insertq",{{0},{0x1792be7,"f2 0f 78 d9 30 00 c5"}}},
    {"skinning mode 0 insertq",{{0},{0x1793e3e,"f2 0f 78 d3 30 00 c5 f8 10 1d"}}},
    {"32-bit pack insertq",{{0},{0x17f6455,"f2 0f 78 c1 10 10 c5 f9 7e c0 48 83 c4 68 5b"}}},
};
static const unsigned char replacements[INSERTQ_SITES][INSERTQ_SIZE]={
    {0x66,0x0f,0x3a,0x0e,0xd0,0x07}, /* pblendw xmm2,xmm0,0x07 */
    {0x66,0x0f,0x3a,0x0e,0xd3,0x07}, /* pblendw xmm2,xmm3,0x07 */
    {0x66,0x0f,0x3a,0x0e,0xd9,0x07}, /* pblendw xmm3,xmm1,0x07 */
    {0x66,0x0f,0x3a,0x0e,0xd3,0x07}, /* pblendw xmm2,xmm3,0x07 */
    {0xc5,0xf9,0x61,0xc1,0x66,0x90}, /* vpunpcklwd xmm0,xmm0,xmm1; xchg ax,ax */
};

/* Rewrites each INSERTQ of the eboot (relocated image, still writable) whose site matches; the
 * count rewritten. A site that does not match is left as it is and logged: on an AMD CPU it still
 * runs, on an Intel one it stops the game there. */
int rnc_sse4a_install(unsigned char *image, uint64_t size) {
    int rewritten=0;
    for (int i=0;i<INSERTQ_SITES;++i) {
        if (!insertq_sites[i].at[rnc_build()].pattern) continue;
        RncSiteMatch m;
        const char *why="";
        if (rnc_site_match(image,size,rnc_build(),rnc_build_exact(),&insertq_sites[i],&m,&why)) {
            printf("CPU: %s not found (%s); left as it is\n",insertq_sites[i].name,why);
            continue;
        }
        memcpy(image+m.at,replacements[i],INSERTQ_SIZE);
        ++rewritten;
    }
    if (rewritten) printf("CPU: %d SSE4a instructions rewritten to SSE4.1/AVX\n",rewritten);
    return rewritten;
}
