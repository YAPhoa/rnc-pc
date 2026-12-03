// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the VIDEO and GRAPHICS pages' rows, and the runner's rows on the game's CONTROL and GAME
// OPTIONS pages (rnc_display_page.h). A row is one settings.ini key; its choices are that key's
// values in settings.ini's own spelling, so a choice is saved as it is and the page shows the choice
// equal to what the file holds (after the same parsing Load does).
#include "rnc_display_page.h"
#include "../rnc_gpu.h"
#include "rnc_graphics.h"
#include "rnc_settings.h"
#include "rnc_sharpen.h"
#include "rnc_upscaler_math.h"
#include "rnc_upscaler_state.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace RncDisplayPage {

namespace {

struct Choice {
    std::string label; ///< '@' first: the game's own text for that key (UI_OPTIONS_ON), the rest as given
    std::string value; ///< as settings.ini spells it
};

struct RowInfo {
    const char* key;
    bool live;
    int graphics; ///< the game's own option (RNC_GFX_*) the row sets, -1 none
};
constexpr RowInfo Rows[RowCount] = {
    {"frame_rate", false, -1}, {"fps_limit", true, -1},          {"vsync", true, -1},
    {"display_mode", true, -1}, {"upscaler", true, -1},          {"upscale_quality", false, -1},
    {"output_resolution", false, -1}, {"prebuild_shaders", false, -1}, {"language", false, -1},
    {nullptr, true, -1}, // the game's brightness
    {"sharpness", true, -1},     {"anisotropy", false, -1}, // the samplers are made once
    {"shadow_quality", true, RNC_GFX_SHADOW_QUALITY}, {"ambient_occlusion", true, RNC_GFX_AMBIENT_OCCLUSION},
    {"field_of_view", true, RNC_GFX_FIELD_OF_VIEW},   {"motion_blur", true, RNC_GFX_MOTION_BLUR},
    {"depth_of_field", true, RNC_GFX_DEPTH_OF_FIELD}, {"bloom", true, RNC_GFX_BLOOM},
    {"film_grain", true, RNC_GFX_FILM_GRAIN},         {"vignette", true, RNC_GFX_VIGNETTE},
    {"contrast", true, RNC_GFX_CONTRAST},
    {"camera_sensitivity", true, -1}, {"camera_sensitivity_vertical", true, -1}, // the loader's (runtime_controls.c)
    {"anti_aliasing", true, -1}, // read per dispatch (RncUpscaler::SkipGameAa)
    {"voice_language", false, -1},
};
constexpr int FrameRates[] = {30, 60, 120, 144, 240};
constexpr int FieldOfViewStep = 5, CameraStep = 25;
// Each page's rows in the menu's order. VIDEO: the display, then the upscaler, the game's own
// anti-aliasing (locked while an upscaler does it) and the sharpening after them (which works
// without an upscaler too), the rest, the game's brightness last. GRAPHICS,
// in sections (the game's list has no header rows, so the sections are only the order): texture, light and shadow, camera effects.
constexpr int VideoRows[] = {FrameRate, FpsLimit, Vsync, WindowMode, Upscaler, UpscaleQuality, AntiAliasing, Sharpness,
                             OutputResolution, Prebuild, Brightness};
constexpr int GraphicsRows[] = {Anisotropy, ShadowQuality, AmbientOcclusion, FieldOfView, MotionBlur,
                                DepthOfField, Bloom, FilmGrain, Vignette, Contrast};
// The game's CONTROL page: the camera's speed.
constexpr int ControlsRows[] = {CameraSensitivity, CameraVertical};
// The game's GAME OPTIONS page: the text and voice languages, which the PS4 game takes from the
// console. After the game's own DIFFICULTY (the movie adds them last), which the game's
// SetOptionsInfo sets by index 0.
constexpr int GameplayRows[] = {Language, VoiceLanguage};
// The loader's option (RNC_CTL_*) a camera row sets, -1 for the other rows.
int ControlOf(int row) {
    return row == CameraSensitivity ? RNC_CTL_CAMERA : row == CameraVertical ? RNC_CTL_CAMERA_VERTICAL : -1;
}

// The page's own texts in the languages this edition of the game has (the game's own words, '@'
// keys, come from its localization). Row names and choices in capitals, as the game writes its own.
enum Lang : int { En, Fr, Pt, PtBr, Es, LangCount };
struct Texts {
    const char* labels[RowCount]; ///< nullptr: the brightness row's, the game's own
    const char* infos[RowCount];
    const char* display_refresh;
    const char* window_modes[RncGraphics::DisplayModeCount]; ///< windowed, borderless, fullscreen
    const char* qualities[4];                                ///< quality, balanced, performance, ultra
    const char* native_aa;
    const char* restart;
    const char* locked; ///< %s: the environment variable
    const char* alert;
    const char* graphics_title; ///< the GRAPHICS page's category title, as the game's "VIDEO OPTIONS"
    const char* anisotropic;    ///< %d: the texture filtering's level
    const char* shadows[3];     ///< low, medium (the PS4's), high
    const char* contrasts[2];   ///< high, low
    const char* aa_taa;         ///< the anti-aliasing row's description on 1.09 (its TAA only)
    const char* aa_upscaler;    ///< %s: the upscaler that anti-aliases while it runs (the row locked)
};
constexpr Texts AllTexts[LangCount] = {
    {{"FRAME RATE", "FRAME RATE LIMIT", "VSYNC", "WINDOW MODE", "UPSCALER", "UPSCALER QUALITY",
      "OUTPUT RESOLUTION", "SHADER PREBUILD", "TEXT LANGUAGE", nullptr,
      "SHARPNESS", "TEXTURE FILTERING", "SHADOW QUALITY", "AMBIENT OCCLUSION", "FIELD OF VIEW", "MOTION BLUR",
      "DEPTH OF FIELD", "BLOOM", "FILM GRAIN", "VIGNETTE", "CONTRAST", "CAMERA SENSITIVITY",
      "VERTICAL CAMERA SENSITIVITY",
      "ANTI-ALIASING", "VOICE LANGUAGE"},
     {"The frame rate the game is held to. 30 is the PS4 game's own; above 60 it also needs a frame rate "
      "limit that allows it.",
      "The most frames shown per second. Display refresh: one per refresh of the monitor.",
      "Frames wait for the monitor, so there is no tearing. Turning it off lowers the delay.",
      "Borderless covers the screen at the desktop resolution; fullscreen changes the monitor's mode.",
      "Upscales and anti-aliases over time; switches at once. Off: the game's own anti-aliasing. Lists only what this PC runs.",
      "Internal resolution: Quality 1.5x, Balanced 1.7x, Performance 2x, Ultra 3x below the output; Native AA (DLAA) 1x.",
      "The size of the game's picture. Above 1080p the game takes about 900 MB more GPU memory.",
      "With an empty shader cache, builds the game's shader list before it starts: fewer stutters the first time.",
      "The language of the game's text and subtitles, of those this copy has. Automatic: the computer's, else English.",
      "The game's own setting: kept with its other settings in the save data, not in settings.ini.",
      "Sharpens the picture (AMD's RCAS) after the upscaler or, without one, after the game's own anti-aliasing. Off: the PS4 look.",
      "Anisotropic filtering keeps textures sharp on surfaces seen at an angle. Default: the game's own.",
      "The size of the shadow maps: Low 1024, Medium 1792 as on the PS4, High 2048. Higher is sharper.",
      "Soft shadows where surfaces meet, as on the PS4. Off saves GPU time but flattens the lighting.",
      "How much the camera shows, in percent of the game's own (100%). Cutscene cameras widen as well.",
      "Blurs fast movement of the camera and of objects, as on the PS4.",
      "Blurs what lies far from the camera's focus, in gameplay and in the game's own cutscenes.",
      "Glow around bright lights, with the lens flares. Off removes the flares as well.",
      "A fine moving noise over the picture, as on the PS4.",
      "Darkens the edges of the picture where a level asks for it.",
      "The tone curve. Default: each level's own; High: deeper shadows and richer colors; Low: a softer picture.",
      "How fast the camera turns with the right stick or the mouse, in percent of the game's own speed (100%).",
      "How fast the camera looks up and down, in percent of the camera sensitivity. 100%: the game's own balance.",
      "The game's own SMAA smooths jagged edges, as on the PS4. Off: a sharper but jagged picture.",
      "The language of the voices, of those this copy has. Automatic: the text language's, else English."},
     "DISPLAY REFRESH", {"WINDOWED", "BORDERLESS", "FULLSCREEN"},
     {"QUALITY", "BALANCED", "PERFORMANCE", "ULTRA PERFORMANCE"}, "NATIVE AA",
     "Applies at the next start.",
     "Set by the environment variable %s for this start; settings.ini's value is not used.",
     "Some of the changes apply at the next start of the game. They are saved in settings.ini.",
     "GRAPHICS OPTIONS", "%dX ANISOTROPIC", {"LOW", "MEDIUM", "HIGH"}, {"HIGH", "LOW"},
     "The game's own temporal anti-aliasing (TAA), as on the PS4. This version of the game has no other.",
     "%s does the anti-aliasing while it runs. Turn UPSCALER off for the game's own."},
    {{"FRÉQUENCE D'IMAGES", "LIMITE D'IMAGES", "VSYNC", "MODE D'AFFICHAGE", "MISE À L'ÉCHELLE",
      "QUALITÉ DE MISE À L'ÉCHELLE", "RÉSOLUTION DE SORTIE", "PRÉCOMPILATION DES SHADERS", "LANGUE DU TEXTE", nullptr,
      "NETTETÉ", "FILTRAGE DES TEXTURES", "QUALITÉ DES OMBRES", "OCCLUSION AMBIANTE", "CHAMP DE VISION",
      "FLOU DE MOUVEMENT", "PROFONDEUR DE CHAMP", "BLOOM", "GRAIN DE FILM", "VIGNETAGE", "CONTRASTE",
      "SENSIBILITÉ DE LA CAMÉRA", "SENSIBILITÉ VERTICALE DE LA CAMÉRA",
      "ANTICRÉNELAGE", "LANGUE DES VOIX"},
     {"La fréquence d'images du jeu. 30 est celle du jeu PS4 ; au-delà de 60, la limite d'images doit aussi "
      "le permettre.",
      "Le nombre maximal d'images affichées par seconde. Fréquence de l'écran : une par rafraîchissement du "
      "moniteur.",
      "Les images attendent le moniteur : pas de déchirement. La désactiver réduit la latence.",
      "Sans bordure couvre l'écran à la résolution du bureau ; plein écran change le mode du moniteur.",
      "Agrandit et lisse l'image au fil du temps ; change aussitôt. Non : l'anticrénelage du jeu. Seules celles de ce PC.",
      "Résolution interne : Qualité 1,5x, Équilibré 1,7x, Performance 2x, Ultra 3x en dessous ; AA natif (DLAA) 1x.",
      "La taille de l'image du jeu. Au-delà de 1080p, le jeu utilise environ 900 Mo de mémoire graphique en "
      "plus.",
      "Avec un cache vide, compile la liste de shaders avant le lancement : moins de saccades la première fois.",
      "La langue des textes et sous-titres, parmi celles de cette copie. Automatique : celle du PC, sinon l'anglais.",
      "Réglage propre au jeu : enregistré avec ses autres réglages dans la sauvegarde, pas dans settings.ini.",
      "Renforce la netteté de l'image (RCAS d'AMD) après la mise à l'échelle ou, sans elle, après l'anticrénelage du jeu. Non : l'image PS4.",
      "Le filtrage anisotrope garde les textures nettes sur les surfaces vues de biais. Standard : celui du jeu.",
      "La taille des cartes d'ombres : basse 1024, moyenne 1792 comme sur PS4, haute 2048. Plus haut, plus net.",
      "Des ombres douces là où les surfaces se rejoignent, comme sur PS4. Non : moins de travail GPU, un éclairage plus plat.",
      "Ce que montre la caméra, en pourcentage de celle du jeu (100 %). Les caméras des cinématiques s'élargissent aussi.",
      "Rend flous les mouvements rapides de la caméra et des objets, comme sur PS4.",
      "Rend flou ce qui est loin de la mise au point de la caméra, en jeu et dans les cinématiques du jeu.",
      "Un halo autour des lumières vives, avec les reflets d'objectif. Non retire aussi ces reflets.",
      "Un fin bruit animé sur l'image, comme sur PS4.",
      "Assombrit les bords de l'image là où un niveau le demande.",
      "La courbe de tons. Standard : celle de chaque niveau ; élevé : ombres plus profondes, couleurs plus riches ; faible : image plus douce.",
      "La vitesse de rotation de la caméra au stick droit ou à la souris, en pourcentage de celle du jeu (100 %).",
      "La vitesse de la caméra vers le haut et le bas, en pourcentage de sa sensibilité. 100 % : l'équilibre du jeu.",
      "Le SMAA du jeu lisse les bords crénelés, comme sur PS4. Non : une image plus nette mais crénelée.",
      "La langue des voix, parmi celles de cette copie. Automatique : celle des textes, sinon l'anglais."},
     "FRÉQUENCE DE L'ÉCRAN", {"FENÊTRÉ", "SANS BORDURE", "PLEIN ÉCRAN"},
     {"QUALITÉ", "ÉQUILIBRÉ", "PERFORMANCE", "ULTRA PERFORMANCE"}, "AA NATIF",
     "S'applique au prochain lancement.",
     "Défini par la variable d'environnement %s pour ce lancement ; la valeur de settings.ini n'est pas "
     "utilisée.",
     "Certaines modifications s'appliqueront au prochain lancement du jeu. Elles sont enregistrées dans "
     "settings.ini.",
     "OPTIONS GRAPHIQUES", "ANISOTROPE %dX", {"BASSE", "MOYENNE", "HAUTE"}, {"ÉLEVÉ", "FAIBLE"},
     "L'anticrénelage temporel (TAA) du jeu, comme sur PS4. Cette version du jeu n'en a pas d'autre.",
     "%s fait l'anticrénelage tant qu'il est actif. Mettez MISE À L'ÉCHELLE sur NON pour celui du jeu."},
    {{"TAXA DE FOTOGRAMAS", "LIMITE DE FOTOGRAMAS", "VSYNC", "MODO DE JANELA", "AUMENTO DE ESCALA",
      "QUALIDADE DO AUMENTO DE ESCALA", "RESOLUÇÃO DE SAÍDA", "PRÉ-COMPILAÇÃO DE SHADERS", "IDIOMA DO TEXTO", nullptr,
      "NITIDEZ", "FILTRAGEM DE TEXTURAS", "QUALIDADE DAS SOMBRAS", "OCLUSÃO AMBIENTE", "CAMPO DE VISÃO",
      "DESFOCAGEM DE MOVIMENTO", "PROFUNDIDADE DE CAMPO", "BLOOM", "GRÃO DE FILME", "VINHETA", "CONTRASTE",
      "SENSIBILIDADE DA CÂMARA", "SENSIBILIDADE VERTICAL DA CÂMARA",
      "SUAVIZAÇÃO DE ARESTAS", "IDIOMA DAS VOZES"},
     {"A taxa de fotogramas do jogo. 30 é a do jogo PS4; acima de 60, o limite de fotogramas também tem de "
      "o permitir.",
      "O máximo de fotogramas mostrados por segundo. Frequência do ecrã: um por cada atualização do monitor.",
      "As imagens esperam pelo monitor, sem cortes na imagem. Desativá-lo reduz o atraso.",
      "Sem moldura cobre o ecrã na resolução do ambiente de trabalho; ecrã inteiro muda o modo do monitor.",
      "Aumenta e suaviza a imagem ao longo do tempo, de imediato. Desligar: a suavização do jogo. Só os que este PC suporta.",
      "Resolução interna: Qualidade 1,5x, Equilibrado 1,7x, Desempenho 2x, Ultra 3x abaixo; AA nativo (DLAA) 1x.",
      "O tamanho da imagem do jogo. Acima de 1080p, o jogo usa cerca de mais 900 MB de memória gráfica.",
      "Com a cache vazia, compila a lista de shaders antes de o jogo arrancar: menos engasgos da primeira vez.",
      "O idioma dos textos e das legendas, entre os desta cópia. Automático: o do computador, senão inglês.",
      "Definição do próprio jogo: guardada com as outras definições nos dados guardados, não no settings.ini.",
      "Torna a imagem mais nítida (RCAS da AMD) após o aumento de escala ou, sem ele, após a suavização do jogo. Desligar: a imagem da PS4.",
      "A filtragem anisotrópica mantém as texturas nítidas nas superfícies vistas de lado. Predefinido: a do jogo.",
      "O tamanho dos mapas de sombras: baixa 1024, média 1792 como na PS4, alta 2048. Mais alta é mais nítida.",
      "Sombras suaves onde as superfícies se encontram, como na PS4. Desligada poupa a GPU, mas a luz fica mais plana.",
      "Quanto a câmara mostra, em percentagem da do jogo (100%). As câmaras das cenas também se alargam.",
      "Desfoca os movimentos rápidos da câmara e dos objetos, como na PS4.",
      "Desfoca o que está longe do foco da câmara, durante o jogo e nas cenas do próprio jogo.",
      "Brilho à volta das luzes fortes, com os reflexos de lente. Desligado, também os retira.",
      "Um ruído fino e animado sobre a imagem, como na PS4.",
      "Escurece as margens da imagem onde um nível o pede.",
      "A curva de tons. Predefinido: a de cada nível; alto: sombras mais fundas e cores mais ricas; baixo: imagem mais suave.",
      "A velocidade a que a câmara roda com o manípulo direito ou o rato, em percentagem da do jogo (100%).",
      "A velocidade da câmara para cima e para baixo, em percentagem da sensibilidade. 100%: o equilíbrio do jogo.",
      "O SMAA do jogo suaviza as arestas serrilhadas, como na PS4. Desligar: imagem mais nítida, mas serrilhada.",
      "O idioma das vozes, entre os desta cópia. Automático: o dos textos, senão inglês."},
     "FREQUÊNCIA DO ECRÃ", {"JANELA", "SEM MOLDURA", "ECRÃ INTEIRO"},
     {"QUALIDADE", "EQUILIBRADO", "DESEMPENHO", "ULTRA DESEMPENHO"}, "AA NATIVO",
     "Aplica-se no próximo arranque.",
     "Definido pela variável de ambiente %s neste arranque; o valor do settings.ini não é usado.",
     "Algumas alterações aplicam-se no próximo arranque do jogo. Estão guardadas no settings.ini.",
     "OPÇÕES GRÁFICAS", "ANISOTRÓPICA %dX", {"BAIXA", "MÉDIA", "ALTA"}, {"ALTO", "BAIXO"},
     "A suavização temporal (TAA) do jogo, como na PS4. Esta versão do jogo não tem outra.",
     "O %s faz a suavização enquanto está ativo. Desligue o AUMENTO DE ESCALA para usar a do jogo."},
    {{"TAXA DE QUADROS", "LIMITE DE QUADROS", "VSYNC", "MODO DE JANELA", "ESCALONAMENTO",
      "QUALIDADE DO ESCALONAMENTO", "RESOLUÇÃO DE SAÍDA", "PRÉ-COMPILAÇÃO DE SHADERS", "IDIOMA DO TEXTO", nullptr,
      "NITIDEZ", "FILTRAGEM DE TEXTURAS", "QUALIDADE DAS SOMBRAS", "OCLUSÃO DE AMBIENTE", "CAMPO DE VISÃO",
      "DESFOQUE DE MOVIMENTO", "PROFUNDIDADE DE CAMPO", "BLOOM", "GRANULAÇÃO", "VINHETA", "CONTRASTE",
      "SENSIBILIDADE DA CÂMERA", "SENSIBILIDADE VERTICAL DA CÂMERA",
      "ANTISSERRILHAMENTO", "IDIOMA DAS VOZES"},
     {"A taxa de quadros do jogo. 30 é a do jogo de PS4; acima de 60, o limite de quadros também precisa "
      "permitir.",
      "O máximo de quadros exibidos por segundo. Frequência da tela: um por atualização do monitor.",
      "Os quadros esperam o monitor, sem cortes na imagem. Desativar reduz o atraso.",
      "Sem bordas cobre a tela na resolução da área de trabalho; tela cheia muda o modo do monitor.",
      "Amplia e suaviza a imagem com o tempo, na hora. Desligado: o antisserrilhamento do jogo. Só os deste PC.",
      "Resolução interna: Qualidade 1,5x, Equilibrado 1,7x, Desempenho 2x, Ultra 3x menor; AA nativo (DLAA) 1x.",
      "O tamanho da imagem do jogo. Acima de 1080p, o jogo usa cerca de 900 MB a mais de memória de vídeo.",
      "Com o cache vazio, compila a lista de shaders antes de o jogo iniciar: menos travadas na primeira vez.",
      "O idioma dos textos e das legendas, entre os desta cópia. Automático: o do computador, senão inglês.",
      "Configuração do próprio jogo: salva com as outras configurações nos dados salvos, não no settings.ini.",
      "Deixa a imagem mais nítida (RCAS da AMD) após o escalonamento ou, sem ele, após o antisserrilhamento do jogo. Desligado: a imagem do PS4.",
      "A filtragem anisotrópica mantém as texturas nítidas em superfícies vistas de lado. Padrão: a do próprio jogo.",
      "O tamanho dos mapas de sombras: baixa 1024, média 1792 como no PS4, alta 2048. Mais alta é mais nítida.",
      "Sombras suaves onde as superfícies se encontram, como no PS4. Desligada alivia a GPU, mas a luz fica mais chapada.",
      "Quanto a câmera mostra, em porcentagem da do jogo (100%). As câmeras das cenas também ficam mais abertas.",
      "Desfoca os movimentos rápidos da câmera e dos objetos, como no PS4.",
      "Desfoca o que está longe do foco da câmera, na jogabilidade e nas cenas do próprio jogo.",
      "Brilho em volta das luzes fortes, com os reflexos de lente. Desligado, também os remove.",
      "Um ruído fino e animado sobre a imagem, como no PS4.",
      "Escurece as bordas da imagem onde uma fase pede.",
      "A curva de tons. Padrão: a de cada fase; alto: sombras mais profundas e cores mais ricas; baixo: imagem mais suave.",
      "A velocidade com que a câmera gira com o analógico direito ou o mouse, em porcentagem da do jogo (100%).",
      "A velocidade da câmera para cima e para baixo, em porcentagem da sensibilidade. 100%: o equilíbrio do jogo.",
      "O SMAA do jogo suaviza as bordas serrilhadas, como no PS4. Desligado: imagem mais nítida, porém serrilhada.",
      "O idioma das vozes, entre os desta cópia. Automático: o dos textos, senão inglês."},
     "FREQUÊNCIA DA TELA", {"JANELA", "SEM BORDAS", "TELA CHEIA"},
     {"QUALIDADE", "EQUILIBRADO", "DESEMPENHO", "ULTRADESEMPENHO"}, "AA NATIVO",
     "Vale a partir da próxima inicialização.",
     "Definido pela variável de ambiente %s nesta execução; o valor do settings.ini não é usado.",
     "Algumas mudanças valem a partir da próxima inicialização do jogo. Elas estão salvas no settings.ini.",
     "OPÇÕES GRÁFICAS", "ANISOTRÓPICA %dX", {"BAIXA", "MÉDIA", "ALTA"}, {"ALTO", "BAIXO"},
     "O antisserrilhamento temporal (TAA) do jogo, como no PS4. Esta versão do jogo não tem outro.",
     "O %s faz o antisserrilhamento enquanto está ativo. Desligue o ESCALONAMENTO para usar o do jogo."},
    {{"TASA DE CUADROS", "LÍMITE DE CUADROS", "VSYNC", "MODO DE VENTANA", "ESCALADO", "CALIDAD DEL ESCALADO",
      "RESOLUCIÓN DE SALIDA", "PRECOMPILACIÓN DE SHADERS", "IDIOMA DEL TEXTO", nullptr,
      "NITIDEZ", "FILTRADO DE TEXTURAS", "CALIDAD DE LAS SOMBRAS", "OCLUSIÓN AMBIENTAL", "CAMPO DE VISIÓN",
      "DESENFOQUE DE MOVIMIENTO", "PROFUNDIDAD DE CAMPO", "BLOOM", "GRANO DE PELÍCULA", "VIÑETA", "CONTRASTE",
      "SENSIBILIDAD DE LA CÁMARA", "SENSIBILIDAD VERTICAL DE LA CÁMARA",
      "ANTIALIASING", "IDIOMA DE LAS VOCES"},
     {"La tasa de cuadros del juego. 30 es la de PS4; por encima de 60, el límite de cuadros también debe permitirlo.",
      "La cantidad máxima de cuadros por segundo. Frecuencia de la pantalla: uno por cada actualización del "
      "monitor.",
      "Los cuadros esperan al monitor, sin cortes de imagen. Desactivarlo reduce el retraso.",
      "Sin bordes cubre la pantalla con la resolución del escritorio; pantalla completa cambia el modo del "
      "monitor.",
      "Amplía y suaviza la imagen con el tiempo, al instante. Apagado: el antialiasing del juego. Solo los de esta PC.",
      "Resolución interna: Calidad 1,5x, Equilibrado 1,7x, Rendimiento 2x, Ultra 3x menor; AA nativo (DLAA) 1x.",
      "El tamaño de la imagen del juego. Por encima de 1080p, el juego usa unos 900 MB más de memoria de "
      "video.",
      "Con la caché vacía, compila la lista de shaders antes de iniciar el juego: menos tirones la primera vez.",
      "El idioma de los textos y los subtítulos, entre los de esta copia. Automático: el de la computadora, si no, inglés.",
      "Ajuste propio del juego: se guarda con sus otros ajustes en los datos guardados, no en settings.ini.",
      "Hace más nítida la imagen (RCAS de AMD) después del escalado o, sin él, después del antialiasing del juego. Apagado: la imagen de PS4.",
      "El filtrado anisotrópico mantiene nítidas las texturas en superficies vistas de lado. Predeterminado: el del juego.",
      "El tamaño de los mapas de sombras: baja 1024, media 1792 como en PS4, alta 2048. Más alta es más nítida.",
      "Sombras suaves donde se juntan las superficies, como en PS4. Desactivarla alivia la GPU, pero la luz se ve más plana.",
      "Cuánto muestra la cámara, en porcentaje de la del juego (100%). Las cámaras de las escenas también se abren.",
      "Desenfoca los movimientos rápidos de la cámara y de los objetos, como en PS4.",
      "Desenfoca lo que está lejos del foco de la cámara, en el juego y en sus cinemáticas.",
      "Brillo alrededor de las luces intensas, con los destellos de lente. Desactivarlo también los quita.",
      "Un ruido fino y animado sobre la imagen, como en PS4.",
      "Oscurece los bordes de la imagen donde un nivel lo pide.",
      "La curva de tonos. Predeterminado: la de cada nivel; alto: sombras más profundas y colores más ricos; bajo: imagen más suave.",
      "La velocidad con que gira la cámara con el stick derecho o el mouse, en porcentaje de la del juego (100%).",
      "La velocidad de la cámara hacia arriba y abajo, en porcentaje de la sensibilidad. 100%: el equilibrio del juego.",
      "El SMAA del juego suaviza los bordes dentados, como en PS4. Apagado: una imagen más nítida pero dentada.",
      "El idioma de las voces, entre los de esta copia. Automático: el de los textos, si no, inglés."},
     "FRECUENCIA DE LA PANTALLA", {"VENTANA", "SIN BORDES", "PANTALLA COMPLETA"},
     {"CALIDAD", "EQUILIBRADO", "RENDIMIENTO", "ULTRA RENDIMIENTO"}, "AA NATIVO",
     "Se aplica en el próximo inicio.",
     "Definido por la variable de entorno %s en este inicio; no se usa el valor de settings.ini.",
     "Algunos cambios se aplican en el próximo inicio del juego. Están guardados en settings.ini.",
     "OPCIONES GRÁFICAS", "ANISOTRÓPICO %dX", {"BAJA", "MEDIA", "ALTA"}, {"ALTO", "BAJO"},
     "El antialiasing temporal (TAA) del juego, como en PS4. Esta versión del juego no tiene otro.",
     "%s hace el antialiasing mientras está activo. Apaga el ESCALADO para usar el del juego."},
};
// The language row's choices: each language in its own words, the same in every language. The
// game's Latin font ($Font1, Latin-1) has no Cyrillic, Arabic, Japanese, Korean or Chinese letters,
// and the page shows in the current language's font, so those are named in English.
constexpr const char* LanguageNames[RncSettings::LanguageCount] = {
    "@UI_OPTIONS_SPEAKER_AUTOMATIC", "ENGLISH", "ENGLISH (UK)", "FRANÇAIS", "PORTUGUÊS", "PORTUGUÊS (BRASIL)",
    "ESPAÑOL (LATINOAMÉRICA)", "DANSK", "DEUTSCH", "ESPAÑOL (ESPAÑA)", "SUOMI", "ITALIANO", "NEDERLANDS", "NORSK",
    "POLSKI", "SVENSKA", "TÜRKÇE", "RUSSIAN", "JAPANESE", "KOREAN", "CHINESE (SIMPLIFIED)", "CHINESE (TRADITIONAL)",
    "ARABIC"};
// The voice row's choices, named as the text row names them (Mexican Spanish's voices are the ones
// the game plays for Latin American Spanish).
constexpr const char* VoiceNames[RncSettings::VoiceCount] = {
    "@UI_OPTIONS_SPEAKER_AUTOMATIC", "ENGLISH", "FRANÇAIS", "PORTUGUÊS", "PORTUGUÊS (BRASIL)", "ESPAÑOL (LATINOAMÉRICA)",
    "DANSK", "DEUTSCH", "ESPAÑOL (ESPAÑA)", "SUOMI", "ITALIANO", "NEDERLANDS", "NORSK", "POLSKI", "SVENSKA", "TÜRKÇE",
    "RUSSIAN", "JAPANESE", "ARABIC"};

int page_language = -1; // SetLanguage; -1 the one the game is told

const Texts& T() {
    const int id = page_language >= 0 ? page_language : RncSettings::SystemLanguage();
    switch (id) {
    case 2: case 22: return AllTexts[Fr];
    case 7: return AllTexts[Pt];
    case 17: return AllTexts[PtBr];
    case 20: return AllTexts[Es];
    default: return AllTexts[En]; // the game shows English for the languages it lacks
    }
}

std::mutex mutex;
BackendCheck backend_check;
bool upscalers_changed = false; // UpscalersChanged: UPSCALER's choices made again at its next Show
Available graphics_check, sharpen_check; // SetAvailable; empty: the loader's and RncSharpen's
Available controls_check;                // SetControlsAvailable; empty: the loader's
std::vector<Choice> fixed[RowCount];
bool is_fixed[RowCount];

std::string Percent(float ratio) {
    char text[16];
    std::snprintf(text, sizeof(text), "%d%%", int(std::lround(100.0f / ratio)));
    return text;
}

// The value of `row` in a Values, as settings.ini spells it (the choices' values).
std::string Spelling(int row, const RncSettings::Values& v) {
    switch (row) {
    case FrameRate: return std::to_string(v.frame_rate);
    case FpsLimit: return v.fps_limit == RncGraphics::FpsUnlimited ? "unlimited" : std::to_string(v.fps_limit.load());
    case Vsync: return v.vsync ? "1" : "0";
    case WindowMode: return std::string(RncGraphics::DisplayModeKeys[std::clamp(v.display_mode.load(), 0, 2)]);
    case Upscaler:
        return std::string(RncUpscale::BackendKeys[std::clamp(v.upscaler.load(), 0, RncUpscale::BackendCount - 1)]);
    case UpscaleQuality: {
        const std::pair<float, const char*> named[] = {
            {RncUpscale::QualityRatio, "quality"}, {RncUpscale::BalancedRatio, "balanced"},
            {RncUpscale::PerformanceRatio, "performance"}, {RncUpscale::UltraPerformanceRatio, "ultra_performance"},
            {RncUpscale::NativeRatio, "native"}};
        for (const auto& [ratio, name] : named) {
            if (std::fabs(v.upscale_ratio - ratio) < 1e-4f) return name;
        }
        return Percent(v.upscale_ratio);
    }
    case OutputResolution:
        if (v.output_resolution == RncGraphics::OutputCustom) { // a size of its own, as the file spells it
            return std::to_string(v.output_custom_width) + "x" + std::to_string(v.output_custom_height);
        }
        return std::string(RncGraphics::OutputResolutionKeys[std::clamp(v.output_resolution, 0,
                                                                        RncGraphics::OutputResolutionCount - 1)]);
    case Prebuild: return v.prebuild_shaders ? "1" : "0";
    case Language:
        for (int l = 0; l < RncSettings::LanguageCount; ++l) {
            if (RncSettings::LanguageIds[l] == v.language) return std::string(RncSettings::LanguageKeys[l]);
        }
        return std::to_string(v.language);
    case VoiceLanguage:
        for (int l = 0; l < RncSettings::VoiceCount; ++l) {
            if (RncSettings::VoiceIds[l] == v.voice_language) return std::string(RncSettings::VoiceKeys[l]);
        }
        return "auto";
    case Sharpness: return std::to_string(v.sharpness.load());
    case Anisotropy: return std::to_string(v.anisotropy);
    case ShadowQuality:
        return std::string(RncSettings::ShadowQualityKeys[std::clamp(v.shadow_quality, 0, RncSettings::ShadowQualityCount - 1)]);
    case AmbientOcclusion: return v.ambient_occlusion ? "1" : "0";
    case FieldOfView: return std::to_string(v.field_of_view.load());
    case MotionBlur: return v.motion_blur ? "1" : "0";
    case DepthOfField: return v.depth_of_field ? "1" : "0";
    case Bloom: return v.bloom ? "1" : "0";
    case FilmGrain: return v.film_grain ? "1" : "0";
    case Vignette: return v.vignette ? "1" : "0";
    case Contrast:
        return std::string(RncSettings::ContrastKeys[std::clamp(v.contrast.load(), 0, RncSettings::ContrastCount - 1)]);
    case CameraSensitivity: return std::to_string(v.camera_sensitivity.load());
    case CameraVertical: return std::to_string(v.camera_sensitivity_vertical.load());
    case AntiAliasing:
        return std::string(RncUpscale::AaKeys[std::clamp(v.anti_aliasing.load(), 0, RncUpscale::AaCount - 1)]);
    default: return "";
    }
}

// What settings.ini gives `row` (its default when the file has no such key).
std::string FileSpelling(int row) {
    RncSettings::Values v;
    bool present = false;
    const std::string value = RncSettings::FileValue(Rows[row].key, &present);
    if (present) RncSettings::Parse(v, Rows[row].key, value);
    return Spelling(row, v);
}

// The environment variable that sets `row` at this start, or nullptr.
const char* LockedBy(int row) {
    if (row == FpsLimit && std::getenv("RNC_FPS_LIMIT") && std::getenv("RNC_FPS_LIMIT")[0]) return "RNC_FPS_LIMIT";
    return Rows[row].key ? RncSettings::OverriddenBy(Rows[row].key) : nullptr;
}

std::string FpsLabel(int fps) {
    return std::to_string(fps) + " FPS";
}

// The choices of a row: every value that can work here, then the file's own when it is none of them.
std::vector<Choice> Build(int row) {
    std::vector<Choice> c;
    switch (row) {
    case FrameRate:
        for (const int fps : FrameRates) c.push_back({FpsLabel(fps), std::to_string(fps)});
        break;
    case FpsLimit:
        c.push_back({T().display_refresh, "0"});
        for (const int fps : RncGraphics::FpsLimits) {
            if (fps > 0) c.push_back({FpsLabel(fps), std::to_string(fps)});
        }
        c.push_back({"@UI_CHOICE_NONE", "unlimited"});
        break;
    case Vsync:
    case Prebuild:
    case AmbientOcclusion:
    case MotionBlur:
    case DepthOfField:
    case Bloom:
    case FilmGrain:
    case Vignette:
        c = {{"@UI_OPTIONS_OFF", "0"}, {"@UI_OPTIONS_ON", "1"}};
        break;
    case Sharpness:
        c.push_back({"@UI_OPTIONS_OFF", "0"});
        for (int level = RncUpscale::SharpnessMin + 1; level <= RncUpscale::SharpnessMax; ++level)
            c.push_back({std::to_string(level), std::to_string(level)});
        break;
    case Anisotropy:
        for (const int level : RncGraphics::Anisotropies) {
            char label[64];
            std::snprintf(label, sizeof(label), T().anisotropic, level);
            c.push_back({level ? std::string(label) : std::string("@UI_EXTRAS_BOLTSTYLE_0"), std::to_string(level)});
        }
        break;
    case ShadowQuality:
        for (int q = 0; q < RncSettings::ShadowQualityCount; ++q)
            c.push_back({T().shadows[q], std::string(RncSettings::ShadowQualityKeys[q])});
        break;
    case FieldOfView:
        for (int fov = RncSettings::FieldOfViewMin; fov <= RncSettings::FieldOfViewMax; fov += FieldOfViewStep)
            c.push_back({std::to_string(fov) + "%", std::to_string(fov)});
        break;
    case CameraSensitivity:
    case CameraVertical:
        for (int p = RncSettings::CameraSensitivityMin; p <= RncSettings::CameraSensitivityMax; p += CameraStep)
            c.push_back({std::to_string(p) + "%", std::to_string(p)});
        break;
    case Contrast:
        c = {{"@UI_EXTRAS_BOLTSTYLE_0", "standard"}, {T().contrasts[0], "high"}, {T().contrasts[1], "low"}};
        break;
    case WindowMode:
        for (int m = 0; m < RncGraphics::DisplayModeCount; ++m)
            c.push_back({T().window_modes[m], std::string(RncGraphics::DisplayModeKeys[m])});
        break;
    case Upscaler:
        for (int b = 0; b < RncUpscale::BackendCount; ++b) {
            const bool can = b == RncUpscale::Off || b == RncUpscale::Auto ||
                             (backend_check ? backend_check(b) : b == RncUpscale::Fsr3);
            if (!can) continue;
            c.push_back({b == RncUpscale::Off ? std::string("@UI_OPTIONS_OFF")
                                              : b == RncUpscale::Auto ? std::string("@UI_OPTIONS_SPEAKER_AUTOMATIC")
                                                                      : std::string(RncUpscale::BackendNames[b]),
                         std::string(RncUpscale::BackendKeys[b])});
        }
        break;
    case UpscaleQuality: {
        // Native is DLAA (NVIDIA's name) while DLSS is chosen: the setting as the page shows it (the
        // file's, or the variable's when one locks it). Built again on every Show (Choices).
        RncSettings::Values v;
        bool present = LockedBy(Upscaler) != nullptr;
        const std::string upscaler =
            present ? Spelling(Upscaler, RncSettings::Get()) : RncSettings::FileValue("upscaler", &present);
        if (present) RncSettings::Parse(v, "upscaler", upscaler);
        const auto& q = T().qualities;
        const bool dlss = v.upscaler == RncUpscale::Dlss && backend_check && backend_check(RncUpscale::Dlss);
        c = {{q[0], "quality"}, {q[1], "balanced"}, {q[2], "performance"}, {q[3], "ultra_performance"},
             {dlss ? "DLAA" : T().native_aa, "native"}};
        break;
    }
    case AntiAliasing:
        // The game's own as each build has it (1.00 SMAA, 1.09 TAA), and off where it can be.
        if (RncUpscale::AaCanTurnOff(RncUpscale::build)) c = {{"SMAA", "game"}, {"@UI_OPTIONS_OFF", "off"}};
        else c = {{"TAA", "game"}};
        break;
    case OutputResolution:
        c = {{"1080p", "1080p"}, {"1440p", "1440p"}, {"4K", "4k"}, {"@UI_OPTIONS_SPEAKER_AUTOMATIC", "auto"}};
        break;
    case Language: // automatic, then the languages this copy has (RncSettings::AvailableLanguages)
        for (int l = 0; l < RncSettings::LanguageCount; ++l) {
            const int id = RncSettings::LanguageIds[l];
            if (id < 0 || (RncSettings::AvailableLanguages() >> RncSettings::GameLanguage(id) & 1))
                c.push_back({LanguageNames[l], std::string(RncSettings::LanguageKeys[l])});
        }
        break;
    case VoiceLanguage: // automatic, then the voices this copy has (RncSettings::AvailableVoices)
        for (int l = 0; l < RncSettings::VoiceCount; ++l) {
            const int id = RncSettings::VoiceIds[l];
            if (id < 0 || (RncSettings::AvailableVoices() >> id & 1))
                c.push_back({VoiceNames[l], std::string(RncSettings::VoiceKeys[l])});
        }
        break;
    default: break;
    }
    const std::string current = FileSpelling(row);
    bool listed = false;
    for (const Choice& choice : c) listed = listed || choice.value == current;
    // What the file says when it is none of them (a frame rate of its own ...), but never an
    // upscaler this PC cannot run (the row shows the one that runs instead, Show), nor an
    // anti-aliasing this build cannot turn off (the row shows the game's own).
    if (!listed && row != Upscaler && row != AntiAliasing) {
        std::string label = current;
        if (row == FrameRate) label = FpsLabel(std::atoi(current.c_str()));
        if (row == FieldOfView || ControlOf(row) >= 0) label += "%";
        c.push_back({label, current});
    }
    return c;
}

// A row's choices, made once per run so that a page's indices stay valid; UPSCALER QUALITY's again
// each time (only its native label follows the upscaler: the same values in the same order).
const std::vector<Choice>& Choices(int row) {
    if (!is_fixed[row] || row == UpscaleQuality) {
        fixed[row] = Build(row);
        is_fixed[row] = true;
    }
    return fixed[row];
}

std::string Text(const std::string& label, const Localize& localize) {
    if (label.empty() || label[0] != '@') return label;
    std::string own = localize ? localize(label.c_str() + 1) : std::string();
    if (!own.empty()) return own;
    // Without the game's text (tests, another dump): its English words.
    if (label == "@UI_OPTIONS_ON") return "ON";
    if (label == "@UI_OPTIONS_OFF") return "OFF";
    if (label == "@UI_OPTIONS_BRIGHTNESS") return "BRIGHTNESS";
    if (label == "@UI_OPTIONS_SPEAKER_AUTOMATIC") return "AUTOMATIC";
    if (label == "@UI_CHOICE_NONE") return "NONE";
    if (label == "@UI_EXTRAS_BOLTSTYLE_0") return "DEFAULT";
    if (label == "@UI_TITLE_SETTINGS_VIDEO") return "VIDEO OPTIONS";
    if (label == "@UI_TITLE_SETTINGS_CONTROLS") return "CONTROLS";
    if (label == "@UI_TITLE_SETTINGS_GAME") return "GAME OPTIONS";
    return label.substr(1);
}

// Whether a row applies at once: its table entry, and for the game's own options what the loader
// says of them. The upscaler switches live unless this run cannot turn one on (1.00 started
// without one: RncUpscale::State::can_turn_on); then only off does (LiveChoice).
bool Live(int row) {
    if (row == Upscaler) return RncUpscale::State::can_turn_on.load(std::memory_order_relaxed);
    return Rows[row].live && (Rows[row].graphics < 0 || rnc_graphics_live(Rows[row].graphics));
}

// Whether choosing `value` for `row` applies at once.
bool LiveChoice(int row, const std::string& value) {
    return Live(row) || (row == Upscaler && value == RncUpscale::BackendKeys[RncUpscale::Off]);
}

// Whether a row's option works here: the game build's code for the game's own options and the
// camera's speed, the sharpening pass for sharpness; every other row always.
bool Works(int row) {
    if (ControlOf(row) >= 0)
        return controls_check ? controls_check(ControlOf(row)) : rnc_controls_available(ControlOf(row)) != 0;
    if (Rows[row].graphics >= 0)
        return graphics_check ? graphics_check(Rows[row].graphics) : rnc_graphics_available(Rows[row].graphics) != 0;
    if (row == Sharpness) return sharpen_check ? sharpen_check(0) : RncSharpen::Current().available;
    return true;
}

// The running value of a restart-only row (what this start uses).
std::string Running(int row) {
    return Spelling(row, RncSettings::Get());
}

// The upscaler that anti-aliases in place of the game, or nullptr when none is set to (the setting,
// which the renderer follows at the next frame): the one running, else the one the setting picks
// from those that can start here.
const char* AaUpscaler() {
    const int asked = RncSettings::Get().upscaler.load(std::memory_order_relaxed);
    if (asked == RncUpscale::Off) return nullptr;
    const int running = RncSharpen::running_backend.load(std::memory_order_relaxed);
    // Once the renderer has acted on this setting, what runs (none that could start: the game's own
    // AA); before it has (the switch waits for the next frame), what the setting picks.
    if (RncUpscale::State::handled.load() == asked)
        return running == RncUpscale::Off ? nullptr : RncUpscale::BackendNames[running].data();
    const auto can = [](int b) { return backend_check ? backend_check(b) : b == RncUpscale::Fsr3; };
    const RncUpscale::Available a{can(RncUpscale::Fsr3), can(RncUpscale::Fsr4), can(RncUpscale::AmdFsr4),
                                  can(RncUpscale::Dlss)};
    const int picked = RncUpscale::Choose(asked, a);
    return RncUpscale::BackendNames[picked == RncUpscale::Off ? int(RncUpscale::Fsr3) : picked].data();
}

// Whether the next start gives the game other render buffers than this one did: the game sizes them
// only at start (RncUpscale::StartRenderSize), so upscale_quality, and an upscaler turned on or off
// below the output size, wait for it. The next start reads settings.ini, or the variable that sets a key.
bool RenderPending() {
    const auto& run = RncSettings::Get();
    RncSettings::Values next;
    for (const int row : {Upscaler, UpscaleQuality}) {
        bool present = false;
        const std::string value = LockedBy(row) ? Running(row) : RncSettings::FileValue(Rows[row].key, &present);
        if (present || LockedBy(row)) RncSettings::Parse(next, Rows[row].key, value);
    }
    const RncUpscale::Size output{uint32_t(run.output_width), uint32_t(run.output_height)};
    RncUpscale::Size game{RncUpscale::State::game_width, RncUpscale::State::game_height};
    if (!game.width) game = RncUpscale::StartRenderSize(output, run.upscaler, run.upscale_ratio); // before the renderer
    return !(RncUpscale::StartRenderSize(output, next.upscaler, next.upscale_ratio) == game);
}

} // namespace

void SetBackendCheck(BackendCheck check) {
    std::scoped_lock lock{mutex};
    backend_check = std::move(check);
}

void UpscalersChanged() {
    std::scoped_lock lock{mutex};
    upscalers_changed = true;
}

void SetAvailable(Available graphics, Available sharpen) {
    std::scoped_lock lock{mutex};
    graphics_check = std::move(graphics);
    sharpen_check = std::move(sharpen);
}

void SetControlsAvailable(Available controls) {
    std::scoped_lock lock{mutex};
    controls_check = std::move(controls);
}

Page PageOf(int row) {
    for (const int r : GraphicsRows) {
        if (r == row) return GraphicsPage;
    }
    for (const int r : ControlsRows) {
        if (r == row) return ControlsPage;
    }
    for (const int r : GameplayRows) {
        if (r == row) return GameplayPage;
    }
    return VideoPage;
}

std::vector<int> Visible() {
    std::scoped_lock lock{mutex};
    std::vector<int> rows;
    for (const int row : VideoRows) {
        if (Works(row)) rows.push_back(row);
    }
    for (const int row : GraphicsRows) {
        if (Works(row)) rows.push_back(row);
    }
    for (const int row : ControlsRows) {
        if (Works(row)) rows.push_back(row);
    }
    for (const int row : GameplayRows) {
        if (Works(row)) rows.push_back(row);
    }
    return rows;
}

std::string PageTitle(int page, const Localize& localize) {
    std::scoped_lock lock{mutex};
    if (page == ControlsPage) return Text("@UI_TITLE_SETTINGS_CONTROLS", localize);
    if (page == GameplayPage) return Text("@UI_TITLE_SETTINGS_GAME", localize);
    return page == GraphicsPage ? std::string(T().graphics_title) : Text("@UI_TITLE_SETTINGS_VIDEO", localize);
}

void SetLanguage(int id) {
    std::scoped_lock lock{mutex};
    page_language = id;
}

bool RowPending(int row);

std::string AlertText() {
    std::scoped_lock lock{mutex};
    // The rows waiting for the next start by name, before the message.
    std::string names;
    for (int row = 0; row < RowCount; ++row)
        if (T().labels[row] && RowPending(row)) names += (names.empty() ? "" : ", ") + std::string(T().labels[row]);
    return names.empty() ? T().alert : names + ". " + T().alert;
}

void Reset() {
    std::scoped_lock lock{mutex};
    for (int r = 0; r < RowCount; ++r) {
        fixed[r].clear();
        is_fixed[r] = false;
    }
    upscalers_changed = false;
}

View Show(int row, const Localize& localize) {
    View view;
    if (row < 0 || row >= RowCount) return view;
    std::scoped_lock lock{mutex};
    const Texts& texts = T();
    view.label = texts.labels[row] ? std::string(texts.labels[row]) : Text("@UI_OPTIONS_BRIGHTNESS", localize);
    if (row == Brightness) {
        view.kind = 's';
        view.id = BrightnessId;
        view.info = texts.infos[row];
        return view;
    }
    view.id = FirstId + row;
    if (row == Upscaler && upscalers_changed) {
        is_fixed[row] = false;
        upscalers_changed = false;
    }
    const auto& choices = Choices(row);
    const char* env = LockedBy(row);
    // A locked row shows the value in effect; the others what settings.ini holds.
    const std::string current = env ? Running(row) : FileSpelling(row);
    int selected = -1;
    for (size_t i = 0; i < choices.size(); ++i) {
        if (choices[i].value == current) selected = int(i);
    }
    if (selected < 0 && row == Upscaler) { // one this PC cannot run: the one it falls back to (Choose)
        const auto can = [](int b) { return backend_check ? backend_check(b) : b == RncUpscale::Fsr3; };
        RncSettings::Values v;
        RncSettings::Parse(v, "upscaler", current);
        const RncUpscale::Available a{can(RncUpscale::Fsr3), can(RncUpscale::Fsr4), can(RncUpscale::AmdFsr4),
                                      can(RncUpscale::Dlss)};
        const int fallback = RncUpscale::Choose(v.upscaler, a);
        for (size_t i = 0; i < choices.size(); ++i) {
            if (choices[i].value == RncUpscale::BackendKeys[fallback]) selected = int(i);
        }
    }
    if (env) {
        view.locked = true;
        view.choices = {selected >= 0 ? Text(choices[selected].label, localize) : current};
        view.selected = 0;
        char text[512];
        std::snprintf(text, sizeof(text), texts.locked, env);
        view.info = text;
        return view;
    }
    // The anti-aliasing while an upscaler does it: locked to that upscaler's name (a choice made on a
    // page built before is still saved, and applies once the upscaler is off).
    if (row == AntiAliasing) {
        if (const char* upscaler = AaUpscaler()) {
            view.locked = true;
            view.choices = {upscaler};
            view.selected = 0;
            char text[512];
            std::snprintf(text, sizeof(text), texts.aa_upscaler, upscaler);
            view.info = text;
            return view;
        }
    }
    for (const Choice& choice : choices) view.choices.push_back(Text(choice.label, localize));
    view.selected = selected < 0 ? 0 : selected;
    view.info = row == AntiAliasing && !RncUpscale::AaCanTurnOff(RncUpscale::build) ? texts.aa_taa : texts.infos[row];
    if (!Live(row)) view.info += std::string(" ") + texts.restart;
    return view;
}

int Choose(int row, int index) {
    if (row < 0 || row >= RowCount || row == Brightness) return -1;
    std::scoped_lock lock{mutex};
    const auto& choices = Choices(row);
    if (LockedBy(row) || index < 0 || index >= int(choices.size())) return -1;
    const std::string& value = choices[index].value;
    if (value == FileSpelling(row)) return 0;
    if (!RncSettings::SaveKeys({{Rows[row].key, value}})) return -1;
    if (LiveChoice(row, value)) {
        // the window, the presenter and the upscaler (RncUpscaler::Switch, next frame) follow
        RncSettings::Parse(RncSettings::Get(), Rows[row].key, value);
        if (Rows[row].graphics >= 0) rnc_graphics_apply();          // the loader writes it into the game
        if (ControlOf(row) >= 0) rnc_controls_apply();
    }
    return 1;
}

// Whether a row's saved value waits for the next start (the mutex held).
bool RowPending(int row) {
    if (row == UpscaleQuality) return RenderPending();
    // The upscaler: a choice this run could not switch to stays different from the running one.
    if (row == Brightness || (Live(row) && row != Upscaler) || LockedBy(row) || !Works(row)) return false;
    return FileSpelling(row) != Running(row);
}

int PendingRestart() {
    std::scoped_lock lock{mutex};
    int pending = 0;
    for (int row = 0; row < RowCount; ++row) pending += RowPending(row);
    return pending;
}

} // namespace RncDisplayPage

namespace {
// The page's texts go into the game's htmlText fields.
std::string Html(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '\t' || c == '|') out += ' '; // the row format's separators
        else out += c;
    }
    return out;
}
int Copy(const std::string& text, char* out, size_t size) {
    if (!out || !size) return 0;
    const size_t n = std::min(text.size(), size - 1);
    std::memcpy(out, text.data(), n);
    out[n] = 0;
    return int(n);
}
RncDisplayPage::Localize Wrap(const char* (*localize)(const char*, void*), void* ctx) {
    return [=](const char* key) {
        const char* text = localize ? localize(key, ctx) : nullptr;
        return std::string(text ? text : "");
    };
}
} // namespace

// rnc: the C side (src/runtime_display_page.c, gpu/rnc_gpu.h).
extern "C" int rnc_display_rows(void) {
    return int(RncDisplayPage::Visible().size());
}

extern "C" int rnc_display_row(int index, char* out, size_t size, const char* (*localize)(const char*, void*), void* ctx) {
    const auto rows = RncDisplayPage::Visible();
    if (index < 0 || index >= int(rows.size())) return 0;
    const int row = rows[index];
    const auto loc = Wrap(localize, ctx);
    const auto v = RncDisplayPage::Show(row, loc);
    const int page = RncDisplayPage::PageOf(row);
    std::string text = std::string(1, v.kind) + "\t" + std::to_string(v.id) + "\t" + Html(v.label) + "\t";
    text += v.kind == 's' ? std::string("0.5") : std::to_string(v.selected);
    text += "\t";
    for (size_t i = 0; i < v.choices.size(); ++i) text += (i ? "|" : "") + Html(v.choices[i]);
    text += std::string("\t") + RncDisplayPage::PageKeys[page] + "\t" + Html(RncDisplayPage::PageTitle(page, loc));
    return Copy(text, out, size);
}

namespace {
// The page row of option `id` (its brightness, or 200 and up), -1 for an option of the game's.
int RowOf(int id) {
    const int row = id == RncDisplayPage::BrightnessId ? int(RncDisplayPage::Brightness) : id - RncDisplayPage::FirstId;
    return row >= 0 && row < RncDisplayPage::RowCount ? row : -1;
}
} // namespace

extern "C" int rnc_display_info(int id, char* out, size_t size, const char* (*localize)(const char*, void*), void* ctx) {
    const int row = RowOf(id);
    if (row < 0) return Copy("", out, size);
    return Copy(Html(RncDisplayPage::Show(row, Wrap(localize, ctx)).info), out, size);
}

extern "C" int rnc_display_title(int id, char* out, size_t size, const char* (*localize)(const char*, void*), void* ctx) {
    const int row = RowOf(id);
    if (row < 0) return Copy("", out, size);
    return Copy(Html(RncDisplayPage::PageTitle(RncDisplayPage::PageOf(row), Wrap(localize, ctx))), out, size);
}

extern "C" int rnc_display_choose(int id, int index) {
    return RncDisplayPage::Choose(id - RncDisplayPage::FirstId, index);
}

extern "C" int rnc_display_alert(char* out, size_t size) {
    return Copy(Html(RncDisplayPage::AlertText()), out, size);
}

extern "C" int rnc_display_pending_restart(void) {
    return RncDisplayPage::PendingRestart();
}