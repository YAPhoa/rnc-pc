/* SPDX-License-Identifier: GPL-2.0-or-later */
/* /app0 with a game update (src/runtime_file.c runtime_file_configure_update): the PS4's merged
 * view of the dump and the patch. A file the update has opens there; every other one in the dump;
 * a folder both have lists both (each name once); a folder only the update has opens there; the
 * user's folders and paths outside /app0 never look in the update. */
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

static const char *base="out/app0-update-scratch/game", *patch="out/app0-update-scratch/game-patch";
static void put(const char *root, const char *name, const char *text) {
    char path[512];
    snprintf(path,sizeof(path),"%s/%s",root,name);
    FILE *f=fopen(path,"wb");
    assert(f);
    fputs(text,f);
    fclose(f);
}
static void folder(const char *root, const char *name) {
    char path[512];
    snprintf(path,sizeof(path),"%s/%s",root,name);
    mkdir(path,0755);
}
/* The text of a guest file, "" when it does not open. */
static const char *read_guest(const char *guest) {
    static char text[64];
    text[0]=0;
    const int64_t fd=do_open(guest,0,0);
    if (fd<0) return text;
    const int64_t n=do_read((int)fd,text,sizeof(text)-1);
    text[n>0 ? n : 0]=0;
    do_close((int)fd);
    return text;
}
/* The names a guest folder lists, sorted, joined by spaces. */
static const char *list_guest(const char *guest) {
    static char out[256];
    char names[16][32], buffer[1024];
    int count=0;
    out[0]=0;
    const int64_t fd=do_open(guest,0x20000,0);
    assert(fd>=3);
    int64_t base_pos=0, n;
    while ((n=do_getdents((int)fd,buffer,sizeof(buffer),&base_pos))>0)
        for (int64_t at=0;at<n;) {
            uint16_t reclen; memcpy(&reclen,buffer+at+4,2);
            const int length=(unsigned char)buffer[at+7];
            if (strncmp(buffer+at+8,".",(size_t)length) && strncmp(buffer+at+8,"..",(size_t)length) && count<16)
                snprintf(names[count++],32,"%.*s",length,buffer+at+8);
            at+=reclen;
        }
    do_close((int)fd);
    for (int i=0;i<count;++i)
        for (int k=i+1;k<count;++k)
            if (strcmp(names[k],names[i])<0) { char t[32]; memcpy(t,names[i],32); memcpy(names[i],names[k],32); memcpy(names[k],t,32); }
    for (int i=0;i<count;++i) { strcat(out,i ? " " : ""); strcat(out,names[i]); }
    return out;
}

int main(void) {
    mkdir("out",0755); mkdir("out/app0-update-scratch",0755);
    mkdir(base,0755); mkdir(patch,0755);
    folder(base,"asset_archive"); folder(base,"sce_sys"); folder(base,"sce_module");
    folder(patch,"asset_archive"); folder(patch,"sce_sys"); folder(patch,"sce_module"); folder(patch,"extra");
    put(base,"eboot.bin","base eboot"); put(patch,"eboot.bin","patch eboot");
    put(base,"asset_archive/toc","base toc"); put(patch,"asset_archive/toc","patch toc");
    put(base,"asset_archive/g00s000","base archive"); put(patch,"asset_archive/p000035","patch archive");
    put(base,"sce_sys/param.sfo","base sfo"); put(patch,"sce_sys/param.sfo","patch sfo");
    put(base,"sce_module/libc.prx","base libc"); put(patch,"sce_module/libSceNpToolkit.prx","patch toolkit");
    put(patch,"extra/only","patch only");

    /* Without the update: the dump alone. */
    runtime_file_configure(base,"out/app0-update-scratch/user");
    assert(!strcmp(read_guest("/app0/eboot.bin"),"base eboot"));
    assert(!strcmp(read_guest("/app0/asset_archive/p000035"),""));
    assert(!strcmp(list_guest("/app0/asset_archive"),"g00s000 toc"));

    runtime_file_configure_update(patch);
    assert(!strcmp(read_guest("/app0/eboot.bin"),"patch eboot"));
    assert(!strcmp(read_guest("/app0/asset_archive/toc"),"patch toc"));
    assert(!strcmp(read_guest("/app0/asset_archive/g00s000"),"base archive"));
    assert(!strcmp(read_guest("/app0/asset_archive/p000035"),"patch archive"));
    assert(!strcmp(read_guest("asset_archive/p000035"),"patch archive")); /* relative: /app0 */
    assert(!strcmp(read_guest("/hostapp/sce_sys/param.sfo"),"patch sfo"));
    assert(!strcmp(read_guest("/app0/sce_module/libc.prx"),"base libc"));
    assert(!strcmp(read_guest("/app0/extra/only"),"patch only"));
    assert(!strcmp(list_guest("/app0/asset_archive"),"g00s000 p000035 toc"));
    assert(!strcmp(list_guest("/app0/sce_module"),"libSceNpToolkit.prx libc.prx"));
    assert(!strcmp(list_guest("/app0/extra"),"only"));
    assert(!strcmp(list_guest("/app0"),"asset_archive eboot.bin extra sce_module sce_sys"));
    char host[1024];
    assert(!translate("/app0/sce_sys/param.sfo",host,sizeof(host)) && strstr(host,"game-patch/sce_sys/param.sfo"));
    assert(!translate("/app0/sce_sys",host,sizeof(host)) && !strstr(host,"game-patch")); /* a folder of both */
    assert(!translate("/app0/missing",host,sizeof(host)) && !strstr(host,"game-patch"));
    GuestStat st;
    assert(!do_stat("/app0/asset_archive/p000035",&st) && st.size==13);
    assert(do_stat("/app0/asset_archive/p000099",&st)==-ENOENT);
    /* The game root stays read-only, and the user's folders never look in the update. */
    assert(do_open("/app0/asset_archive/toc",1,0)==-EROFS);
    assert(!translate("/temp0/eboot.bin",host,sizeof(host)) && !strstr(host,"game-patch"));
    puts("app0 update: ok");
    return 0;
}
