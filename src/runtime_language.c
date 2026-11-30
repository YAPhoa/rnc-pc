/* rnc: lets the game choose every text language this copy has, with the voices the player chose.
 * The game picks its language once at boot (1.00 0x338a80, 1.09 0x31bea0): the PS4 system
 * language through its table (1.00 0x2c8ec40, 1.09 0x29a2ab0) to one of its own ids,
 * then by the -sku of commandline.txt (the North American dump: na) a mask of the ids it allows,
 * English for any other; the voices then
 * come from a second table (1.00 0x2c8a9f0, 1.09 0x2899610: gb and kr play us, la plays mx). The
 * none/na mask is an immediate, 0x242042 (us fr pt br la). gpu/shim/rnc_languages.cpp found which
 * text languages this copy has (rnc_languages); this widens that mask by them, so
 * the language the runner tells (RncSettings::SystemLanguage) is the one the game shows. The branch
 * takes ids up to 0x15 (`cmp ebx,0x15`); for Simplified and Traditional Chinese (22, 23) its bound
 * becomes the as/cn branches' own 0x17 (1.00 0x338b77, 1.09 0x31bfa2), past which the game already
 * plays English voices (dec ebx; cmp ebx,0x14; ja: voice 1). The European edition (-sku eu) takes
 * the eu branch instead (1.00 0x338b49, 1.09 0x31bf58): its mask 0x11f9fc (gb dk nl fi fr de it no
 * pl pt ru es se tr) and bound 0x14 are widened the same way, so it too shows every language it has
 * rather than British English; it reaches the same voice code as the na branch. The voices are the game's own pairing
 * unless the player chose others (rnc_voice_language): then every entry of the voice table and that
 * English default (`mov eax,1`) become them, so whichever text language the game settles on plays
 * them. Only this function reads the table (1.00 0x338bbf, 1.09 0x31bfdd). The tables are checked
 * too: the runner reasons with copies of them. Anything else leaves the game as it ships and keeps
 * the runner to the North American five with their own voices. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <stdio.h>
#include <string.h>

/* The none/na branch's allow mask: `cmp ebx,0x15; ja english; mov eax,mask` (mark: the imm32); the
 * voice table; the PS4-to-game table; the allowed path's voice default, `mov [r15],ebx; dec ebx;
 * mov eax,1` (mark: the imm32). Its own table, not runtime_sites.c's: only this file uses it. */
enum { LANGUAGE_SITES=5, VOICE_ENTRIES=21 };
static const RncSite language_sites[LANGUAGE_SITES]={
    {"language allow mask",{
        {0x338b28,"83 fb 15 77 5b b8 | 42 20 24 00 0f a3 d8 72 21 eb 4f"},
        {0x31bf88,"83 fb 15 77 41 b8 | 42 20 24 00 eb 24"}}},
    {"voice language table",{
        {0x2c8a9f0,"01 00 00 00 01 00 00 00 03 00 00 00 04 00 00 00 05 00 00 00 06 00 00 00 07 00 00 00 08 00 00 00 "
                   "09 00 00 00 01 00 00 00 0b 00 00 00 0c 00 00 00 0d 00 00 00 0e 00 00 00 0f 00 00 00 10 00 00 00 "
                   "11 00 00 00 12 00 00 00 13 00 00 00 14 00 00 00 11 00 00 00"},
        {0x2899610,"01 00 00 00 01 00 00 00 03 00 00 00 04 00 00 00 05 00 00 00 06 00 00 00 07 00 00 00 08 00 00 00 "
                   "09 00 00 00 01 00 00 00 0b 00 00 00 0c 00 00 00 0d 00 00 00 0e 00 00 00 0f 00 00 00 10 00 00 00 "
                   "11 00 00 00 12 00 00 00 13 00 00 00 14 00 00 00 11 00 00 00"}}},
    {"system language table",{
        {0x2c8ec40,"09 00 00 00 01 00 00 00 06 00 00 00 0f 00 00 00 07 00 00 00 08 00 00 00 04 00 00 00 0d 00 00 00 "
                   "0e 00 00 00 0a 00 00 00 17 00 00 00 16 00 00 00 05 00 00 00 10 00 00 00 03 00 00 00 0b 00 00 00 "
                   "0c 00 00 00 12 00 00 00 02 00 00 00 14 00 00 00 15 00 00 00 13 00 00 00 06 00 00 00"},
        {0x29a2ab0,"09 00 00 00 01 00 00 00 06 00 00 00 0f 00 00 00 07 00 00 00 08 00 00 00 04 00 00 00 0d 00 00 00 "
                   "0e 00 00 00 0a 00 00 00 17 00 00 00 16 00 00 00 05 00 00 00 10 00 00 00 03 00 00 00 0b 00 00 00 "
                   "0c 00 00 00 12 00 00 00 02 00 00 00 14 00 00 00 15 00 00 00 13 00 00 00 06 00 00 00"}}},
    {"voice default",{
        {0x338b58,"41 89 1f ff cb b8 | 01 00 00 00 83 fb 14 76 52 eb 5d"},
        {0x31bfbd,"41 89 1f ff cb b8 | 01 00 00 00 83 fb 14 76 0b eb 16"}}},
    {"eu language allow mask",{
        {0x338b49,"83 fb 14 77 5f b8 | fc f9 11 00 0f a3 d8 73 42"},
        {0x31bf58,"83 fb 14 77 1d b8 | fc f9 11 00 0f a3 d8 72 56"}}},
};
enum { SHIPPED_LANGUAGES=0x242042, CHOOSABLE=0xfffffe /* the game's ids 1-23 */, WIDE_BOUND=0x17 };

/* Widens one branch's allow mask (`cmp ebx,bound; ja; mov eax,mask` at m) by the copy's languages
 * and its id bound to 0x17 when they go past it. */
static void widen(unsigned char *image, const RncSiteMatch *m, const char *branch) {
    unsigned char *imm=image+m->at+m->mark[0], *bound=image+m->at+2;
    uint32_t mask;
    memcpy(&mask,imm,4);
    const uint32_t wide=mask|(rnc_languages()&CHOOSABLE);
    if (wide>>(*bound+1)) {
        *bound=WIDE_BOUND;
        printf("Language: the game's %s choice takes ids up to 0x%x (at 0x%llx)\n",branch,WIDE_BOUND,
               (unsigned long long)(m->at+2));
    }
    if (wide!=mask) {
        memcpy(imm,&wide,4);
        printf("Language: the game's %s choice takes 0x%x (was 0x%x, at 0x%llx)\n",branch,(unsigned)wide,
               (unsigned)mask,(unsigned long long)(m->at+m->mark[0]));
    }
}

/* Widens the game's none/na and eu language masks (relocated image, still writable) by rnc_languages()
 * and gives the game the voices rnc_voice_language() asks for; 0 when done, -1 (nothing changed, the runner
 * kept to the shipped five and their own voices) on code this was not made for. */
int rnc_language_install(unsigned char *image, uint64_t size) {
    RncSiteMatch m[LANGUAGE_SITES];
    for (int i=0;i<LANGUAGE_SITES;++i) {
        const char *why="";
        if (rnc_site_match(image,size,rnc_build(),rnc_build_exact(),&language_sites[i],&m[i],&why)) {
            printf("Language: %s not found (%s); the game's own languages only\n",language_sites[i].name,why);
            rnc_languages_limit(SHIPPED_LANGUAGES);
            return -1;
        }
    }
    widen(image,&m[0],"na");
    widen(image,&m[4],"eu");
    const int voice=rnc_voice_language();
    if (voice>0) {
        const uint32_t v=(uint32_t)voice;
        for (int i=0;i<VOICE_ENTRIES;++i) memcpy(image+m[1].at+4*i,&v,4);
        memcpy(image+m[3].at+m[3].mark[0],&v,4);
        printf("Language: the game plays voice language %d (its table at 0x%llx and default at 0x%llx)\n",voice,
               (unsigned long long)m[1].at,(unsigned long long)(m[3].at+m[3].mark[0]));
    }
    return 0;
}
