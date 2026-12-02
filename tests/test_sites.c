/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The site table and the game's build (src/runtime_sites.c), with no game dump: which handling a
 * version gets, the pattern syntax, where a site is found in an exact and in an unknown build, and
 * that every site of each known build is found where the table says from its own pattern. */
#define _GNU_SOURCE
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_sites.c"
#include "site_image.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#ifdef _WIN32
#include <direct.h>
#endif

static void test_build_choice(void) {
    int exact=-1;
    /* The two known eboots, whatever param.sfo says. */
    assert(rnc_build_choose("01.00",known_builds[0].sha256,&exact)==RNC_BUILD_100 && exact==1);
    assert(rnc_build_choose("01.09",known_builds[1].sha256,&exact)==RNC_BUILD_109 && exact==1);
    assert(rnc_build_choose("01.05",known_builds[1].sha256,&exact)==RNC_BUILD_109 && exact==1);
    /* Other builds by APP_VER: 1.01-1.08 as 1.00, 1.09 and later as 1.09. */
    const struct { const char *version; int build; } fallbacks[]={
        {"01.00",RNC_BUILD_100},{"01.01",RNC_BUILD_100},{"01.04",RNC_BUILD_100},{"01.06",RNC_BUILD_100},
        {"01.08",RNC_BUILD_100},{"01.09",RNC_BUILD_109},{"01.10",RNC_BUILD_109},{"02.00",RNC_BUILD_109},
        {"",RNC_BUILD_100},{NULL,RNC_BUILD_100},{"1.9",RNC_BUILD_100},{"xx.yy",RNC_BUILD_100},
    };
    for (size_t i=0;i<sizeof(fallbacks)/sizeof(*fallbacks);++i) {
        assert(rnc_build_choose(fallbacks[i].version,"0000",&exact)==fallbacks[i].build && exact==0);
        assert(rnc_build_choose(fallbacks[i].version,NULL,&exact)==fallbacks[i].build && exact==0);
    }
    assert(app_number("01.09")==109 && app_number("12.34")==1234 && app_number("1.09")==-1);
    assert(!strcmp(rnc_build_name(RNC_BUILD_100),"1.00") && !strcmp(rnc_build_name(RNC_BUILD_109),"1.09"));
    assert(!strcmp(rnc_build_name(7),"?"));
}

static void test_patterns(void) {
    Pattern p;
    assert(parse("c7 43 | 24 ?? r0 e8 r1+1 | 90",&p));
    assert(p.length==14 && p.marks==2 && p.mark[0]==2 && p.mark[1]==13);
    assert(p.bytes[0]==0xc7 && p.mask[0] && !p.mask[3] && !p.mask[4] && !p.mask[7] && p.bytes[8]==0xe8 && p.mask[8]);
    assert(p.ref[0].used && p.ref[0].at==4 && p.ref[0].tail==0 && p.ref[1].used && p.ref[1].at==9 && p.ref[1].tail==1);
    assert(!p.ref[2].used);
    assert(!parse("",&p) && !parse("zz",&p) && !parse("| | | | |",&p) && !parse("c",&p));
    /* Every table pattern parses; each build either has one or knows it has no such code. */
    for (int i=0;i<RNC_SITES;++i) {
        assert(sites[i].name);
        for (int b=0;b<RNC_BUILDS;++b) assert(!sites[i].at[b].pattern || parse(sites[i].at[b].pattern,&p));
        assert(sites[i].at[RNC_BUILD_109].pattern); /* every site is mapped in 1.09 */
    }
    assert(!sites[RNC_SITE_DISPLAY_RESOLUTION].at[RNC_BUILD_100].pattern); /* 1.09 only */
}

/* Each build's sites, placed at their table addresses, are found there with their refs; none is
 * found in the other build's image at its own address. */
static void test_table(int b) {
    const uint64_t size=site_image_size(b)+0x100000;
    unsigned char *image=calloc(1,size);
    assert(image);
    use_build(b,1);
    const uint64_t targets[4]={0x100,0x200,0x300,0x400};
    for (int i=0;i<RNC_SITES;++i) if (sites[i].at[b].pattern) place_site(image,i,b,targets);
    for (int i=0;i<RNC_SITES;++i) {
        RncSiteMatch m;
        if (!sites[i].at[b].pattern) {
            const char *why="";
            assert(rnc_site_match(image,size,b,1,&sites[i],&m,&why)==-1 && !strcmp(why,"not in this build"));
            continue;
        }
        assert(!rnc_site(image,size,i,&m,"test") && m.at==sites[i].at[b].at && m.build==b);
        Pattern p; parse(sites[i].at[b].pattern,&p);
        assert(m.marks==p.marks);
        for (int k=0;k<4;++k) assert(m.ref[k]==(p.ref[k].used ? targets[k] : 0));
    }
    assert(rnc_sites_report(image,size)==0);
    /* Truncated: the last site cannot be read past the end. */
    RncSiteMatch m;
    const RncSite *last=&sites[RNC_SITE_HEAP_BUDGET];
    const char *why="";
    assert(rnc_site_match(image,last->at[b].at+4,b,1,last,&m,&why)==-1);
    free(image);
}

/* An unknown build: a site that moved is found by a search, but only when it is there once; an
 * exact build looks only at the table's address. */
static void test_search(void) {
    const RncSite *site=&sites[RNC_SITE_UI_TICK];
    const uint64_t size=0x10000, targets[4]={0x8000};
    unsigned char *image=calloc(1,size);
    assert(image);
    RncSiteMatch m;
    const char *why="";
    const uint64_t at=place_site_at(image,RNC_SITE_UI_TICK,RNC_BUILD_109,0x1234,targets);
    assert(rnc_site_match(image,size,RNC_BUILD_109,1,site,&m,&why)==-1 && !strcmp(why,"its code differs"));
    assert(rnc_site_match(image,size,RNC_BUILD_109,0,site,&m,&why)==0 && m.at==at && m.ref[0]==0x8000);
    assert(rnc_site_match(image,size,RNC_BUILD_100,0,site,&m,&why)==-1); /* 1.00's code is not there */
    place_site_at(image,RNC_SITE_UI_TICK,RNC_BUILD_109,0x4000,targets);
    assert(rnc_site_match(image,size,RNC_BUILD_109,0,site,&m,&why)==-1 && !strcmp(why,"its pattern matches more than once"));
    free(image);
    /* rnc_site logs the site and the build's handling when it fails. */
    image=calloc(1,size);
    assert(image);
    use_build(RNC_BUILD_100,0);
    assert(rnc_site(image,size,RNC_SITE_PACER,&m,"test")==-1);
    assert(rnc_site(image,size,RNC_SITES,&m,"test")==-1 && rnc_site(image,size,-1,&m,"test")==-1);
    free(image);
}

static void test_identify(void) {
#ifdef _WIN32
    char dir[]="out/rnc-sites-scratch"; /* no mkdtemp: a fixed folder, emptied below */
    assert(!_mkdir(dir) || errno==EEXIST);
#else
    char dir[]="/tmp/rnc-sites-XXXXXX";
    assert(mkdtemp(dir));
#endif
    char path[256], image[256];
    snprintf(path,sizeof(path),"%s/analysis.json",dir);
    snprintf(image,sizeof(image),"%s/boot-linked.bin",dir);
    FILE *f=fopen(path,"w");
    assert(f);
    fprintf(f,"{\n  \"source_sha256\": \"%s\",\n  \"source_bytes\": 1\n}\n",known_builds[1].sha256);
    fclose(f);
    runtime_game_identify("CUSA01047","01.09",dir,image);
    assert(rnc_build()==RNC_BUILD_109 && rnc_build_exact() && !strcmp(runtime_game_version(),"CUSA01047 01.09"));
    f=fopen(path,"w");
    assert(f);
    fprintf(f,"{\n  \"source_sha256\": \"%064d\"\n}\n",0);
    fclose(f);
    runtime_game_identify("CUSA01047","01.04",dir,image);
    assert(rnc_build()==RNC_BUILD_100 && !rnc_build_exact());
    runtime_game_identify("CUSA01047","01.10",dir,image);
    assert(rnc_build()==RNC_BUILD_109 && !rnc_build_exact());
    remove(path);
    runtime_game_identify("","",dir,image); /* no analysis.json, no param.sfo values */
    assert(rnc_build()==RNC_BUILD_100 && !rnc_build_exact() && !strcmp(runtime_game_version(),"? ?"));
    remove(dir);
}

int main(void) {
    test_build_choice();
    test_patterns();
    test_table(RNC_BUILD_100);
    test_table(RNC_BUILD_109);
    test_search();
    test_identify();
    puts("sites: ok");
    return 0;
}
