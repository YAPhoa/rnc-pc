/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Byte ranges of game files served from memory (src/runtime_file.c runtime_file_overlay): reads
 * and preads that overlap a range see its bytes, whatever their offset and size; other files,
 * names that only end like the archive and files opened before the overlay keep theirs. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_file.c"
#include <assert.h>

int32_t *runtime_errno(void) { static int32_t value; return &value; }
int32_t runtime_guest_errno(int host) { return host; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) { (void)table; (void)count; (void)name; return 0; }
void runtime_guest_backtrace(char *out, size_t size, int frames) { (void)frames; if (size) out[0]=0; }
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_end(const char *what, uint64_t start, const char *unit, long long amount) { (void)what; (void)start; (void)unit; (void)amount; }

static const char *root="out/file-overlay-scratch";
static void write_file(const char *name) {
    char path[512];
    snprintf(path,sizeof(path),"%s/%s",root,name);
    FILE *f=fopen(path,"wb");
    assert(f);
    for (int i=0;i<256;++i) fputc(i,f);
    fclose(f);
}
/* Byte i of the file: i, or 0xa0+(i-100) inside the overlay at 100..119. */
static int expected(int64_t i, int overlaid) { return overlaid && i>=100 && i<120 ? 0xa0+(int)(i-100) : (int)i; }

int main(void) {
    char path[512];
    mkdir("out",0755); mkdir(root,0755);
    snprintf(path,sizeof(path),"%s/asset_archive",root); mkdir(path,0755);
    write_file("asset_archive/g00s002");
    write_file("asset_archive/xg00s002");
    write_file("other");
    runtime_file_configure(root,root);
    const int64_t early=do_open("/app0/asset_archive/g00s002",0,0);
    assert(early>=3);

    unsigned char overlay[20];
    for (int i=0;i<20;++i) overlay[i]=(unsigned char)(0xa0+i);
    assert(!runtime_file_overlay("asset_archive/g00s002",100,overlay,sizeof(overlay)));

    const int64_t fd=do_open("/app0/asset_archive/g00s002",0,0), lookalike=do_open("/app0/asset_archive/xg00s002",0,0),
                  other=do_open("/app0/other",0,0);
    assert(fd>=3 && lookalike>=3 && other>=3);
    unsigned char buffer[256];
    /* preads before, across both ends, inside and after the range */
    const int64_t spans[][2]={{0,50},{90,20},{110,20},{104,8},{90,40},{120,30},{0,256}};
    for (size_t s=0;s<sizeof(spans)/sizeof(*spans);++s) {
        memset(buffer,0xee,sizeof(buffer));
        assert(do_pread((int)fd,buffer,(uint64_t)spans[s][1],spans[s][0])==spans[s][1]);
        for (int64_t i=0;i<spans[s][1];++i) assert(buffer[i]==expected(spans[s][0]+i,1));
    }
    /* sequential reads take their offset from the file position */
    assert(do_lseek((int)fd,95,SEEK_SET)==95);
    assert(do_read((int)fd,buffer,10)==10 && do_read((int)fd,buffer+10,30)==30);
    for (int i=0;i<40;++i) assert(buffer[i]==expected(95+i,1));
    /* a read past the end returns what is there */
    assert(do_pread((int)fd,buffer,64,240)==16);
    for (int i=0;i<16;++i) assert(buffer[i]==expected(240+i,1));
    /* the rest keep their bytes */
    const int64_t untouched[]={lookalike,other,early};
    for (size_t k=0;k<3;++k) {
        assert(do_pread((int)untouched[k],buffer,256,0)==256);
        for (int i=0;i<256;++i) assert(buffer[i]==expected(i,0));
    }
    puts("file overlay tests passed");
    return 0;
}
