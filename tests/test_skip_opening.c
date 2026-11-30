/* SPDX-License-Identifier: GPL-2.0-or-later */
/* settings.ini skip_opening (src/runtime_skip_opening.c): /app0/commandline.txt (the update's when
 * it has one) is served with its whole-word -legal blanked out, every other byte as it is; a
 * command line without -legal, or no file, leaves everything alone. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_file.c"
#include "../src/runtime_skip_opening.c"
#include <assert.h>

int32_t *runtime_errno(void) { static int32_t value; return &value; }
int32_t runtime_guest_errno(int host) { return host; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) { (void)table; (void)count; (void)name; return 0; }
void runtime_guest_backtrace(char *out, size_t size, int frames) { (void)frames; if (size) out[0]=0; }
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_end(const char *what, uint64_t start, const char *unit, long long amount) { (void)what; (void)start; (void)unit; (void)amount; }

static const char *game="out/skip-opening-scratch/game", *patch="out/skip-opening-scratch/game-patch";
/* The shipped commandline.txt (CUSA01047 1.00; the 1.09 update has none). */
static const char shipped[]="-archive asset_archive/toc\r\n-warn review\r\n-no_callstacks\r\n-lobby\r\n-pkg\r\n"
                            "-no_callstacks\r\n-awards\r\n-legal\r\n-scaleformspam\r\n-sku na";
static void put(const char *root, const char *text) {
    char path[512];
    snprintf(path,sizeof(path),"%s/commandline.txt",root);
    FILE *f=fopen(path,"wb");
    assert(f);
    fputs(text,f);
    fclose(f);
}
/* What the game reads from /app0/commandline.txt equals `want`. */
static void served(const char *want) {
    char buffer[512];
    const int64_t fd=do_open("/app0/commandline.txt",0,0);
    assert(fd>=3);
    const int64_t n=do_read((int)fd,buffer,sizeof(buffer));
    assert(n==(int64_t)strlen(want) && !memcmp(buffer,want,(size_t)n));
    do_close((int)fd);
}

int main(void) {
    size_t found[8];
    /* whole words only, at either end, after any blank */
    assert(rnc_skip_opening_find(shipped,strlen(shipped),found,8)==1 && found[0]==(size_t)(strstr(shipped,"-legal")-shipped));
    assert(rnc_skip_opening_find("-legal",6,found,8)==1 && found[0]==0);
    assert(rnc_skip_opening_find("-sku na\n-legal",14,found,8)==1 && found[0]==8);
    assert(rnc_skip_opening_find("-pkg\t-legal -awards",19,found,8)==1 && found[0]==5);
    assert(rnc_skip_opening_find("-legal\n-legal",13,found,8)==2 && found[1]==7);
    assert(!rnc_skip_opening_find("-legalese x-legal --legal -lega",31,found,8));

    mkdir("out",0755); mkdir("out/skip-opening-scratch",0755); mkdir(game,0755); mkdir(patch,0755);
    char path[512];
    snprintf(path,sizeof(path),"%s/commandline.txt",game); remove(path);
    snprintf(path,sizeof(path),"%s/commandline.txt",patch); remove(path);
    runtime_file_configure(game,game);
    assert(rnc_skip_opening_install()==-1); /* no file */
    put(game,"-lobby\r\n-legalese\r\n");
    assert(rnc_skip_opening_install()==-1);
    served("-lobby\r\n-legalese\r\n");

    /* the update's file is the one the game opens */
    put(patch,shipped);
    runtime_file_configure_update(patch);
    assert(!rnc_skip_opening_install());
    char want[sizeof(shipped)];
    memcpy(want,shipped,sizeof(shipped));
    memcpy(strstr(want,"-legal"),"      ",6);
    served(want);
    puts("skip opening tests passed");
    return 0;
}
