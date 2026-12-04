/* SPDX-License-Identifier: GPL-2.0-or-later */
/* R&C button prompt glyphs (src/runtime_prompts.c): ps4 changes nothing; auto finds the glyphs in
 * (fake) guest memory, also one straddling two scan chunks, and rewrites them for the device last
 * used, skipping copies off the texture alignment and memory the game has reused since; the scan
 * reads only resident pages, so a mapped range never touched stays uncommitted. rnc_prompts_set (the
 * set the hint movies are read in): ps4 unless configured; in auto mode the pad connected before
 * any input, then the device last used; a fixed set ignores input. BTN_START's slot in the text, on
 * synthetic images of both builds (the stub run here on the text icon width site): the game's Width
 * until a set other than ps4 shows key_14, then that set's slot width for [BTN_START] alone; the
 * game's while key_14 is not found; ps4 or another build's code leaves the image alone. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_prompts.c"
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <sys/stat.h>
#if defined(__x86_64__) && !defined(_WIN32)
#define RUN_STUBS 1 /* the stub is run here (SysV x86-64) */
#endif
#ifndef _WIN32
#include <sys/mman.h>
#endif

/* Fresh zeroed pages (executable on request), and whether none of [p, p+size) is resident yet. */
static unsigned char *map_pages(size_t size, int exec) {
#ifdef _WIN32
    return VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
#else
    void *p=mmap(NULL,size,PROT_READ|PROT_WRITE|(exec ? PROT_EXEC : 0),MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (p==MAP_FAILED) return NULL;
    /* No transparent huge pages: with THP "always" the kernel merges adjacent mappings, and touching
       one could fault a 2 MiB page that also makes the never-touched one resident. */
    madvise(p,size,MADV_NOHUGEPAGE);
    return p;
#endif
}
static void unmap_pages(unsigned char *p, size_t size) {
#ifdef _WIN32
    (void)size;
    VirtualFree(p,0,MEM_RELEASE);
#else
    munmap(p,size);
#endif
}
static int untouched(const unsigned char *p, size_t size) {
    unsigned char resident[CHUNK/4096];
    for (size_t at=0;at<size;at+=CHUNK) { /* a chunk at a time, as the scan asks */
        resident_pages(p+at,CHUNK,resident,CHUNK/4096,4096);
        for (size_t i=0;i<CHUNK/4096;++i) if (resident[i]) return 0;
    }
    return 1;
}

/* Guest memory: a touched range at GUEST and a mapped one never touched at IDLE. */
#define GUEST UINT64_C(0x2000000000)
#define IDLE UINT64_C(0x3000000000)
#define MEMORY (1u<<20)
static unsigned char *memory, *idle;
static int invalidations;
void runtime_memory_visit_mapped(void (*visit)(uintptr_t, const unsigned char *, uint64_t, void *), void *context) {
    visit(GUEST,memory,MEMORY,context);
    visit(IDLE,idle,MEMORY,context);
}
static unsigned char *host(uintptr_t address) { assert(address>=GUEST && address<GUEST+MEMORY); return memory+(address-GUEST); }
void runtime_memory_read_backing(uintptr_t address, void *data, uint64_t size) { memcpy(data,host(address),size); }
int runtime_memory_write_backing(uintptr_t address, const void *data, uint64_t size) { memcpy(host(address),data,size); return 1; }
void runtime_memory_invalidate(uintptr_t address, uint64_t size) { (void)address; (void)size; ++invalidations; }

static const char *dir="out/prompts-scratch";
static unsigned char sets[BUTTON_ICONS_SETS][KEYS][GLYPH_MAX];
static size_t size_of(int key) { return key==14 ? 2048 : 4096; }
/* Where each key's loaded glyph sits: 256-aligned; key 3 straddles the first 64 KiB chunk. */
static size_t place(int key) { return key==3 ? CHUNK-1024 : UINT64_C(0x20000)+(size_t)key*0x1100; }

static void use(int set) {
    rnc_prompts_input(set);
    pthread_mutex_lock(&lock);
    while (shown!=set) {
        pthread_mutex_unlock(&lock);
        struct timespec pause={0,1000000};
        nanosleep(&pause,NULL);
        pthread_mutex_lock(&lock);
    }
    pthread_mutex_unlock(&lock);
}
static int holds(int key, int set) { return !memcmp(memory+place(key),sets[set][key],size_of(key)); }

/* --- BTN_START's slot ------------------------------------------------------------------------- */
/* A synthetic image of build b: the icon width site at its address inside a function
 * float width(table, entry offset) (push rbp; mov rbp,rsp; push rbx; push r12; sub rsp,0x2500;
 * mov rbx,rdi; mov r12,rsi; vxorps xmm0..; the site; vmovaps xmm0,xmm2; and back), then the stub's
 * page and its data page. */
static const unsigned char width_prologue[]={0x55,0x48,0x89,0xe5,0x53,0x41,0x54,0x48,0x81,0xec,0x00,0x25,0x00,
                                             0x00,0x48,0x89,0xfb,0x49,0x89,0xf4,0xc5,0xf8,0x57,0xc0};
static const unsigned char width_epilogue[]={0xc5,0xf8,0x28,0xc2,0x48,0x81,0xc4,0x00,0x25,0x00,0x00,0x41,0x5c,
                                             0x5b,0x5d,0xc3};
static unsigned char *slot_image;
static uint64_t slot_size, slot_entry;
static void make_slot_image(int b) {
    Pattern p;
    const RncSiteAt *v=&sites[RNC_SITE_ICON_WIDTH].at[b];
    assert(v->pattern && parse(v->pattern,&p));
    if (slot_image) unmap_pages(slot_image,slot_size+2*4096);
    slot_size=(v->at+p.length+sizeof(width_epilogue)+4095)&~(uint64_t)4095;
    slot_image=map_pages(slot_size+2*4096,1);
    assert(slot_image);
    place_site(slot_image,RNC_SITE_ICON_WIDTH,b,NULL);
    slot_entry=v->at-sizeof(width_prologue);
    memcpy(slot_image+slot_entry,width_prologue,sizeof(width_prologue));
    memcpy(slot_image+v->at+p.length,width_epilogue,sizeof(width_epilogue));
}
static int install_slot(void) { return rnc_prompts_install(slot_image,slot_size,slot_image+slot_size,slot_image+slot_size+4096,4096); }

/* IconMap entries as the game keeps them: 0x298 bytes each, name +0xe0, Width +0x360, Height +0x364. */
enum { ENTRY_A, ENTRY_START, ENTRY_STARTX, ENTRIES };
static unsigned char table[ENTRIES*0x298];
static void entry(int n, const char *name, int32_t w, int32_t h) {
    strcpy((char *)table+n*0x298+0xe0,name);
    memcpy(table+n*0x298+0x360,&w,4);
    memcpy(table+n*0x298+0x364,&h,4);
}
#ifdef RUN_STUBS
/* The width the game's code goes on with for entry n (the stub is run where it can be). */
static float width_of(int n) {
    float (*f)(void *, uint64_t);
    void *code=slot_image+slot_entry;
    memcpy(&f,&code,sizeof(code));
    return f(table,(uint64_t)n*0x298);
}
#define WIDTHS(a,start,startx) assert(width_of(ENTRY_A)==(a) && width_of(ENTRY_START)==(start) && width_of(ENTRY_STARTX)==(startx))
#else
#define WIDTHS(a,start,startx) ((void)0)
#endif

/* Auto mode is running: BTN_START's slot follows the set key_14 shows. */
static void test_slot(int b) {
    entry(ENTRY_A,"[BTN_A]",64,64);
    entry(ENTRY_START,"[BTN_START]",64,21);
    entry(ENTRY_STARTX,"[BTN_STARTX]",64,21);
    make_slot_image(b);
    use_build(b,1);
    WIDTHS(64.0f,64.0f,64.0f);
    unsigned char *original=malloc(slot_size);
    assert(original);
    memcpy(original,slot_image,slot_size);
    /* Another build's code: nothing changes. */
    use_build(!b,1);
    assert(install_slot()==-1 && !memcmp(slot_image,original,slot_size));
    use_build(b,1);
    use(BUTTON_ICONS_PS4);
    assert(install_slot()==0);
    const uint64_t at=sites[RNC_SITE_ICON_WIDTH].at[b].at+10; /* the mark: the Width load */
    assert(slot_image[at]==0xe9 && !memcmp(slot_image,original,at) &&
           !memcmp(slot_image+at+10,original+at+10,slot_size-at-10));
    int32_t *word=(int32_t *)(void *)(slot_image+slot_size+4096);
    assert(*word==0);
    WIDTHS(64.0f,64.0f,64.0f);
    use(BUTTON_ICONS_XBOX);
    assert(*word==21);
    WIDTHS(64.0f,21.0f,64.0f);
    use(BUTTON_ICONS_KEYBOARD);
    assert(*word==32);
    WIDTHS(64.0f,32.0f,64.0f);
    use(BUTTON_ICONS_PS4);
    assert(*word==0);
    WIDTHS(64.0f,64.0f,64.0f);
    /* key_14 not in memory: its slot stays the game's. */
    unsigned char saved[2048];
    memcpy(saved,memory+place(14),sizeof(saved));
    memset(memory+place(14),0x33,sizeof(saved));
    use(BUTTON_ICONS_XBOX);
    assert(*word==0);
    WIDTHS(64.0f,64.0f,64.0f);
    memcpy(memory+place(14),saved,sizeof(saved));
    use(BUTTON_ICONS_PS4);
    free(original);
}

int main(void) {
    mkdir("out",0755); mkdir(dir,0755);
    /* Glyph-like data: alike in large parts (transparent corners), different here and there. The
     * xbox set leaves keys 0-4 alone, as the real one keeps the d-pad. */
    for (int set=0;set<BUTTON_ICONS_SETS;++set) {
        char folder[256]; snprintf(folder,sizeof(folder),"%s/%s",dir,set_names[set]); mkdir(folder,0755);
        for (int key=0;key<KEYS;++key) {
            unsigned char *g=sets[set][key];
            for (size_t i=0;i<size_of(key);++i) g[i]=(unsigned char)(i*29u>>4);
            const int variant=set==BUTTON_ICONS_XBOX && key<5 ? BUTTON_ICONS_PS4 : set;
            for (size_t i=512;i<size_of(key);i+=512) g[i]^=(unsigned char)(key*7+variant*0x51+1);
            char path[300]; snprintf(path,sizeof(path),"%s/key_%d.bc7",folder,key);
            FILE *f=fopen(path,"wb"); assert(f); assert(fwrite(g,1,size_of(key),f)==size_of(key)); assert(!fclose(f));
        }
    }
    memory=map_pages(MEMORY,0);
    idle=map_pages(MEMORY,0);
    assert(memory && idle);
    for (size_t i=0;i<MEMORY;++i) memory[i]=(unsigned char)(i*7u);
    for (int key=0;key<KEYS;++key) memcpy(memory+place(key),sets[BUTTON_ICONS_PS4][key],size_of(key));
    const size_t unaligned=0x80040; /* a copy off the 256-byte texture alignment: not a texture */
    memcpy(memory+unaligned,sets[BUTTON_ICONS_PS4][15],size_of(15));

    /* ps4 (or anything unknown) starts nothing. */
    rnc_prompts_configure(dir,"ps4");
    rnc_prompts_configure(dir,"bogus");
    assert(!automatic && rnc_prompts_set()==BUTTON_ICONS_PS4);
    make_slot_image(RNC_BUILD_100); /* ps4: the game's code stays */
    use_build(RNC_BUILD_100,1);
    unsigned char *before=malloc(slot_size);
    assert(before);
    memcpy(before,slot_image,slot_size);
    assert(install_slot()==-1 && !memcmp(slot_image,before,slot_size));
    free(before);

    rnc_prompts_configure(dir,"auto");
    assert(automatic && probe_offset+8<=2048);
    assert(rnc_prompts_set()==BUTTON_ICONS_PS4); /* the game's own until another device is pressed */
    use(BUTTON_ICONS_XBOX);                      /* an Xbox pad's button */
    assert(rnc_prompts_set()==BUTTON_ICONS_XBOX);
    for (int key=0;key<KEYS;++key) assert(holds(key,BUTTON_ICONS_XBOX) && glyphs[key].copy_count==1);
    assert(invalidations==KEYS-5); /* the d-pad already held the xbox bytes */
    assert(!memcmp(memory+unaligned,sets[BUTTON_ICONS_PS4][15],size_of(15)));
    /* The scan read no page of the range never touched. */
    assert(untouched(idle,MEMORY));

    /* The game reused key 16's memory: that copy is left alone, the others switch. */
    memset(memory+place(16),0x5a,size_of(16));
    invalidations=0;
    use(BUTTON_ICONS_KEYBOARD);
    for (int key=0;key<KEYS;++key) if (key!=16) assert(holds(key,BUTTON_ICONS_KEYBOARD));
    assert(rnc_prompts_set()==BUTTON_ICONS_KEYBOARD);
    assert(memory[place(16)]==0x5a && invalidations==KEYS-1);

    use(BUTTON_ICONS_PS4);
    for (int key=0;key<KEYS;++key) if (key!=16) assert(holds(key,BUTTON_ICONS_PS4));
    assert(rnc_prompts_set()==BUTTON_ICONS_PS4);
    for (int b=0;b<RNC_BUILDS;++b) test_slot(b);

    /* A fixed set (no glyph files here: the movies follow it all the same) ignores input. */
    rnc_prompts_configure("out/prompts-scratch/none","xbox");
    assert(!automatic && rnc_prompts_set()==BUTTON_ICONS_XBOX);
    rnc_prompts_input(BUTTON_ICONS_KEYBOARD);
    assert(rnc_prompts_set()==BUTTON_ICONS_XBOX);
    puts("prompts tests passed");
    return 0;
}
