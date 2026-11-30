/* SPDX-License-Identifier: GPL-2.0-or-later */
/* UI movies (src/runtime_ui_movies.c): an index line is served over its archive range when its
 * group is enabled and the archive holds the original (FNV-1a 64); a disabled group, another
 * archive's bytes, a short movie file and a malformed line leave the game its own bytes.
 * Alternative groups (the prompt sets, rnc_ui_movies_choose): the set is picked when a read covers
 * the movie's first byte and kept for the rest of that movie's reads; a set without the movie, or
 * -1, gives the game's own. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_file.c"
#include "../src/runtime_ui_movies.c"
#include <assert.h>

int32_t *runtime_errno(void) { static int32_t value; return &value; }
int32_t runtime_guest_errno(int host) { return host; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) { (void)table; (void)count; (void)name; return 0; }
void runtime_guest_backtrace(char *out, size_t size, int frames) { (void)frames; if (size) out[0]=0; }
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_end(const char *what, uint64_t start, const char *unit, long long amount) { (void)what; (void)start; (void)unit; (void)amount; }

static const char *root="out/ui-movies-scratch";
static int set; /* the prompt set the alternatives' pick answers */
static int current_set(void) { return set; }
static void write_bytes(const char *name, const unsigned char *data, size_t n) {
    char path[512];
    snprintf(path,sizeof(path),"%s/%s",root,name);
    FILE *f=fopen(path,"wb");
    assert(f && fwrite(data,1,n,f)==n);
    fclose(f);
}
/* Whether a read of `archive` at 100..109 gives the movie's bytes (0xb0+i) or the archive's (i). */
static int served(const char *archive) {
    char guest[128];
    snprintf(guest,sizeof(guest),"/app0/asset_archive/%s",archive);
    const int64_t fd=do_open(guest,0,0);
    assert(fd>=3);
    unsigned char buffer[10];
    assert(do_pread((int)fd,buffer,10,100)==10);
    int movie=1, own=1;
    for (int i=0;i<10;++i) { movie&=buffer[i]==0xb0+i; own&=buffer[i]==100+i; }
    assert(movie || own);
    return movie;
}

int main(void) {
    char path[512];
    mkdir("out",0755); mkdir(root,0755);
    snprintf(path,sizeof(path),"%s/asset_archive",root); mkdir(path,0755);
    snprintf(path,sizeof(path),"%s/movies",root); mkdir(path,0755);
    unsigned char archive[256], movie[10];
    for (int i=0;i<256;++i) archive[i]=(unsigned char)i;
    for (int i=0;i<10;++i) movie[i]=(unsigned char)(0xb0+i);
    const char *names[]={"asset_archive/g00s002","asset_archive/g00s003","asset_archive/g00s004","asset_archive/g00s005"};
    for (int i=0;i<4;++i) write_bytes(names[i],archive,sizeof(archive));
    write_bytes("movies/map.gfx",movie,sizeof(movie));
    write_bytes("movies/short.gfx",movie,4);
    char index[1024];
    const unsigned long long original=(unsigned long long)fnv64(archive+100,10);
    snprintf(index,sizeof(index),
             "ui_rate g00s002 100 10 %016llx map.gfx\n"      /* served */
             "prompts g00s003 100 10 %016llx map.gfx\n"      /* group not enabled */
             "ui_rate g00s004 100 10 %016llx map.gfx\n"      /* the archive is not the original */
             "ui_rate g00s005 100 10 %016llx short.gfx\n"    /* the movie file is short */
             "ui_rate g00s005 100\n"                         /* malformed */
             "ui_rate ../g00s005 100 10 %016llx map.gfx\n",  /* not an archive name */
             original,original,original^1,original,original);
    write_bytes("movies/index.txt",(const unsigned char *)index,strlen(index));
    runtime_file_configure(root,root);
    snprintf(path,sizeof(path),"%s/movies",root);
    assert(rnc_ui_movies_configure(path,root,"other ui_rate")==1);
    assert(served("g00s002") && !served("g00s003") && !served("g00s004") && !served("g00s005"));
    /* No group enabled, or no index: nothing more is served. */
    assert(rnc_ui_movies_configure(path,root,"")==0);
    assert(rnc_ui_movies_configure("out/ui-movies-scratch/none",root,"ui_rate")==0);
    assert(!enabled("ui_rate_x","ui_rate") && !enabled("ui","ui_rate") && enabled(" ui_rate","ui_rate"));

    /* Alternatives: g00s006 has the movie in groups "a" and "b" at 100, "a" only at 200; the
     * hash of g00s007's is wrong. */
    unsigned char variant_b[10];
    for (int i=0;i<10;++i) variant_b[i]=(unsigned char)(0xc0+i);
    write_bytes("asset_archive/g00s006",archive,sizeof(archive));
    write_bytes("asset_archive/g00s007",archive,sizeof(archive));
    write_bytes("movies/b.gfx",variant_b,sizeof(variant_b));
    const unsigned long long second=(unsigned long long)fnv64(archive+200,10);
    snprintf(index,sizeof(index),
             "a g00s006 100 10 %016llx map.gfx\n"
             "b g00s006 100 10 %016llx b.gfx\n"
             "a g00s006 200 10 %016llx map.gfx\n"
             "b g00s007 100 10 %016llx b.gfx\n",  /* not the original */
             original,original,second,original^1);
    write_bytes("movies/index.txt",(const unsigned char *)index,strlen(index));
    static const char *const groups[]={NULL,"a","b"};
    assert(rnc_ui_movies_choose(path,root,groups,3,current_set)==2);
    const int64_t fd=do_open("/app0/asset_archive/g00s006",0,0);
    assert(fd>=3);
    unsigned char buffer[10];
    set=1; /* a: the start of the movie picks it, the rest of it follows */
    assert(do_pread((int)fd,buffer,4,100)==4 && buffer[0]==0xb0 && buffer[3]==0xb3);
    set=2;
    assert(do_pread((int)fd,buffer,6,104)==6 && buffer[0]==0xb4 && buffer[5]==0xb9);
    assert(do_pread((int)fd,buffer,10,100)==10 && buffer[0]==0xc0 && buffer[9]==0xc9); /* b now */
    assert(do_pread((int)fd,buffer,10,200)==10 && buffer[0]==200); /* b has no movie at 200 */
    set=1;
    assert(do_pread((int)fd,buffer,10,200)==10 && buffer[0]==0xb0);
    set=0; /* ps4: the game's own everywhere */
    assert(do_pread((int)fd,buffer,10,100)==10 && buffer[0]==100 && buffer[9]==109);
    assert(do_pread((int)fd,buffer,10,200)==10 && buffer[0]==200);
    set=-1;
    assert(do_pread((int)fd,buffer,10,100)==10 && buffer[0]==100);
    const int64_t other=do_open("/app0/asset_archive/g00s007",0,0);
    set=2;
    assert(other>=3 && do_pread((int)other,buffer,10,100)==10 && buffer[0]==100);

    /* A ps4 group of its own (the main menu's exit entry, "prompts_ps4"): served for set 0, the
     * other sets NULL (button_icons=ps4) give the game's own; a movie without a ps4 variant stays
     * the game's own for set 0. */
    write_bytes("asset_archive/g00s008",archive,sizeof(archive));
    snprintf(index,sizeof(index),
             "p g00s008 100 10 %016llx map.gfx\n"
             "x g00s008 100 10 %016llx b.gfx\n"
             "x g00s008 200 10 %016llx b.gfx\n",
             original,original,second);
    write_bytes("movies/index.txt",(const unsigned char *)index,strlen(index));
    static const char *const ps4_only[]={"p",NULL,NULL};
    assert(rnc_ui_movies_choose(path,root,ps4_only,3,current_set)==1);
    const int64_t menu=do_open("/app0/asset_archive/g00s008",0,0);
    set=0;
    assert(menu>=3 && do_pread((int)menu,buffer,10,100)==10 && buffer[0]==0xb0);
    assert(do_pread((int)menu,buffer,10,200)==10 && buffer[0]==200);
    set=1;
    assert(do_pread((int)menu,buffer,10,100)==10 && buffer[0]==100);
    puts("ui movies tests passed");
    return 0;
}
