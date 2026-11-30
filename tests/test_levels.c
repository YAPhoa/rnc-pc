/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The loading screen's hold (src/runtime_levels.c) on synthetic copies of the game mode switch of
 * both known builds (1.00 and 1.09), from its site's pattern, run here: with the flag set, a
 * pending Gameplay request while the mode is Loading takes the switch's "nothing requested" way
 * (counted) and stays pending; any other request, mode or a clear flag goes the switch's own way;
 * without room for the stub nothing changes. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_levels.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <stdlib.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#if defined(__x86_64__) && !defined(_WIN32)
#define RUN_STUBS 1 /* the switch is run here (SysV x86-64) */
#endif

/* The GPU library's side (gpu rnc_prebuild.cpp): not called by these tests. */
int rnc_gpu_level_load(int level) { (void)level; return 0; }
int rnc_gpu_level_ready(int level) { (void)level; return 1; }

enum { AT=0x1000, SIZE=0x4000 };

#ifdef RUN_STUBS
/* push r14; push rbx; mov rbx,rdi; then the site (its call aimed at a ret), and after the
 * switch's jump "applied": mov eax,1; pop rbx; pop r14; ret. Its jump target: the same with 2. */
static unsigned char *make_switch(int b, uint64_t *entry, unsigned char **stub, unsigned char **data) {
    unsigned char *image=mmap(NULL,SIZE+2*4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(image!=MAP_FAILED);
    memset(image,0xcc,SIZE);
    Pattern p;
    assert(parse(sites[RNC_SITE_MODE_SWITCH].at[b].pattern,&p) && p.marks==2);
    static const unsigned char prologue[]={0x41,0x56,0x53,0x48,0x89,0xfb};
    *entry=AT-sizeof(prologue);
    memcpy(image+*entry,prologue,sizeof(prologue));
    for (size_t i=0;i<p.length;++i) if (p.mask[i]) image[AT+i]=p.bytes[i];
    unsigned char *jump=image+AT+p.mark[1];
    const uint64_t jump_end=AT+p.mark[1]+(jump[0]==0x74 ? 2 : 6), ret=AT+0x200, applied=AT+p.length;
    /* 1.00's short jump keeps the game's distance; 1.09's rel32 is aimed here. */
    const uint64_t none=jump[0]==0x74 ? jump_end+(int8_t)jump[1] : AT+0x300;
    image[ret]=0xc3;
    int32_t rel=(int32_t)(ret-(AT+5));
    memcpy(image+AT+1,&rel,4);
    if (jump[0]!=0x74) { rel=(int32_t)(none-jump_end); memcpy(jump+2,&rel,4); }
    static const unsigned char one[]={0xb8,1,0,0,0,0x5b,0x41,0x5e,0xc3}, two[]={0xb8,2,0,0,0,0x5b,0x41,0x5e,0xc3};
    memcpy(image+applied,one,sizeof(one));
    memcpy(image+none,two,sizeof(two));
    *stub=image+SIZE;
    *data=image+SIZE+4096;
    return image;
}

/* The game object the switch reads: requested +0x140, current +0x138, mode objects +0xf8.. */
static int run(uint64_t entry, unsigned char *image, int32_t requested, int32_t current) {
    static uint64_t game[0x40];
    memset(game,0,sizeof(game));
    memcpy((unsigned char *)game+0x140,&requested,4);
    memcpy((unsigned char *)game+0x138,&current,4);
    int (*fn)(void *)=(int (*)(void *))(void *)(image+entry);
    const int result=fn(game);
    int32_t after;
    memcpy(&after,(unsigned char *)game+0x140,4);
    assert(after==requested); /* the switch above never writes the request */
    return result;
}

static void test_build(int b) {
    uint64_t entry;
    unsigned char *stub, *data;
    unsigned char *image=make_switch(b,&entry,&stub,&data);
    /* Unpatched: Gameplay requested is applied, nothing requested is not. */
    assert(run(entry,image,MODE_GAMEPLAY,MODE_LOADING)==1 && run(entry,image,-1,MODE_LOADING)==2);
    use_build(b,0); /* found by its pattern, not at the game's address */
    RncSiteMatch m;
    assert(!rnc_site(image,SIZE,RNC_SITE_MODE_SWITCH,&m,"test") && m.marks==2 && m.at==AT);
    memset(data,0,8);
    /* No room: nothing written. */
    const unsigned char before=image[AT+m.mark[0]];
    assert(rnc_levels_hold_stub(image,&m,stub,32,data)==0 && image[AT+m.mark[0]]==before);
    assert(rnc_levels_hold_stub(image,&m,stub,4096,data)>0);
    assert(image[AT+m.mark[0]]==0xe9 && image[AT+m.mark[0]+5]==0x90 && image[AT+m.mark[0]+6]==0x90);
    uint32_t held;
    /* Flag clear: as the game's. */
    assert(run(entry,image,MODE_GAMEPLAY,MODE_LOADING)==1 && run(entry,image,-1,MODE_LOADING)==2);
    assert(run(entry,image,2,1)==1);
    /* Flag set: Gameplay from Loading waits (counted); the rest as the game's. */
    data[0]=1;
    assert(run(entry,image,MODE_GAMEPLAY,MODE_LOADING)==2);
    assert(run(entry,image,MODE_GAMEPLAY,MODE_LOADING)==2);
    memcpy(&held,data+4,4);
    assert(held==2);
    assert(run(entry,image,MODE_GAMEPLAY,2)==1 && run(entry,image,5,MODE_LOADING)==1 && run(entry,image,-1,MODE_LOADING)==2);
    memcpy(&held,data+4,4);
    assert(held==2);
    data[0]=0;
    assert(run(entry,image,MODE_GAMEPLAY,MODE_LOADING)==1);
    munmap(image,SIZE+2*4096);
}
#endif

int main(void) {
#ifdef RUN_STUBS
    for (int b=0;b<RNC_BUILDS;++b) test_build(b);
#endif
    puts("levels: ok");
    return 0;
}
