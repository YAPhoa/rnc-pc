/* rnc: the runner's exit entry, last in the game's main menu (scripts/rnc_main_menu.py rewrites
 * ui\export\lobby\main.gfx in every button prompt set). The movie's calls reach the game's
 * ExternalInterface handler, whose vtable slot src/runtime_display_page.c takes; that hook hands the
 * entry's calls here:
 *   rncExitText(n)  String: 0 the entry's label (none: the movie adds no entry), 1 the title and 2
 *                   the message (htmlText) of the game's OK / Cancel alert that asks first
 *   rncExitGame()   the player chose OK: the runner ends as when its window is closed
 *                   (rnc_gpu_request_quit: the window thread's SDL quit, runtime_report, exit code 0)
 * The label and the title are the game's own words when its localization has them: the pause menu's
 * HUD_PAUSE_MENU_FRONTEND (QUIT GAME, QUITTER LE JEU, SAIR DO JOGO, SALIR DEL JUEGO) and
 * UI_CONFIRM_QUIT_TITLE (QUIT?). The message is the runner's: the game's UI_CONFIRM_QUIT_MSG warns
 * of unsaved progress, which the main menu does not have. Texts are in the five languages of the
 * North American edition, by the language the game is told (as gpu/shim/rnc_display_page.cpp's);
 * any other is English, as the game shows. */
#include "runtime.h"
#include "gpu/rnc_gpu.h"
#include <stdio.h>
#include <string.h>

enum { EN, FR, PT, PT_BR, ES, LANGUAGES };
/* Per language: the label and the title when the game has no word for them, and the message. */
static const char *const texts[LANGUAGES][3]={
    [EN]={"EXIT GAME","QUIT?","Are you sure you want to quit the game?"},
    [FR]={"QUITTER LE JEU","QUITTER ?","Voulez-vous vraiment quitter le jeu ?"},
    [PT]={"SAIR DO JOGO","SAIR?","Tens a certeza de que queres sair do jogo?"},
    [PT_BR]={"SAIR DO JOGO","SAIR?","Tem certeza de que deseja sair do jogo?"},
    [ES]={"SALIR DEL JUEGO","¿DESEAS SALIR?","¿Estás seguro de que deseas salir del juego?"},
};
static const char *const game_keys[2]={"HUD_PAUSE_MENU_FRONTEND","UI_CONFIRM_QUIT_TITLE"};

/* The texts' language from the PS4 language id the game is told (2 and 22 French, 7 Portuguese,
 * 17 Brazilian Portuguese, 20 Latin American Spanish; English otherwise). */
static int language(void) {
    switch (rnc_system_language()) {
    case 2: case 22: return FR;
    case 7: return PT;
    case 17: return PT_BR;
    case 20: return ES;
    default: return EN;
    }
}

/* Answers the main menu's call `method` (`n` its int argument, -1 for none): 1 for one of the exit
 * entry's calls, with the String to give back in `out` ("" for none), 0 for any other call.
 * `localize` gives the game's text for one of its keys, or NULL when it has none. */
int rnc_exit_game_call(const char *method, int n, const char *(*localize)(const char *key, void *ctx), void *ctx,
                       char *out, size_t size) {
    if (!size) return 0;
    if (!strcmp(method,"rncExitText")) {
        out[0]=0;
        if (n<0 || n>2) return 1;
        const char *game=n<2 && localize ? localize(game_keys[n],ctx) : NULL;
        snprintf(out,size,"%s",game ? game : texts[language()][n]);
        return 1;
    }
    if (!strcmp(method,"rncExitGame")) {
        out[0]=0;
        puts("Exit game: chosen in the main menu; the runner ends as when its window closes");
        rnc_gpu_request_quit();
        return 1;
    }
    return 0;
}
