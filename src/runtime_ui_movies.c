/* rnc: Scaleform UI movies rewritten by scripts/rnc_ui_movies.py (run.py prepare), served in place of
 * the asset archive's bytes (runtime_file_overlay).
 *
 * The game reads each movie from an archive (asset_archive/g00sNNN) at the offset and size of its
 * layout.csv row, so a rewritten movie keeps the exact size and is served over that byte range.
 * <dir>/index.txt has one line per movie: group, archive, offset, size, FNV-1a 64 of the original
 * bytes (hex) and the file name in <dir>. A movie is served when its group is enabled and the
 * archive in the game folder still holds the original: another dump, or a missing or short file,
 * leaves the game its own movie. Groups: "ui_rate" (the level map on elapsed time for frame rates
 * other than 30, runtime_frame_rate.c), "display_page" (the Options menu's Display page), "layout"
 * (the Extras menu's labels centred, scripts/rnc_extras_menu.py) and "prompts" (the menu and HUD hint movies with every button prompt set, PlayStation, Xbox and
 * keyboard, each glyph showing the set the runner reports while it is on screen,
 * scripts/rnc_prompt_movies.py; the main menu also has the runner's exit entry,
 * scripts/rnc_main_menu.py). An image prepared before those has one variant per set instead
 * ("prompts_ps4" / "prompts_xbox" / "prompts_keyboard"), served together by rnc_ui_movies_choose:
 * the set is picked each time the game reads the movie. */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv64(const unsigned char *p, size_t n) {
    uint64_t h=UINT64_C(0xcbf29ce484222325);
    for (size_t i=0;i<n;++i) h=(h^p[i])*UINT64_C(0x100000001b3);
    return h;
}
/* `size` bytes of `path` from `offset` (malloc'd), or NULL. */
static unsigned char *read_range(const char *path, uint64_t offset, uint64_t size) {
    FILE *f=fopen(path,"rb");
    if (!f) return NULL;
    unsigned char *data=malloc(size ? size : 1);
#ifdef _WIN32
    int ok=data && !_fseeki64(f,(long long)offset,SEEK_SET) && fread(data,1,size,f)==size;
#else
    int ok=data && !fseeko(f,(off_t)offset,SEEK_SET) && fread(data,1,size,f)==size;
#endif
    fclose(f);
    if (!ok) { free(data); return NULL; }
    return data;
}
/* Whether `group` is one of the space-separated `groups`. */
static int enabled(const char *groups, const char *group) {
    const size_t n=strlen(group);
    for (const char *p=groups; p && *p;) {
        while (*p==' ') ++p;
        const char *end=strchr(p,' ');
        const size_t m=end ? (size_t)(end-p) : strlen(p);
        if (m==n && !strncmp(p,group,n)) return 1;
        p=end;
    }
    return 0;
}

/* An index line whose movie is served: the movie's bytes and where they go. */
typedef struct { char group[64], archive[64], name[256]; unsigned long long offset, size; unsigned char *data; } Movie;
#define MAX_MOVIES 64

/* The movies of `dir`/index.txt that `want` takes (by group) and whose archive in `app0`/asset_archive
 * (with a game update: the merged view) holds the original bytes, at most MAX_MOVIES. Logs the
 * others. */
static int load(const char *dir, const char *app0, int (*want)(const char *group, const void *context),
                const void *context, Movie *out) {
    char path[1024];
    snprintf(path,sizeof(path),"%s/index.txt",dir);
    FILE *index=fopen(path,"r");
    if (!index) {
        printf("UI movies: no %s (python run.py prepare); the game's own movies\n",path);
        return 0;
    }
    int count=0;
    char line[512];
    while (fgets(line,sizeof(line),index) && count<MAX_MOVIES) {
        Movie *m=&out[count];
        char hash[17];
        if (sscanf(line,"%63s %63s %llu %llu %16s %255s",m->group,m->archive,&m->offset,&m->size,hash,m->name)!=6) continue;
        if (!want(m->group,context) || strchr(m->archive,'/') || strchr(m->archive,'\\') || strstr(m->name,"..")) continue;
        char movie[1024], source[1024];
        snprintf(movie,sizeof(movie),"%s/%s",dir,m->name);
        snprintf(source,sizeof(source),"/app0/asset_archive/%s",m->archive); /* rnc: the update's, if it has it */
        if (runtime_file_translate(source,source,sizeof(source))) snprintf(source,sizeof(source),"%s/asset_archive/%s",app0,m->archive);
        unsigned char *data=read_range(movie,0,m->size), *original=read_range(source,m->offset,m->size);
        char expected[17];
        if (original) snprintf(expected,sizeof(expected),"%016llx",(unsigned long long)fnv64(original,m->size));
        if (!data || !original) printf("UI movies: %s: %s unreadable; the game's own\n",m->name,data ? source : movie);
        else if (strcmp(expected,hash)) printf("UI movies: %s: %s is not the movie it was made from; the game's own\n",m->name,m->archive);
        else { m->data=data; data=NULL; ++count; }
        free(data);
        free(original);
    }
    fclose(index);
    return count;
}
static int in_list(const char *group, const void *groups) { return enabled(groups,group); }

/* Serves the movies of `dir`/index.txt whose group is in `groups` (space-separated) and whose
 * archive in `app0`/asset_archive (with a game update: the merged view) holds the original bytes.
 * Returns how many are served. */
int rnc_ui_movies_configure(const char *dir, const char *app0, const char *groups) {
    if (!groups || !*groups) return 0;
    static Movie movies[MAX_MOVIES];
    const int count=load(dir,app0,in_list,groups,movies);
    int served=0;
    for (int i=0;i<count;++i) {
        Movie *m=&movies[i];
        char suffix[80];
        snprintf(suffix,sizeof(suffix),"asset_archive/%s",m->archive);
        if (runtime_file_overlay(suffix,(int64_t)m->offset,m->data,m->size)) printf("UI movies: %s: no room; the game's own\n",m->name);
        else { printf("UI movies: %s served for %s\n",m->name,m->group); ++served; }
        free(m->data);
    }
    return served;
}

typedef struct { const char *const *groups; int count; } Choice;
static int choice_of(const char *group, const Choice *c) {
    for (int i=0;i<c->count;++i) if (c->groups[i] && *c->groups[i] && !strcmp(group,c->groups[i])) return i;
    return -1;
}
static int in_choice(const char *group, const void *choice) { return choice_of(group,choice)>=0; }

/* The alternative movies served (rnc_ui_movies_choose): each range's name and groups, for the log of
 * each pick. */
#define MAX_CHOICES 32
static struct { char suffix[80], name[256]; int64_t offset; unsigned present; } choices[MAX_CHOICES];
static int choice_count;
static const char *const *choice_groups;
static int (*choice_user)(void);

/* The pick when the game reads a movie: the user's, logged. */
static int pick(const char *suffix, int64_t offset) {
    const int v=choice_user();
    for (int i=0;i<choice_count;++i)
        if (choices[i].offset==offset && !strcmp(choices[i].suffix,suffix))
            printf("UI movies: %s read: %s\n",choices[i].name,v>=0 && (choices[i].present>>v & 1) ? choice_groups[v] : "the game's own");
    return v;
}

/* Serves the movies of `count` (at most 4) alternative groups: a movie of several of them is one
 * range whose bytes `choose` picks when the game reads the movie (an index into `groups`, or -1 for
 * the game's own; a group without that movie also leaves the game its own). NULL or "" groups
 * never match. Each pick is logged ("UI movies: <file> read: <group>"). Returns how many movies
 * (ranges) are served. */
int rnc_ui_movies_choose(const char *dir, const char *app0, const char *const *groups, int count, int (*choose)(void)) {
    const Choice choice={groups,count};
    choice_groups=groups;
    choice_user=choose;
    static Movie movies[MAX_MOVIES];
    const int found=count>0 && count<=4 ? load(dir,app0,in_choice,&choice,movies) : 0;
    int served=0;
    for (int i=0;i<found;++i) {
        Movie *m=&movies[i];
        if (!m->data) continue; /* taken into an earlier range */
        const void *variants[4]={0};
        char names[512]="";
        for (int k=i;k<found;++k) {
            Movie *o=&movies[k];
            if (!o->data || strcmp(o->archive,m->archive) || o->offset!=m->offset || o->size!=m->size) continue;
            const int v=choice_of(o->group,&choice);
            if (variants[v]) continue;
            variants[v]=o->data;
            snprintf(names+strlen(names),sizeof(names)-strlen(names),"%s%s",*names ? " " : "",o->group);
        }
        char suffix[80];
        snprintf(suffix,sizeof(suffix),"asset_archive/%s",m->archive);
        if (choice_count==MAX_CHOICES || runtime_file_overlay_choice(suffix,(int64_t)m->offset,m->size,variants,count,pick))
            printf("UI movies: %s: no room; the game's own\n",m->name);
        else {
            snprintf(choices[choice_count].suffix,sizeof(choices[0].suffix),"%s",suffix);
            snprintf(choices[choice_count].name,sizeof(choices[0].name),"%s",m->name);
            choices[choice_count].present=0;
            for (int v=0;v<count;++v) choices[choice_count].present|=(unsigned)(variants[v]!=NULL)<<v;
            choices[choice_count++].offset=(int64_t)m->offset;
            printf("UI movies: %s served for %s (picked when read)\n",m->name,names);
            ++served;
        }
        for (int k=i+1;k<found;++k) {
            Movie *o=&movies[k];
            if (o->data && !strcmp(o->archive,m->archive) && o->offset==m->offset && o->size==m->size) { free(o->data); o->data=NULL; }
        }
        free(m->data);
        m->data=NULL;
    }
    return served;
}
