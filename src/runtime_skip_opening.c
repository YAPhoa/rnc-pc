/* rnc: settings.ini skip_opening: Ratchet & Clank starts at its main menu (Continue / New Game over
 * the title movie) without the opening.
 *
 * The opening is the front end's boot sequence: the autosave notice and "Sony Computer Entertainment
 * presents" (ui\export\lobby\title.gfx, AS3 TitleMenu, timed by its own tweens and the native
 * delayFunc), then the Insomniac Games logo (movies\front_end_logo, Bink), which the TitleMenu asks
 * for with its "PlayInsomniacLogo" call (Lobby state 2: fade out, play, then the main menu screen
 * with ShowPressToStartScreen, "Press any button", over the looping title movie).
 *
 * The game plays it only when its command line (/app0/commandline.txt, read at 1.00 0xeb24e6) holds
 * -legal: the parser sets a flag (1.00 0x407f1a0 at 0x5e29d2; 1.09 0x3d87ba0 at 0x5cd545) that only
 * the Lobby's start (1.00 0x5133dd, 1.09 0x4f591d: wait for the TitleMenu, or go straight to state 7,
 * the title movie) and the lobby shell's first activation (1.00 0x2d71df, 1.09 0x2c5aaf: the
 * TitleMenu, or the main menu screen, which then shows its menu without "Press any button") read.
 * The shipped commandline.txt has -legal; this serves the file with that word blanked out
 * (runtime_file_overlay), so the game parses the rest as it is and takes its own way in without the
 * opening, the one it takes when the player leaves a game for the front end. The save, profile and settings load as before (their load starts
 * with the Lobby and ends in the Lobby's OnSaveLoadComplete, 1.00 0x5140e0, whichever screen is up). */
#include "runtime.h"
#include <stdio.h>
#include <string.h>

/* The offsets of the whole-word "-legal"s in `text` (at most `max`); their count. Words are what
 * the game's parser splits on: blanks and line ends. */
static int is_blank(char c) { return c==' ' || c=='\t' || c=='\r' || c=='\n' || c=='\v' || c=='\f'; }
int rnc_skip_opening_find(const char *text, size_t size, size_t *found, int max) {
    static const char word[]="-legal";
    const size_t n=sizeof(word)-1;
    int count=0;
    for (size_t i=0;i+n<=size && count<max;++i)
        if (!memcmp(text+i,word,n) && (!i || is_blank(text[i-1])) && (i+n==size || is_blank(text[i+n]) || !text[i+n]))
            found[count++]=i;
    return count;
}

/* Serves /app0/commandline.txt (the file the game will open: the update's, else the dump's) with
 * its -legal blanked out. Call before the game starts. 0 when the opening is off, -1 (the game
 * keeps its opening) when the file is missing or has no -legal. */
int rnc_skip_opening_install(void) {
    static const char guest[]="/app0/commandline.txt", blank[]="      ";
    char path[1024], text[16384]; /* the game reads at most 0x3fff bytes */
    size_t size=0, found[8];
    FILE *f=runtime_file_translate(guest,path,sizeof(path)) ? NULL : fopen(path,"rb");
    if (f) { size=fread(text,1,sizeof(text),f); fclose(f); }
    const int count=f ? rnc_skip_opening_find(text,size,found,(int)(sizeof(found)/sizeof(*found))) : 0;
    if (!count) {
        printf("Skip opening: %s %s; the opening plays\n",guest,f ? "has no -legal" : "cannot be read");
        return -1;
    }
    for (int i=0;i<count;++i)
        if (runtime_file_overlay(guest,(int64_t)found[i],blank,sizeof(blank)-1)) {
            puts("Skip opening: no room for the command line's overlay; the opening plays");
            return -1;
        }
    printf("Skip opening: the game starts at its main menu (%s without -legal)\n",guest);
    return 0;
}
