// The Windows port's options screen, reachable from the pause menu's new "Opciones" button.
//
// PauseMenu calls port_options_turnSelecting once a turn while it waits for a choice (game thread; it reads the D-pad and the
// pointer and returns true while the panel owns the input), port_options_control from control() (the panel only shows during
// the Selecting nerve), and port_options_draw after its layout (GX, in the game's fonts and colours). Values live in
// options.ini next to the executable; port_options_apply_startup reads it before the renderer and the audio system start.
//
// The paint is plain GX triangles plus nw4r::ut::CharWriter, the same writer the pause menu's text boxes use: no new art.
// The screen is a carousel: the selected option's name and a one-line description sit at the top, then three rounded pills
// show the previous value, the current value (large, in the middle) and the next value. Up/Down pick the option, Left/Right
// (or a click on a pill) change it. Rows: windowed / fullscreen / borderless fullscreen, the Hor+ widescreen expansion on
// screens wider than 16:9, internal resolution from the Wii's
// own 640x456 up to 4K, the game's language (the disc's own texts, applied next time it opens), and the picture rate capped
// to 30 or 60 fps (the game's own clock is 60 Hz, so those are the only rates that exist; 120 / 240 are not offered). The anti-aliasing switch turns on the renderer's own whole-picture edge smoothing
// (GXV_EDGE_AA, vgx: FXAA-style, live).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include <revolution/gx.h>
#include <revolution/mtx.h>

#include "Game/AudioLib/AudParams.hpp"
#include "Game/AudioLib/AudSystem.hpp"
#include "Game/Screen/ButtonPaneController.hpp"
#include "Game/Screen/LayoutActor.hpp"
#include "Game/Screen/LayoutManager.hpp"
#include "Game/Util/GamePadUtil.hpp"
#include "Game/Util/LayoutUtil.hpp"
#include "Game/Util/ScreenUtil.hpp"
#include "Game/Util/SoundUtil.hpp"
#include "Game/Util/StarPointerUtil.hpp"
#include "Game/Util/SystemUtil.hpp"
#include "nw4r/lyt/pane.h"
#include "nw4r/ut/CharWriter.h"
#include "nw4r/ut/Font.h"

#include "port/port.h"
#include "port/screen_aspect.h"
#include "port/touch_overlay.h"
#include "vgx_cmd.h"

// The handheld ports have their own panel (settings_panel.cpp); this one is the desktop's.
extern "C" int port_handheld(void);
// win_vgx_host.cpp: the present hook's FPS tile switch and the 30 fps cap.
extern "C" void win_set_fps_overlay(int on);
extern "C" void win_set_fps_limit(int limit);
// win_main.cpp: windowed (0), exclusive fullscreen (1) or borderless fullscreen (2).
extern "C" void win_set_screen_mode(int mode);
extern "C" int win_get_screen_mode(void);
// win_main.cpp: the left mouse button, edge-latched until the panel reads it (so a click can select a carousel pill without
// a gamepad B press doing the same).
extern "C" int win_pointer_pressed(void);
// win_main.cpp / android_touch.cpp: the star pointer in normalized coordinates (-1..1, x right, y down).
extern "C" int port_pointer_norm(float* x, float* y);

namespace {

// ---------------------------------------------------------------- the values
// The renderer reads its internal size from the environment, and only Windows
// has _putenv_s.
static void SetEnvironment(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

struct Options {
    int wide;        // 0/1: Hor+ expansion on screens wider than 16:9
    int fpsOverlay;  // 0/1
    int sfx;         // 0..10 (tenths, 10 = 100 %)
    int bgm;         // 0..10
    int res;         // kRes index
    int fpsLimit;    // one of kFpsLimits
    int aaMode;      // kAaModes index (0 off, 1 FXAA, 2 FXAA soft, 3 MSAA 2x, 4 MSAA 4x)
    int screenMode;  // 0 windowed, 1 fullscreen, 2 borderless fullscreen
    char language[16];  // the disc's `language` name (dvd.cpp), empty = the disc's own first one
    PortTouchOverlay touch;  // the Android touch overlay's look, placement and control sizes
};
PortTouchOverlay DefaultTouch() {
    PortTouchOverlay o{};
    port_touch_overlay_defaults(&o);
    return o;
}
Options sOpt = {1, 1, 10, 10, 1, 60, 0, 0, "", DefaultTouch()};
bool sLoaded = false;

struct ResOption {
    int w, h;
    const char* label;
};
// The render sizes PC games offer, from the Wii's own framebuffer to 4K. All are 16:9 apart from the native 640x456, so the
// layout (which switches to 16:9 when the screen is wider) keeps its proportions at every step.
const ResOption kRes[] = {
    {640, 456, "640x456 (Wii)"},
    {1280, 720, "1280x720 (HD)"},
    {1366, 768, "1366x768"},
    {1600, 900, "1600x900 (HD+)"},
    {1920, 1080, "1920x1080 (FHD)"},
    {2560, 1440, "2560x1440 (QHD)"},
    {3200, 1800, "3200x1800 (QHD+)"},
    {3840, 2160, "3840x2160 (4K)"},
};
const int kResCount = static_cast<int>(sizeof(kRes) / sizeof(kRes[0]));

// The picture-rate caps the row cycles. The game runs its turns on a 60 Hz clock, so 60 is the ceiling and 30 shows every
// other display copy; higher values (120, 240) could never change the rate and were removed.
const int kFpsLimits[] = {30, 60};
const int kFpsLimitCount = static_cast<int>(sizeof(kFpsLimits) / sizeof(kFpsLimits[0]));

int FpsLimitIndex(int limit) {
    for (int i = 0; i < kFpsLimitCount; i++) {
        if (kFpsLimits[i] == limit) return i;
    }
    return 1;  // 60
}

// ---- the panel
bool sOpen = false;
bool sSelecting = false;
int sSel = 0;
// The full-screen "Touch overlay" submenu (Android only): sTouchSub is true while it replaces the carousel; sTouchSel
// is the row it edits. sTouchWasEditing follows the Android drag latch so a drag is saved once when the finger lifts.
bool sTouchSub = false;
int sTouchSel = 0;
bool sTouchWasEditing = false;
// Mirrors of the above for the Android touch module (activity/render threads) to poll without data races.
std::atomic<int> sOpenAtomic{0};
std::atomic<int> sSubAtomic{0};
void PublishOpenState() {
    sOpenAtomic.store(sOpen ? 1 : 0, std::memory_order_release);
    sSubAtomic.store(sOpen && sTouchSub ? 1 : 0, std::memory_order_release);
}
float sFade = 0.0f;       // 0..1, the entrance fade (the texts and the native pills)
float sContentAlpha = 1.0f;  // the carousel's own fade during a movement animation
// The movement animation: changing the option slides the block vertically, changing a value slides the carousel
// horizontally. sAnimT runs 0 (just started) to 1 (settled).
float sAnimT = 1.0f;
int sAnimKind = 0;  // 1 = value change, 2 = option change
int sAnimSign = 1;
float sOffX = 0.0f;  // the option block's current slide, shared by the paint and the native pills
float sOffY = 0.0f;
float sEnterY = 0.0f;  // the entrance animation: the whole block slides down as it fades in
int sPendingRes = -1;     // (a change asked of the back end, waiting for the render thread)
int sPendingTurns = 0;
// The rows: the picture's own settings, the game's language, its overlays and the sound; the Android build adds the
// touch controls' look and placement at the end. The other platforms keep the same table (unused rows) so the file
// builds with the same code everywhere.
const int kAllRows = 10;
#ifdef __ANDROID__
const int kRows = kAllRows;
#else
const int kRows = 9;
#endif
enum Row {
    ROW_RES = 0, ROW_SCREEN, ROW_WIDE, ROW_LANGUAGE, ROW_AA, ROW_LIMIT, ROW_FPS, ROW_SFX, ROW_BGM,
    ROW_TOUCH_OVERLAY
};
// The rows of the full-screen "Touch overlay" submenu (Android only).
enum TouchRow {
    T_OPACITY = 0, T_SCALE, T_POS_X, T_POS_Y,
    T_JOY_SIZE, T_DPAD_SIZE, T_BUTTON_SIZE, T_START_SIZE, T_BUTTON_GAP, T_STICK_TRAVEL,
    T_LEFT_X, T_LEFT_Y, T_RIGHT_X, T_RIGHT_Y,
    T_RESET,
    T_COUNT
};
const int kTouchRowCount = T_COUNT;

const int kScreenModeCount = 3;

// The antialiasing choices. 1 and 2 are the renderer's own FXAA (GXV_EDGE_AA) at the stock sharpness and a softer,
// wider variant; 3 and 4 multisample the EFB itself (2x / 4x), which smooths the 3D geometry rather than the finished
// picture. The two cannot be combined: the FXAA pass is skipped on a multisampled EFB.
const int kAaModeCount = 5;

// The Options screen speaks the language the game runs in: the disc's own
// texts and font, so the panel reads like the rest of the game.  The words are
// in the running language (dvd.cpp, port_language_running), not in the one just
// chosen here: that one only takes effect when the game restarts, which is what
// the notice on closing the panel says.
enum UiLang { UI_EN = 0, UI_ES, UI_FR, UI_DE, UI_IT, UI_JA, UI_KO, UI_COUNT };

struct UiStrings {
    const char* title;
    const char* rows[kAllRows];       // ROW_RES .. ROW_TOUCH_POS_Y
    const char* descs[kAllRows];
    const char* screenModes[3];
    const char* aaModes[5];
    const char* yes;
    const char* no;
    const char* hint;
    const char* back;
    const char* restart;
    const char* languages[8];  // english, french, german, spanish, italian, japanese, korean, dutch
    // The "Touch overlay" submenu (Android).
    const char* touchOpen;
    const char* touchTitle;
    const char* touchPreview;
    const char* touchRows[kTouchRowCount];
    const char* touchDescs[kTouchRowCount];
    const char* touchHint;
};

static const UiStrings kUi[UI_COUNT] = {
    {
        "OPTIONS",
        {"Internal resolution", "Screen mode", "Wide screen (Hor+)", "Game language", "Anti-aliasing", "FPS limit",
         "Show FPS", "Effects volume", "Music volume", "Touch overlay"},
        {"Resolution the game is drawn at: higher is sharper.", "A window, full screen or borderless.",
         "On screens wider than 16:9, widens the view instead of stretching.",
         "Language of the game's texts; applied when it restarts.",
         "Smooths edges: FXAA over the whole picture or MSAA on the geometry.", "Maximum frames per second.",
         "Shows FPS and GPU use in a corner.", "Sound effects volume.", "Music volume.",
         "Size, opacity, position and buttons of the on-screen controls."},
        {"Windowed", "Full screen", "Borderless"},
        {"Off", "FXAA", "FXAA soft", "MSAA 2x", "MSAA 4x"},
        "Yes",
        "No",
        "Up/Down: option    Left/Right or click: change    A: change    B: back",
        "Back",
        "To apply the language, the game must be restarted.",
        {"English", "French", "German", "Spanish", "Italian", "Japanese", "Korean", "Dutch"},
        "Open",
        "TOUCH OVERLAY",
        "Preview",
        {"Opacity", "General size", "Position X", "Position Y", "Joystick size", "D-pad size", "Button size",
         "Start size", "Button spacing", "Stick travel", "Left block X", "Left block Y", "Right block X",
         "Right block Y", "Reset to defaults"},
        {"Transparency of the on-screen buttons.", "Overall size of the on-screen controls.",
         "Moves every control left or right.", "Moves every control up or down.",
         "Size of the movement stick and its knob.", "Size of the D-pad.",
         "Size of the A, B, C, Z and Spin buttons.", "Size of the Start button.",
         "Distance between the action buttons.", "How far the stick knob travels when tilted.",
         "Moves the stick and D-pad block left or right.", "Moves the stick and D-pad block up or down.",
         "Moves the buttons and Start block left or right.", "Moves the buttons and Start block up or down.",
         "Restores every touch overlay setting to its default value."},
        "Up/Down: row    Left/Right, +/- or A: change    Drag the controls to move them    B: back",
    },
    {
        "OPCIONES",
        {"Resolución interna", "Modo de pantalla", "Pantalla ancha (Hor+)", "Idioma del juego", "Antialiasing",
         "Límite de FPS", "Mostrar FPS", "Volumen efectos", "Volumen música", "Overlay táctil"},
        {"Tamaño al que se dibuja el juego: más alto, más nítido.", "Una ventana, pantalla completa o sin bordes.",
         "En pantallas más anchas que 16:9, amplía la vista en vez de estirarla.",
         "Idioma de los textos del juego; se aplica al reiniciarlo.",
         "Suaviza los bordes: FXAA en toda la imagen o MSAA en la geometría.", "Fotogramas por segundo máximos.",
         "Muestra los FPS y el uso de la GPU en una esquina.", "Volumen de los efectos de sonido.",
         "Volumen de la música.", "Tamaño, opacidad, posición y botones de los controles en pantalla."},
        {"Ventana", "Pantalla completa", "Sin bordes"},
        {"No", "FXAA", "FXAA suave", "MSAA 2x", "MSAA 4x"},
        "Sí",
        "No",
        "Arriba/Abajo: opción    Izquierda/Derecha o clic: cambiar    A: cambiar    B: volver",
        "Volver",
        "Para aplicar el idioma se debe reiniciar el juego.",
        {"Inglés", "Francés", "Alemán", "Español", "Italiano", "Japonés", "Coreano", "Holandés"},
        "Abrir",
        "OVERLAY TÁCTIL",
        "Vista previa",
        {"Opacidad", "Tamaño general", "Posición X", "Posición Y", "Tamaño del joystick", "Tamaño de la cruceta",
         "Tamaño de botones", "Tamaño de Start", "Separación entre botones", "Recorrido del stick",
         "Bloque izquierdo X", "Bloque izquierdo Y", "Bloque derecho X", "Bloque derecho Y",
         "Volver a predeterminado"},
        {"Transparencia de los botones en pantalla.", "Tamaño general de los controles en pantalla.",
         "Mueve todos los controles a izquierda o derecha.", "Mueve todos los controles arriba o abajo.",
         "Tamaño del joystick y su palanca.", "Tamaño de la cruceta.",
         "Tamaño de los botones A, B, C, Z y Spin.", "Tamaño del botón Start.",
         "Distancia entre los botones de acción.", "Cuánto se mueve la palanca al inclinarla.",
         "Mueve el bloque del stick y la cruceta a izquierda o derecha.",
         "Mueve el bloque del stick y la cruceta arriba o abajo.",
         "Mueve el bloque de botones y Start a izquierda o derecha.",
         "Mueve el bloque de botones y Start arriba o abajo.",
         "Restablece todos los ajustes del overlay táctil a sus valores predeterminados."},
        "Arriba/Abajo: fila    Izq./Der., +/- o A: cambiar    Arrastra los controles para moverlos    B: volver",
    },
    {
        "OPTIONS",
        {"Résolution interne", "Mode d'écran", "Écran large (Hor+)", "Langue du jeu", "Anticrénelage",
         "Limite d'IPS", "Afficher les IPS", "Volume des effets", "Volume de la musique", "Overlay tactile"},
        {"Résolution de rendu du jeu : plus haut, plus net.", "Fenêtre, plein écran ou sans bordures.",
         "Sur les écrans plus larges que 16:9, élargit la vue au lieu de l'étirer.",
         "Langue des textes du jeu ; appliquée au redémarrage.",
         "Adoucit les bords : FXAA sur toute l'image ou MSAA sur la géométrie.",
         "Nombre maximal d'images par seconde.", "Affiche les IPS et l'usage du GPU dans un coin.",
         "Volume des effets sonores.", "Volume de la musique.",
         "Taille, opacité, position et boutons des commandes à l'écran."},
        {"Fenêtre", "Plein écran", "Sans bordures"},
        {"Non", "FXAA", "FXAA doux", "MSAA 2x", "MSAA 4x"},
        "Oui",
        "Non",
        "Haut/Bas : option    Gauche/Droite ou clic : changer    A : changer    B : retour",
        "Retour",
        "Pour appliquer la langue, le jeu doit être redémarré.",
        {"Anglais", "Français", "Allemand", "Espagnol", "Italien", "Japonais", "Coréen", "Néerlandais"},
        "Ouvrir",
        "OVERLAY TACTILE",
        "Aperçu",
        {"Opacité", "Taille générale", "Position X", "Position Y", "Taille du joystick", "Taille de la croix",
         "Taille des boutons", "Taille de Start", "Espacement des boutons", "Course du joystick",
         "Bloc gauche X", "Bloc gauche Y", "Bloc droit X", "Bloc droit Y",
         "Rétablir les valeurs par défaut"},
        {"Transparence des boutons à l'écran.", "Taille générale des commandes à l'écran.",
         "Déplace toutes les commandes à gauche ou à droite.", "Déplace toutes les commandes vers le haut ou le bas.",
         "Taille du joystick et de sa tige.", "Taille de la croix directionnelle.",
         "Taille des boutons A, B, C, Z et Spin.", "Taille du bouton Start.",
         "Distance entre les boutons d'action.", "Distance parcourue par la tige du joystick.",
         "Déplace le bloc joystick et croix à gauche ou à droite.",
         "Déplace le bloc joystick et croix vers le haut ou le bas.",
         "Déplace le bloc boutons et Start à gauche ou à droite.",
         "Déplace le bloc boutons et Start vers le haut ou le bas.",
         "Rétablit tous les réglages de l'overlay tactile à leurs valeurs par défaut."},
        "Haut/Bas : ligne    Gauche/Droite, +/- ou A : changer    Glissez les contrôles pour les déplacer    B : retour",
    },
    {
        "OPTIONEN",
        {"Interne Auflösung", "Bildschirmmodus", "Breitbild (Hor+)", "Spielsprache", "Kantenglättung",
         "FPS-Limit", "FPS anzeigen", "Effektlautstärke", "Musiklautstärke", "Touch-Overlay"},
        {"Auflösung, in der das Spiel gezeichnet wird: höher ist schärfer.", "Ein Fenster, Vollbild oder randlos.",
         "Auf Bildschirmen breiter als 16:9 wird die Sicht erweitert statt gestreckt.",
         "Sprache der Spieltexte; wird beim Neustart angewendet.",
         "Glättet Kanten: FXAA für das ganze Bild oder MSAA für die Geometrie.", "Maximale Bilder pro Sekunde.",
         "Zeigt FPS und GPU-Auslastung in einer Ecke.", "Lautstärke der Soundeffekte.", "Lautstärke der Musik.",
         "Größe, Deckkraft, Position und Tasten der Bildschirm-Bedienung."},
        {"Fenster", "Vollbild", "Randlos"},
        {"Aus", "FXAA", "FXAA weich", "MSAA 2x", "MSAA 4x"},
        "Ja",
        "Nein",
        "Hoch/Runter: Option    Links/Rechts oder Klick: ändern    A: ändern    B: zurück",
        "Zurück",
        "Um die Sprache anzuwenden, muss das Spiel neu gestartet werden.",
        {"Englisch", "Französisch", "Deutsch", "Spanisch", "Italienisch", "Japanisch", "Koreanisch", "Niederländisch"},
        "Öffnen",
        "TOUCH-OVERLAY",
        "Vorschau",
        {"Deckkraft", "Gesamtgröße", "Position X", "Position Y", "Joystick-Größe", "Steuerkreuzgröße",
         "Knopfgröße", "Start-Größe", "Knopfabstand", "Stick-Weg", "Linker Block X", "Linker Block Y",
         "Rechter Block X", "Rechter Block Y", "Auf Standard zurücksetzen"},
        {"Transparenz der Schaltflächen auf dem Bildschirm.",
         "Gesamtgröße der Bedienelemente auf dem Bildschirm.",
         "Verschiebt alle Bedienelemente nach links oder rechts.",
         "Verschiebt alle Bedienelemente nach oben oder unten.", "Größe des Joysticks und seines Knopfs.",
         "Größe des Steuerkreuzes.", "Größe der Tasten A, B, C, Z und Spin.", "Größe der Start-Taste.",
         "Abstand zwischen den Aktionstasten.", "Wie weit der Joystick-Knopf ausschlägt.",
         "Verschiebt Joystick und Steuerkreuz nach links oder rechts.",
         "Verschiebt Joystick und Steuerkreuz nach oben oder unten.",
         "Verschiebt Tasten und Start nach links oder rechts.", "Verschiebt Tasten und Start nach oben oder unten.",
         "Setzt alle Einstellungen des Touch-Overlays auf die Standardwerte zurück."},
        "Hoch/Runter: Zeile    Links/Rechts, +/- oder A: ändern    Bedienelemente zum Verschieben ziehen    B: zurück",
    },
    {
        "OPZIONI",
        {"Risoluzione interna", "Modalità schermo", "Schermo largo (Hor+)", "Lingua del gioco", "Antialiasing",
         "Limite FPS", "Mostra FPS", "Volume effetti", "Volume musica", "Overlay tattile"},
        {"Risoluzione di disegno del gioco: più alta è più nitida.", "Una finestra, schermo intero o senza bordi.",
         "Sugli schermi più larghi di 16:9 allarga la visuale invece di stirarla.",
         "Lingua dei testi del gioco; si applica al riavvio.",
         "Addolcisce i bordi: FXAA su tutta l'immagine o MSAA sulla geometria.",
         "Fotogrammi al secondo massimi.", "Mostra FPS e uso della GPU in un angolo.", "Volume degli effetti sonori.",
         "Volume della musica.", "Dimensione, opacità, posizione e pulsanti dei controlli sullo schermo."},
        {"Finestra", "Schermo intero", "Senza bordi"},
        {"No", "FXAA", "FXAA morbido", "MSAA 2x", "MSAA 4x"},
        "Sì",
        "No",
        "Su/Giù: opzione    Sinistra/Destra o clic: cambia    A: cambia    B: indietro",
        "Indietro",
        "Per applicare la lingua, il gioco deve essere riavviato.",
        {"Inglese", "Francese", "Tedesco", "Spagnolo", "Italiano", "Giapponese", "Coreano", "Olandese"},
        "Apri",
        "OVERLAY TATTILE",
        "Anteprima",
        {"Opacità", "Dimensione generale", "Posizione X", "Posizione Y", "Dimensione joystick",
         "Dimensione croce", "Dimensione pulsanti", "Dimensione Start", "Spaziatura pulsanti",
         "Corsa dello stick", "Blocco sinistro X", "Blocco sinistro Y", "Blocco destro X", "Blocco destro Y",
         "Ripristina predefiniti"},
        {"Trasparenza dei pulsanti sullo schermo.", "Dimensione generale dei controlli sullo schermo.",
         "Sposta tutti i controlli a sinistra o a destra.", "Sposta tutti i controlli in alto o in basso.",
         "Dimensione dello stick e della leva.", "Dimensione della croce direzionale.",
         "Dimensione dei pulsanti A, B, C, Z e Spin.", "Dimensione del pulsante Start.",
         "Distanza tra i pulsanti d'azione.", "Quanto si sposta la leva dello stick.",
         "Sposta il blocco stick e croce a sinistra o a destra.",
         "Sposta il blocco stick e croce in alto o in basso.",
         "Sposta il blocco pulsanti e Start a sinistra o a destra.",
         "Sposta il blocco pulsanti e Start in alto o in basso.",
         "Ripristina tutte le impostazioni dell'overlay tattile ai valori predefiniti."},
        "Su/Giù: riga    Sinistra/Destra, +/- o A: cambia    Trascina i controlli per spostarli    B: indietro",
    },
    {
        "オプション",
        {"内部解像度", "画面モード", "ワイド画面 (Hor+)", "ゲームの言語", "アンチエイリアス", "FPS上限", "FPS表示",
         "効果音の音量", "音楽の音量", "タッチオーバーレイ"},
        {"ゲームを描画する解像度です。高いほど精細になります。", "ウィンドウ、全画面、ボーダーレスから選びます。",
         "16:9より広い画面では、映像を引き伸ばさず視野を広げます。",
         "ゲーム内テキストの言語です。再起動すると適用されます。",
         "輪郭を滑らかにします。FXAAは画像全体、MSAAは3D形状に適用されます。", "1秒あたりの最大フレーム数です。",
         "画面の隅にFPSとGPU使用率を表示します。", "効果音の音量です。", "音楽の音量です。",
         "画面上の操作部品の大きさ、透明度、位置、ボタンです。"},
        {"ウィンドウ", "全画面", "ボーダーレス"},
        {"なし", "FXAA", "FXAA (ソフト)", "MSAA 2x", "MSAA 4x"},
        "はい",
        "いいえ",
        "上下: 項目    左右またはクリック: 変更    A: 変更    B: 戻る",
        "戻る",
        "言語を反映するにはゲームを再起動する必要があります。",
        {"英語", "フランス語", "ドイツ語", "スペイン語", "イタリア語", "日本語", "韓国語", "オランダ語"},
        "開く",
        "タッチオーバーレイ",
        "プレビュー",
        {"不透明度", "全体の大きさ", "横位置", "縦位置", "スティックの大きさ", "十字キーの大きさ",
         "ボタンの大きさ", "スタートの大きさ", "ボタンの間隔", "スティックの可動域", "左ブロック横",
         "左ブロック縦", "右ブロック横", "右ブロック縦", "初期設定に戻す"},
        {"画面上のボタンの透明度です。", "画面上の操作部品全体の大きさです。",
         "すべての操作部品を左右に動かします。", "すべての操作部品を上下に動かします。",
         "スティックとつまみの大きさです。", "十字キーの大きさです。",
         "A、B、C、Z、スピンのボタンの大きさです。", "スタートボタンの大きさです。",
         "アクションボタンの間隔です。", "スティックを倒したときのつまみの移動量です。",
         "スティックと十字キーのまとまりを左右に動かします。",
         "スティックと十字キーのまとまりを上下に動かします。",
         "ボタンとスタートのまとまりを左右に動かします。",
         "ボタンとスタートのまとまりを上下に動かします。",
         "タッチオーバーレイのすべての設定を初期値に戻します。"},
        "上下: 項目    左右、+/-、A: 変更    操作部品をドラッグして移動    B: 戻る",
    },
    {
        "옵션",
        {"내부 해상도", "화면 모드", "와이드 화면 (Hor+)", "게임 언어", "안티앨리어싱", "FPS 제한", "FPS 표시",
         "효과음 볼륨", "음악 볼륨", "터치 오버레이"},
        {"게임을 그리는 해상도입니다. 높을수록 선명합니다.", "창, 전체 화면, 테두리 없음을 선택합니다.",
         "16:9보다 넓은 화면에서는 영상을 늘리지 않고 시야를 넓힙니다.",
         "게임 텍스트의 언어입니다. 재시작하면 적용됩니다.",
         "가장자리를 부드럽게 합니다. FXAA는 전체 화면, MSAA는 3D 형상에 적용됩니다.", "초당 최대 프레임 수입니다.",
         "화면 모서리에 FPS와 GPU 사용량을 표시합니다.", "효과음 볼륨입니다.", "음악 볼륨입니다.",
         "화면 조작부의 크기, 불투명도, 위치, 버튼입니다."},
        {"창", "전체 화면", "테두리 없음"},
        {"끔", "FXAA", "FXAA 부드럽게", "MSAA 2x", "MSAA 4x"},
        "예",
        "아니요",
        "위/아래: 항목    좌/우 또는 클릭: 변경    A: 변경    B: 뒤로",
        "뒤로",
        "언어를 적용하려면 게임을 다시 시작해야 합니다.",
        {"영어", "프랑스어", "독일어", "스페인어", "이탈리아어", "일본어", "한국어", "네덜란드어"},
        "열기",
        "터치 오버레이",
        "미리보기",
        {"불투명도", "전체 크기", "가로 위치", "세로 위치", "스틱 크기", "십자 키 크기", "버튼 크기",
         "시작 버튼 크기", "버튼 간격", "스틱 이동 범위", "왼쪽 블록 가로", "왼쪽 블록 세로",
         "오른쪽 블록 가로", "오른쪽 블록 세로", "기본값으로 되돌리기"},
        {"화면 버튼의 투명도입니다.", "화면 조작부 전체의 크기입니다.",
         "모든 조작부를 좌우로 움직입니다.", "모든 조작부를 위아래로 움직입니다.",
         "스틱과 손잡이의 크기입니다.", "십자 키의 크기입니다.",
         "A, B, C, Z, 스핀 버튼의 크기입니다.", "시작 버튼의 크기입니다.",
         "동작 버튼 사이의 간격입니다.", "스틱을 기울였을 때 손잡이가 움직이는 거리입니다.",
         "스틱과 십자 키 묶음을 좌우로 움직입니다.", "스틱과 십자 키 묶음을 위아래로 움직입니다.",
         "버튼과 시작 묶음을 좌우로 움직입니다.", "버튼과 시작 묶음을 위아래로 움직입니다.",
         "터치 오버레이의 모든 설정을 기본값으로 되돌립니다."},
        "위/아래: 항목    좌/우, +/- 또는 A: 변경    조작부를 드래그해 이동    B: 뒤로",
    },
};

UiLang sUiLang = UI_EN;
const UiStrings& Strings() { return kUi[sUiLang]; }

void ApplyAAMode();

const char* const kFile = "options.ini";

void EnsureLoaded();

// UTF-8 -> UTF-16 for the game's own font: the panel's words now carry
// accents (Español, Zurück) and, in Japanese or Korean, their own scripts.
int Utf8ToWide(const char* text, char16_t* out, int max) {
    int n = 0;
    for (int i = 0; text[i] && n < max - 2; i++) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        unsigned int cp = c;
        int extra = 0;
        if (c >= 0xF0) {
            cp = c & 0x07u;
            extra = 3;
        } else if (c >= 0xE0) {
            cp = c & 0x0Fu;
            extra = 2;
        } else if (c >= 0xC0) {
            cp = c & 0x1Fu;
            extra = 1;
        } else if (c >= 0x80) {
            cp = 0xFFFDu;  // a stray continuation byte
        }
        for (int k = 0; k < extra && (static_cast<unsigned char>(text[i + 1]) & 0xC0u) == 0x80u; k++) {
            cp = (cp << 6) | (static_cast<unsigned char>(text[++i]) & 0x3Fu);
        }
        if (cp >= 0x10000u) {
            cp -= 0x10000u;
            out[n++] = static_cast<char16_t>(0xD800u + (cp >> 10));
            if (n < max - 1) out[n++] = static_cast<char16_t>(0xDC00u + (cp & 0x3FFu));
        } else {
            out[n++] = static_cast<char16_t>(cp);
        }
    }
    out[n] = 0;
    return n;
}

// ---------------------------------------------------------------- the native pills
// The carousel's pills are the game's own back-button layout (BackButton.arc): the very art, text box and ButtonAppear /
// Wait / SelectIn / SelectOut animations the pause menu's own buttons use, drawn by the game's layout renderer. One
// instance per pill. The stock back button's left arrow is hidden and its label centred, so a pill reads as a value
// rather than as "B"; the "Volver" pill keeps the arrow, exactly as the game draws it.
class NativePill : public LayoutActor {
public:
    NativePill(const char* pName, bool centerLabel)
        : LayoutActor(pName, true), mCtrl(nullptr), mCenterLabel(centerLabel), mShown(false), mScale(1.0f), mScreenX(0.0f),
          mScreenY(0.0f) {
        mLast[0] = '\0';
    }

    void init() {
        initLayoutManager("BackButton", 1);
        LayoutActor::appear();  // (the flag starts "dead": without this no calcAnim and no draw)
        MR::createAndAddPaneCtrl(this, "Back", 1);
        mCtrl = new ButtonPaneController(this, "Back", "BoxButton", 0, true);
        // The stock back button ignores the decide pose after it is chosen (its menu acts on the choice); ours does too.
        mCtrl->_22 = false;
        if (mCenterLabel) {
            MR::hidePane(this, "PicArrow");
            CenterText("Txt");
            CenterText("Sha");
            CenterText("TxtUsEn");
            CenterText("ShaUsEn");
            CenterText("TxtEuEn");
            CenterText("ShaEuEn");
        }
    }

    void setText(const char* text) {
        if (strcmp(text, mLast) == 0) {
            return;
        }
        snprintf(mLast, sizeof mLast, "%s", text);
        char16_t units[64];
        const int n = Utf8ToWide(text, units, static_cast<int>(sizeof units / sizeof units[0]));
        wchar_t wide[64];
        for (int i = 0; i <= n; ++i) {
            wide[i] = static_cast<wchar_t>(units[i]);
        }
        MR::setTextBoxMessageRecursive(this, "BButtonText", wide);
    }

    void setPlacement(float screenX, float screenY, float scale) {
        mScreenX = screenX;
        mScreenY = screenY;
        mScale = scale;
    }

    // Re-open the screen: the layout plays its stock ButtonAppear again, so the entrance is visible every time.
    void reset() {
        setShown(false);
    }

    // Called once a frame while the options screen is open (or with false to hide). Returns whether the pill is up.
    void update(bool shown) {
        setShown(shown);
        if (!shown) {
            return;
        }
        // Like the stock BackButton::control, keep the controller aimed at the pointer so its
        // Wait -> Pointing -> Wait nerve actually runs (and plays ButtonSelectIn/Out).
        mCtrl->mIsPointing = true;
        mCtrl->update();
        if (mLayoutManager != nullptr) {
            mLayoutManager->movement();  // the stock ButtonAppear / ButtonSelectIn / Out actually run
        }
        if (mCtrl->isPointingTrigger()) {
            MR::startSystemSE("SE_SY_BUTTON_CURSOR_ON", -1, -1);
        }
    }

    bool isPointing() const {
        return mShown && mCtrl != nullptr && mCtrl->isPointing();
    }

    // Geometry test against the current normalized pointer position. The nerve above follows the
    // star pointer, which can lag a tap by a frame or two (and starts invalid on a cold touch
    // screen); this asks the layout directly, so a tap on the pill always lands even if the hover
    // nerve has not caught up yet.
    bool isUnderPointer() const {
        if (!mShown || mLayoutManager == nullptr) {
            return false;
        }
        float nx = 0.0f, ny = 0.0f;
        port_pointer_norm(&nx, &ny);
        const float sw = static_cast<float>(MR::getScreenWidth());
        const float sh = static_cast<float>(MR::getScreenHeight());
        const TVec2f pos((nx + 1.0f) * 0.5f * sw, (ny + 1.0f) * 0.5f * sh);
        return mLayoutManager->isPointing("BoxButton", pos);
    }

    bool isHot() const {
        return isPointing() || isUnderPointer();
    }

    void drawPill(float offX, float offY) {
        if (!mShown) {
            return;
        }
        TVec2f layout;
        MR::convertScreenPosToLayoutPos(&layout, TVec2f(mScreenX + offX, mScreenY + offY));
        nw4r::lyt::Pane* pRoot = MR::getRootPane(this);
        if (pRoot != nullptr) {
            pRoot->mScale.x = mScale;
            pRoot->mScale.y = mScale;
            // The stock button's visual centre is 204.75 units left of the layout origin (Back at -276, BackButton at +95
            // and the 16:9 location adjust's 0.75 on the back pane's x) and 176 units down.
            pRoot->mTranslate.x = layout.x + 204.75f * mScale;
            pRoot->mTranslate.y = layout.y + 176.0f * mScale;
        }
        // The whole layout fades in with the options screen (the panes inherit the root's alpha).
        InfluenceAlpha(pRoot);
        MR::setLayoutAlphaFloat(this, sFade);
        calcAnim();
        if (mCenterLabel) {
            // SelectIn animates visibility of some panes; keep the arrow of a value pill hidden whatever it did.
            MR::hidePane(this, "PicArrow");
        }
        LayoutActor::draw();
    }

private:
    static void InfluenceAlpha(nw4r::lyt::Pane* pPane) {
        if (pPane == nullptr) {
            return;
        }
        pPane->SetInfluencedAlpha(true);
        nw4r::lyt::PaneList& rChildren = pPane->GetChildList();
        for (nw4r::lyt::PaneList::Iterator it = rChildren.GetBeginIter(); it != rChildren.GetEndIter(); ++it) {
            InfluenceAlpha(&*it);
        }
    }

    void CenterText(const char* pPaneName) {
        nw4r::lyt::Pane* pPane = MR::getPane(this, pPaneName);
        if (pPane != nullptr) {
            pPane->mTranslate.x = 0.0f;
        }
    }

    void setShown(bool shown) {
        if (shown == mShown) {
            return;
        }
        mShown = shown;
        if (shown) {
            // Play the stock ButtonAppear (which shows the Back pane on its first step), then leave it in Wait.
            mCtrl->appear();
        } else {
            mCtrl->forceToHide();
            MR::hidePane(this, "Back");
        }
    }

    ButtonPaneController* mCtrl;
    bool mCenterLabel;
    bool mShown;
    float mScale;
    float mScreenX;
    float mScreenY;
    char mLast[64];
};

NativePill* sPillLeft = nullptr;
NativePill* sPillCenter = nullptr;
NativePill* sPillRight = nullptr;
NativePill* sPillBack = nullptr;

void EnsurePills() {
    if (sPillCenter != nullptr) {
        return;
    }
    sPillLeft = new NativePill("OptionsPillLeft", true);
    sPillLeft->init();
    sPillCenter = new NativePill("OptionsPillCenter", true);
    sPillCenter->init();
    sPillRight = new NativePill("OptionsPillRight", true);
    sPillRight->init();
    sPillBack = new NativePill("OptionsPillBack", false);
    sPillBack->init();
    sPillBack->setText("Volver");
}

// // ---------------------------------------------------------------- the paint
struct Col {
    unsigned char r, g, b, a;
};
struct Vtx {
    float x, y;
    unsigned char r, g, b, a;
};
const int kMaxVerts = 8192;
Vtx sVerts[kMaxVerts];
int sVertCount = 0;

const Col kLine = {255, 255, 255, 110};
const Col kTitle = {255, 255, 255, 255};
const Col kLabel = {255, 255, 255, 255};
const Col kValue = {255, 255, 255, 255};
const Col kFooter = {235, 242, 248, 255};
const Col kSelEdge = {255, 255, 255, 255};
// The carousel's own pills: a dark slate body with a gold rim; the middle one is the value that is in force.
const Col kPill = {16, 26, 48, 226};
const Col kPillHot = {44, 72, 118, 240};
const Col kCenterPill = {24, 37, 66, 242};
const Col kCenterPillHot = {46, 70, 114, 246};
// The restart notice's rim: the pause menu's own gold, bright enough to read as
// a message over the scene.
const Col kNoticeRim = {255, 205, 92, 235};
const Col kWhite = {255, 255, 255, 255};
const Col kSoft = {235, 242, 248, 255};
const Col kRim = {120, 140, 175, 120};
const Col kGold = {255, 205, 92, 255};
const Col kGoldDim = {190, 150, 72, 235};
const Col kRimRow = {120, 140, 175, 150};
const Col kPillHover = {34, 56, 96, 236};
const Col kPreviewBg = {10, 16, 30, 242};

void ResetVerts() {
    sVertCount = 0;
}

Col Faded(Col c) {
    c.a = static_cast<unsigned char>(c.a * sFade + 0.5f);
    return c;
}

// The carousel's elements take the movement animation's fade as well as the panel's own.
Col Alpha(Col c, float mul) {
    c.a = static_cast<unsigned char>(c.a * sFade * mul + 0.5f);
    return c;
}

void AddTri(Vtx a, Vtx b, Vtx c) {
    if (sVertCount + 3 > kMaxVerts) return;
    sVerts[sVertCount++] = a;
    sVerts[sVertCount++] = b;
    sVerts[sVertCount++] = c;
}

void AddQuad(float x0, float y0, float x1, float y1, Col c) {
    Vtx a = {x0, y0, c.r, c.g, c.b, c.a};
    Vtx b = {x1, y0, c.r, c.g, c.b, c.a};
    Vtx d = {x1, y1, c.r, c.g, c.b, c.a};
    Vtx e = {x0, y1, c.r, c.g, c.b, c.a};
    AddTri(a, b, d);
    AddTri(a, d, e);
}

// A filled circle, for the row dots. Segments fan out from the centre.
void AddCircle(float cx, float cy, float r, Col c, int segs) {
    if (r <= 0.0f) return;
    Vtx center = {cx, cy, c.r, c.g, c.b, c.a};
    Vtx prev = {cx + r, cy, c.r, c.g, c.b, c.a};
    for (int i = 1; i <= segs; i++) {
        const float a = 6.28318531f * static_cast<float>(i) / static_cast<float>(segs);
        Vtx cur = {cx + r * cosf(a), cy + r * sinf(a), c.r, c.g, c.b, c.a};
        AddTri(center, prev, cur);
        prev = cur;
    }
}

// One rounded corner: a triangle fan over the quarter circle from a0 to a1.
void AddCornerFan(float cx, float cy, float r, float a0, float a1, Col c, int segs) {
    Vtx center = {cx, cy, c.r, c.g, c.b, c.a};
    Vtx prev = {cx + r * cosf(a0), cy + r * sinf(a0), c.r, c.g, c.b, c.a};
    for (int i = 1; i <= segs; i++) {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(segs);
        Vtx cur = {cx + r * cosf(a), cy + r * sinf(a), c.r, c.g, c.b, c.a};
        AddTri(center, prev, cur);
        prev = cur;
    }
}

// The pause menu's buttons are rounded rectangles; the carousel uses the same silhouette (the sketch's pills) and, like the
// game's own panes, a thin rim around a darker body.
void AddRoundRect(float x0, float y0, float x1, float y1, float r, Col c) {
    if (x1 - x0 < 1.0f || y1 - y0 < 1.0f) return;
    if (r > (x1 - x0) * 0.5f) r = (x1 - x0) * 0.5f;
    if (r > (y1 - y0) * 0.5f) r = (y1 - y0) * 0.5f;
    if (r < 0.5f) {
        AddQuad(x0, y0, x1, y1, c);
        return;
    }
    AddQuad(x0, y0 + r, x1, y1 - r, c);
    AddQuad(x0 + r, y0, x1 - r, y1, c);
    const int segs = 8;
    AddCornerFan(x0 + r, y0 + r, r, 3.14159265f, 4.71238898f, c, segs);
    AddCornerFan(x1 - r, y0 + r, r, 4.71238898f, 6.28318531f, c, segs);
    AddCornerFan(x1 - r, y1 - r, r, 0.0f, 1.57079633f, c, segs);
    AddCornerFan(x0 + r, y1 - r, r, 1.57079633f, 3.14159265f, c, segs);
}

void AddPill(float x0, float y0, float x1, float y1, float r, Col fill, Col rim) {
    AddRoundRect(x0 - 2.0f, y0 - 2.0f, x1 + 2.0f, y1 + 2.0f, r + 2.0f, rim);
    AddRoundRect(x0, y0, x1, y1, r, fill);
}

void Inflate(float* x0, float* y0, float* x1, float* y1, float factor) {
    const float cx = (*x0 + *x1) * 0.5f, cy = (*y0 + *y1) * 0.5f;
    const float hw = (*x1 - *x0) * 0.5f * factor, hh = (*y1 - *y0) * 0.5f * factor;
    *x0 = cx - hw;
    *x1 = cx + hw;
    *y0 = cy - hh;
    *y1 = cy + hh;
}

// The picture's square units over the whole frame buffer, y down (as settings_panel.cpp does).
void Projection(float width, float height) {
    Mtx44 projection;
    C_MTXOrtho(projection, 0.0f, height, 0.0f, width, -1000.0f, 1000.0f);
    GXSetProjection(projection, GX_ORTHOGRAPHIC);
    Mtx identity;
    PSMTXIdentity(identity);
    GXLoadPosMtxImm(identity, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);
}

void DrawShapes() {
    if (sVertCount <= 0) return;
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetChanCtrl(GX_COLOR1A1, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumIndStages(0);
    GXSetNumTevStages(1);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    const GXColor black = {0, 0, 0, 0};
    GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, black);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_SET);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
    for (int start = 0; start < sVertCount; start += 3000) {
        const int n = sVertCount - start < 3000 ? sVertCount - start : 3000;
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(n));
        for (int i = start; i < start + n; i++) {
            const Vtx& v = sVerts[i];
            GXPosition2f32(v.x, v.y);
            GXColor4u8(v.r, v.g, v.b, v.a);
        }
        GXEnd();
    }
}

// ---- words in the game's own message font
float TextWidth(const nw4r::ut::Font* font, const char16_t* s, float size) {
    float w = 0.0f;
    for (; *s; ++s) w += static_cast<float>(font->GetCharWidth(static_cast<u16>(*s)));
    const float h = static_cast<float>(font->GetHeight());
    return h > 0.0f ? w * size / h : 0.0f;
}

// `y` is the top of the line (CharWriter's cursor places the glyph's top there). align: 0 left, 1 centred, 2 right.
void DrawText(nw4r::ut::CharWriter& writer, const nw4r::ut::Font* font, const char* text, float x, float y, float size, int align, Col color) {
    char16_t buf[160];
    const int n = Utf8ToWide(text, buf, static_cast<int>(sizeof(buf) / sizeof(buf[0])));
    const float h = static_cast<float>(font->GetHeight());
    const float scale = h > 0.0f ? size / h : 0.0f;
    if (align != 0) {
        const float w = TextWidth(font, buf, size);
        x -= align == 1 ? w * 0.5f : w;
    }
    writer.SetScale(scale, scale);
    writer.SetTextColor(nw4r::ut::Color((u32(color.r) << 24) | (u32(color.g) << 16) | (u32(color.b) << 8) | color.a));
    float cx = x;
    for (int i = 0; i < n; ++i) {
        writer.SetCursor(cx, y, 0.0f);
        cx += writer.Print(static_cast<u16>(buf[i]));
    }
}

// The game's own stage titles ("Observatory Grounds") are white words with a second, black word underneath, nudged
// right and down. The options' words copy that shadow: the white text stays crisp and the black copy does the reading
// aid, without the old black veil.
void DrawShadowedText(nw4r::ut::CharWriter& writer, const nw4r::ut::Font* font, const char* text, float x, float y,
                      float size, int align, Col color) {
    const Col shadow = {0, 0, 0, color.a};
    // The offset follows the size of the words, so small lines do not look detached from their shadow.
    float dx = size * 0.055f;
    if (dx < 0.80f) dx = 0.80f;
    if (dx > 2.10f) dx = 2.10f;
    const float dy = dx * 1.12f;
    DrawText(writer, font, text, x + dx, y + dy, size, align, shadow);
    DrawText(writer, font, text, x, y, size, align, color);
}

// ---------------------------------------------------------------- where things are
struct Layout {
    float w, h;
    float contentX0, contentX1;  // the two rules that cross the screen
    float titleX, titleY, titleSize;
    float subY, subSize;         // the selected option's name
    float descY, descSize;       // ... and its one-line description
    float dotsY, dotR, dotGap;   // which of the eight options is selected
    float line1Y, line2Y;
    float cy;                    // the carousel's centre line
    float centerW, centerH;
    float sideW, sideH, sideDx;
    float hintY, hintSize;
    float backX, backY, backW, backH;
};

Layout MakeLayout() {
    Layout l{};
    l.w = static_cast<float>(MR::getScreenWidth());
    l.h = static_cast<float>(MR::getScreenHeight());
    l.contentX0 = l.w * 0.055f;
    l.contentX1 = l.w * 0.945f;
    l.titleX = l.w * 0.5f;
    l.titleY = l.h * 0.045f;
    l.titleSize = l.h * 0.078f;
    l.subY = l.h * 0.155f;
    l.subSize = l.h * 0.046f;
    l.descY = l.h * 0.214f;
    l.descSize = l.h * 0.028f;
    l.dotsY = l.h * 0.263f;
    l.dotR = l.h * 0.0062f;
    l.dotGap = l.h * 0.023f;
    l.line1Y = l.h * 0.300f;
    l.cy = l.h * 0.545f;
    l.centerW = l.w * 0.360f;
    l.centerH = l.h * 0.200f;
    l.sideW = l.w * 0.190f;
    l.sideH = l.h * 0.115f;
    l.sideDx = l.w * 0.295f;
    l.line2Y = l.h * 0.780f;
    l.hintY = l.h * 0.845f;
    l.hintSize = l.h * 0.026f;
    l.backX = l.contentX0 + l.w * 0.025f;
    l.backY = l.h * 0.043f;
    l.backW = l.w * 0.055f;
    l.backH = l.h * 0.072f;
    return l;
}

// The three pills: the previous value on the left, the value in force in the middle, the next value on the right.
struct Pills {
    float lx0, ly0, lx1, ly1;
    float cx0, cy0, cx1, cy1;
    float rx0, ry0, rx1, ry1;
};

Pills MakePills(const Layout& l) {
    Pills p{};
    const float cx = l.w * 0.5f;
    p.cx0 = cx - l.centerW * 0.5f;
    p.cx1 = cx + l.centerW * 0.5f;
    p.cy0 = l.cy - l.centerH * 0.5f;
    p.cy1 = l.cy + l.centerH * 0.5f;
    p.lx1 = cx - (l.sideDx - l.sideW * 0.5f);
    p.lx0 = p.lx1 - l.sideW;
    p.ly0 = l.cy - l.sideH * 0.5f;
    p.ly1 = l.cy + l.sideH * 0.5f;
    p.rx0 = cx + (l.sideDx - l.sideW * 0.5f);
    p.rx1 = p.rx0 + l.sideW;
    p.ry0 = p.ly0;
    p.ry1 = p.ly1;
    return p;
}

// -1 left pill, 0 middle pill, +1 right pill, 2 none.
int PillAt(const Pills& p, float x, float y) {
    if (x >= p.cx0 && x <= p.cx1 && y >= p.cy0 && y <= p.cy1) return 0;
    if (x >= p.lx0 && x <= p.lx1 && y >= p.ly0 && y <= p.ly1) return -1;
    if (x >= p.rx0 && x <= p.rx1 && y >= p.ry0 && y <= p.ry1) return 1;
    return 2;
}

// ---------------------------------------------------------------- the restart notice
// The chosen language only reaches the game's own texts when it starts again
// (Language.cpp reads it once at start), so closing the panel with a different
// choice says so over the pause menu for a few seconds, in the language still
// on screen.
int64_t sNoticeUntil = 0;

bool LanguagePendingRestart() {
    const int running = port_language_running();
    if (running < 0) return false;
    const char* current = port_language_name(running);
    const char* chosen = sOpt.language[0] ? sOpt.language : (port_language_count() > 0 ? port_language_name(0) : "");
    return chosen[0] != '\0' && strcmp(chosen, current) != 0;
}

void DrawNotice(const nw4r::ut::Font* font) {
    if (sNoticeUntil == 0 || port_host_time_ns() >= sNoticeUntil) return;
    const Layout l = MakeLayout();
    const char* text = Strings().restart;
    char16_t wide[192];
    Utf8ToWide(text, wide, static_cast<int>(sizeof wide / sizeof wide[0]));
    const float size = l.h * 0.030f;
    const float tw = TextWidth(font, wide, size);
    const float padX = l.w * 0.035f;
    const float w = tw + padX * 2.0f;
    const float h = size * 2.4f;
    const float x0 = (l.w - w) * 0.5f;
    const float y0 = l.h * 0.795f;

    ResetVerts();
    Projection(l.w, l.h);
    AddPill(x0, y0, x0 + w, y0 + h, h * 0.5f, kPill, kNoticeRim);
    DrawShapes();

    Projection(l.w, l.h);
    nw4r::ut::CharWriter writer;
    writer.SetFont(*font);
    writer.SetupGX();
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    DrawShadowedText(writer, font, text, l.w * 0.5f, y0 + (h - size) * 0.5f, size, 1, kLabel);
    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
}

// ---------------------------------------------------------------- values <-> files
void Save() {
    FILE* f = fopen(kFile, "w");
    if (!f) return;
    fprintf(f, "# Luma Galaxy options (the Options screen of the pause menu)\n");
    fprintf(f, "fps_overlay=%d\n", sOpt.fpsOverlay ? 1 : 0);
    fprintf(f, "sfx=%d\n", sOpt.sfx);
    fprintf(f, "bgm=%d\n", sOpt.bgm);
    fprintf(f, "resolution=%d\n", sOpt.res);
    fprintf(f, "screen_mode=%d\n", sOpt.screenMode);
    fprintf(f, "wide_aspect=%d\n", sOpt.wide ? 1 : 0);
    fprintf(f, "fps_limit=%d\n", sOpt.fpsLimit);
    fprintf(f, "aa=%d\n", sOpt.aaMode);
    fprintf(f, "touch_opacity=%d\n", sOpt.touch.opacity);
    fprintf(f, "touch_scale=%d\n", sOpt.touch.scale);
    fprintf(f, "touch_pos_x=%d\n", sOpt.touch.posX);
    fprintf(f, "touch_pos_y=%d\n", sOpt.touch.posY);
    fprintf(f, "touch_joy_size=%d\n", sOpt.touch.joySize);
    fprintf(f, "touch_dpad_size=%d\n", sOpt.touch.dpadSize);
    fprintf(f, "touch_button_size=%d\n", sOpt.touch.buttonSize);
    fprintf(f, "touch_start_size=%d\n", sOpt.touch.startSize);
    fprintf(f, "touch_button_gap=%d\n", sOpt.touch.buttonGap);
    fprintf(f, "touch_stick_travel=%d\n", sOpt.touch.stickTravel);
    fprintf(f, "touch_left_x=%d\n", sOpt.touch.leftOffX);
    fprintf(f, "touch_left_y=%d\n", sOpt.touch.leftOffY);
    fprintf(f, "touch_right_x=%d\n", sOpt.touch.rightOffX);
    fprintf(f, "touch_right_y=%d\n", sOpt.touch.rightOffY);
    fprintf(f, "touch_joy_x=%d\n", sOpt.touch.joyOffX);
    fprintf(f, "touch_joy_y=%d\n", sOpt.touch.joyOffY);
    fprintf(f, "touch_dpad_x=%d\n", sOpt.touch.dpadOffX);
    fprintf(f, "touch_dpad_y=%d\n", sOpt.touch.dpadOffY);
    fprintf(f, "touch_a_x=%d\n", sOpt.touch.aOffX);
    fprintf(f, "touch_a_y=%d\n", sOpt.touch.aOffY);
    fprintf(f, "touch_b_x=%d\n", sOpt.touch.bOffX);
    fprintf(f, "touch_b_y=%d\n", sOpt.touch.bOffY);
    fprintf(f, "touch_c_x=%d\n", sOpt.touch.cOffX);
    fprintf(f, "touch_c_y=%d\n", sOpt.touch.cOffY);
    fprintf(f, "touch_z_x=%d\n", sOpt.touch.zOffX);
    fprintf(f, "touch_z_y=%d\n", sOpt.touch.zOffY);
    fprintf(f, "touch_spin_x=%d\n", sOpt.touch.spinOffX);
    fprintf(f, "touch_spin_y=%d\n", sOpt.touch.spinOffY);
    fprintf(f, "touch_start_x=%d\n", sOpt.touch.startOffX);
    fprintf(f, "touch_start_y=%d\n", sOpt.touch.startOffY);
    if (sOpt.language[0] != '\0') {
        fprintf(f, "language=%s\n", sOpt.language);
    }
    fclose(f);
}

int ClampInt(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

void EnsureLoaded() {
    if (sLoaded) return;
    sLoaded = true;
    port_screen_set_wide(sOpt.wide ? 1 : 0);
    FILE* f = fopen(kFile, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const int value = atoi(eq + 1);
        if (strcmp(line, "fps_overlay") == 0) {
            sOpt.fpsOverlay = value ? 1 : 0;
        } else if (strcmp(line, "sfx") == 0) {
            sOpt.sfx = ClampInt(value, 0, 10);
        } else if (strcmp(line, "bgm") == 0) {
            sOpt.bgm = ClampInt(value, 0, 10);
        } else if (strcmp(line, "resolution") == 0) {
            sOpt.res = ClampInt(value, 0, kResCount - 1);
        } else if (strcmp(line, "screen_mode") == 0) {
            sOpt.screenMode = ClampInt(value, 0, kScreenModeCount - 1);
        } else if (strcmp(line, "wide_aspect") == 0) {
            sOpt.wide = value ? 1 : 0;
        } else if (strcmp(line, "fps_limit") == 0) {
            sOpt.fpsLimit = kFpsLimits[FpsLimitIndex(value)];
        } else if (strcmp(line, "aa") == 0) {
            // Old options.ini files held 0/1 (off / FXAA): that is still mode 0/1 of the new list.
            sOpt.aaMode = ClampInt(value, 0, kAaModeCount - 1);
        } else if (strcmp(line, "touch_opacity") == 0) {
            sOpt.touch.opacity = ClampInt(value, PORT_TOUCH_OPACITY_MIN, PORT_TOUCH_OPACITY_MAX);
        } else if (strcmp(line, "touch_scale") == 0) {
            sOpt.touch.scale = ClampInt(value, PORT_TOUCH_SCALE_MIN, PORT_TOUCH_SCALE_MAX);
        } else if (strcmp(line, "touch_pos_x") == 0) {
            sOpt.touch.posX = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_pos_y") == 0) {
            sOpt.touch.posY = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_joy_size") == 0) {
            sOpt.touch.joySize = ClampInt(value, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
        } else if (strcmp(line, "touch_dpad_size") == 0) {
            sOpt.touch.dpadSize = ClampInt(value, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
        } else if (strcmp(line, "touch_button_size") == 0) {
            sOpt.touch.buttonSize = ClampInt(value, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
        } else if (strcmp(line, "touch_start_size") == 0) {
            sOpt.touch.startSize = ClampInt(value, PORT_TOUCH_SIZE_MIN, PORT_TOUCH_SIZE_MAX);
        } else if (strcmp(line, "touch_button_gap") == 0) {
            sOpt.touch.buttonGap = ClampInt(value, PORT_TOUCH_GAP_MIN, PORT_TOUCH_GAP_MAX);
        } else if (strcmp(line, "touch_stick_travel") == 0) {
            sOpt.touch.stickTravel = ClampInt(value, PORT_TOUCH_TRAVEL_MIN, PORT_TOUCH_TRAVEL_MAX);
        } else if (strcmp(line, "touch_left_x") == 0) {
            sOpt.touch.leftOffX = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_left_y") == 0) {
            sOpt.touch.leftOffY = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_right_x") == 0) {
            sOpt.touch.rightOffX = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_right_y") == 0) {
            sOpt.touch.rightOffY = ClampInt(value, PORT_TOUCH_POS_MIN, PORT_TOUCH_POS_MAX);
        } else if (strcmp(line, "touch_joy_x") == 0) {
            sOpt.touch.joyOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_joy_y") == 0) {
            sOpt.touch.joyOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_dpad_x") == 0) {
            sOpt.touch.dpadOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_dpad_y") == 0) {
            sOpt.touch.dpadOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_a_x") == 0) {
            sOpt.touch.aOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_a_y") == 0) {
            sOpt.touch.aOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_b_x") == 0) {
            sOpt.touch.bOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_b_y") == 0) {
            sOpt.touch.bOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_c_x") == 0) {
            sOpt.touch.cOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_c_y") == 0) {
            sOpt.touch.cOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_z_x") == 0) {
            sOpt.touch.zOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_z_y") == 0) {
            sOpt.touch.zOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_spin_x") == 0) {
            sOpt.touch.spinOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_spin_y") == 0) {
            sOpt.touch.spinOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_start_x") == 0) {
            sOpt.touch.startOffX = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "touch_start_y") == 0) {
            sOpt.touch.startOffY = ClampInt(value, PORT_TOUCH_PART_MIN, PORT_TOUCH_PART_MAX);
        } else if (strcmp(line, "language") == 0) {
            char* text = eq + 1;
            while (*text == ' ' || *text == '\t') text++;
            size_t length = strlen(text);
            while (length > 0 && (text[length - 1] == '\r' || text[length - 1] == '\n' || text[length - 1] == ' ' ||
                                  text[length - 1] == '\t')) {
                text[--length] = '\0';
            }
            snprintf(sOpt.language, sizeof sOpt.language, "%s", text);
        }
    }
    fclose(f);
    port_screen_set_wide(sOpt.wide ? 1 : 0);
}

float SeGain() {
    return static_cast<float>(sOpt.sfx) / 10.0f;
}
float BgmGain() {
    return static_cast<float>(sOpt.bgm) / 10.0f;
}

// The game's master volumes are scaled by the player's choice (AudSystem.cpp reads the same gains when it restores them).
// Music is silent while the pause menu is up (the game fades it to 0), so its new gain is only applied when play resumes.
void ApplyGains() {
    AudSystem* audio = AudSystem::get();
    if (!audio) return;
    audio->getSeMgr().getParams()->moveVolume(AudParams::masterVolSe * SeGain(), 0);
    if (!audio->isPauseMenuActive()) {
        audio->getSeqMgr().getParams()->moveVolume(AudParams::masterVolBgm * BgmGain(), 0);
        audio->getStreamMgr().getParams()->moveVolume(AudParams::masterVolStream * BgmGain(), 0);
    }
}

void RequestResolution() {
    const ResOption& r = kRes[sOpt.res];
    port_log("[options] internal resolution -> %dx%d", r.w, r.h);
    vgx::backend::RequestFixedRenderSize(r.w, r.h);
    sPendingRes = sOpt.res;
    sPendingTurns = 0;
}

// The back end applies the request between frames; if it had no memory for the new target it keeps the old size, and the
// row goes back to what is really on screen.
void PollResolution() {
    if (sPendingRes < 0) return;
    int w = 0, h = 0;
    vgx::backend::RequestedFixedRenderSize(w, h);
    if (w == kRes[sPendingRes].w && h == kRes[sPendingRes].h) {
        sPendingRes = -1;
        return;
    }
    if (++sPendingTurns < 20) return;
    port_log("[options] internal resolution %dx%d refused (kept %dx%d)", kRes[sPendingRes].w, kRes[sPendingRes].h, w, h);
    for (int i = 0; i < kResCount; i++) {
        if (kRes[i].w == w && kRes[i].h == h) {
            sOpt.res = i;
            break;
        }
    }
    sPendingRes = -1;
    Save();
}

// ---------------------------------------------------------------- the carousel's words
// The panel follows the language the game is running in (see kUi above).
void UpdateUiLanguage() {
    const int running = port_language_running();
    const char* name = running >= 0 ? port_language_name(running) : "";
    if (!name[0] && sOpt.language[0]) name = sOpt.language;
    if (!name[0] && port_language_count() > 0) name = port_language_name(0);
    if (strcmp(name, "spanish") == 0) sUiLang = UI_ES;
    else if (strcmp(name, "french") == 0) sUiLang = UI_FR;
    else if (strcmp(name, "german") == 0) sUiLang = UI_DE;
    else if (strcmp(name, "italian") == 0) sUiLang = UI_IT;
    else if (strcmp(name, "japanese") == 0) sUiLang = UI_JA;
    else if (strcmp(name, "korean") == 0) sUiLang = UI_KO;
    else sUiLang = UI_EN;
}

const char* OptionName(int row) {
    return row >= 0 && row < kAllRows ? Strings().rows[row] : "";
}

const char* OptionDesc(int row) {
    return row >= 0 && row < kAllRows ? Strings().descs[row] : "";
}

// The disc's language list (dvd.cpp): the names are dvd.cpp's, the labels are what the Options screen shows.
int LanguageIndex() {
    const int count = port_language_count();
    if (count <= 0) return 0;
    if (sOpt.language[0] != '\0') {
        for (int i = 0; i < count; i++) {
            if (strcmp(sOpt.language, port_language_name(i)) == 0) return i;
        }
    }
    return 0;
}

const char* const kLanguageNames[] = {"english", "french", "german", "spanish", "italian", "japanese", "korean", "dutch"};
const int kLanguageNameCount = static_cast<int>(sizeof(kLanguageNames) / sizeof(kLanguageNames[0]));

const char* LanguageLabel(const char* name) {
    for (int i = 0; i < kLanguageNameCount; i++) {
        if (strcmp(name, kLanguageNames[i]) == 0) return Strings().languages[i];
    }
    return name;
}

// The Android touch overlay's rows: the field each one edits, its limits and step, and handing the whole set to the
// touch module (port/touch_overlay.h). The rows exist on every build so the table keeps one shape; only the Android
// build shows the "Touch overlay" row and its full-screen submenu.
int* TouchField(int row) {
    switch (row) {
    case T_OPACITY:
        return &sOpt.touch.opacity;
    case T_SCALE:
        return &sOpt.touch.scale;
    case T_POS_X:
        return &sOpt.touch.posX;
    case T_POS_Y:
        return &sOpt.touch.posY;
    case T_JOY_SIZE:
        return &sOpt.touch.joySize;
    case T_DPAD_SIZE:
        return &sOpt.touch.dpadSize;
    case T_BUTTON_SIZE:
        return &sOpt.touch.buttonSize;
    case T_START_SIZE:
        return &sOpt.touch.startSize;
    case T_BUTTON_GAP:
        return &sOpt.touch.buttonGap;
    case T_STICK_TRAVEL:
        return &sOpt.touch.stickTravel;
    case T_LEFT_X:
        return &sOpt.touch.leftOffX;
    case T_LEFT_Y:
        return &sOpt.touch.leftOffY;
    case T_RIGHT_X:
        return &sOpt.touch.rightOffX;
    case T_RIGHT_Y:
        return &sOpt.touch.rightOffY;
    default:
        return nullptr;
    }
}

int TouchValue(int row) {
    int* field = TouchField(row);
    return field ? *field : 0;
}

void SetTouchValue(int row, int value) {
    int* field = TouchField(row);
    if (field) {
        *field = value;
    }
}

int TouchMin(int row) {
    switch (row) {
    case T_OPACITY:
        return PORT_TOUCH_OPACITY_MIN;
    case T_SCALE:
        return PORT_TOUCH_SCALE_MIN;
    case T_STICK_TRAVEL:
        return PORT_TOUCH_TRAVEL_MIN;
    case T_BUTTON_GAP:
        return PORT_TOUCH_GAP_MIN;
    case T_JOY_SIZE:
    case T_DPAD_SIZE:
    case T_BUTTON_SIZE:
    case T_START_SIZE:
        return PORT_TOUCH_SIZE_MIN;
    default:
        return PORT_TOUCH_POS_MIN;
    }
}

int TouchMax(int row) {
    switch (row) {
    case T_OPACITY:
        return PORT_TOUCH_OPACITY_MAX;
    case T_SCALE:
        return PORT_TOUCH_SCALE_MAX;
    case T_STICK_TRAVEL:
        return PORT_TOUCH_TRAVEL_MAX;
    case T_BUTTON_GAP:
        return PORT_TOUCH_GAP_MAX;
    case T_JOY_SIZE:
    case T_DPAD_SIZE:
    case T_BUTTON_SIZE:
    case T_START_SIZE:
        return PORT_TOUCH_SIZE_MAX;
    default:
        return PORT_TOUCH_POS_MAX;
    }
}

int TouchStep(int row) {
    switch (row) {
    case T_OPACITY:
        return PORT_TOUCH_OPACITY_STEP;
    case T_SCALE:
        return PORT_TOUCH_SCALE_STEP;
    case T_STICK_TRAVEL:
        return PORT_TOUCH_TRAVEL_STEP;
    case T_BUTTON_GAP:
        return PORT_TOUCH_GAP_STEP;
    case T_JOY_SIZE:
    case T_DPAD_SIZE:
    case T_BUTTON_SIZE:
    case T_START_SIZE:
        return PORT_TOUCH_SIZE_STEP;
    default:
        return PORT_TOUCH_POS_STEP;
    }
}

bool TouchIsSigned(int row) {
    return row == T_POS_X || row == T_POS_Y || row == T_LEFT_X || row == T_LEFT_Y || row == T_RIGHT_X || row == T_RIGHT_Y;
}

void FormatTouchValue(int row, int value, char* out, int n) {
    if (TouchIsSigned(row)) {
        snprintf(out, n, "%+d%%", value);
    } else {
        snprintf(out, n, "%d%%", value);
    }
}

void ApplyTouchOverlay() {
    port_touch_overlay_set(&sOpt.touch);
}

// ---------------------------------------------------------------- the Touch overlay submenu (Android)
// The submenu is an editor page over the game: the Android overlay itself is drawn full-size with its normal art on top
// (android_touch.cpp), so the controls look and sit exactly as they do in play and can be dragged around with a finger.
// The list keeps every setting in a compact two-column panel in the free centre strip (between the stick/D-pad block
// and the button block), with the selected row's description underneath. It edits the same PortTouchOverlay that the
// Android overlay draws from, saving and applying every step immediately.
struct TouchMenuLayout {
    float w, h;
    float titleX, titleY, titleSize;
    float colX[2], colW;
    float listTop, rowH, rowGap;
    float descX, descY, descSize;
    float hintY, hintSize;
};

TouchMenuLayout MakeTouchMenuLayout() {
    TouchMenuLayout t{};
    t.w = static_cast<float>(MR::getScreenWidth());
    t.h = static_cast<float>(MR::getScreenHeight());
    t.titleX = t.w * 0.5f;
    t.titleY = t.h * 0.038f;
    t.titleSize = t.h * 0.055f;
    t.colX[0] = t.w * 0.188f;
    t.colW = t.w * 0.295f;
    t.colX[1] = t.colX[0] + t.colW + t.w * 0.010f;
    t.listTop = t.h * 0.140f;
    t.rowH = t.h * 0.054f;
    t.rowGap = t.h * 0.008f;
    t.descX = t.w * 0.5f;
    t.descY = t.h * 0.685f;
    t.descSize = t.h * 0.027f;
    t.hintY = t.h * 0.944f;
    t.hintSize = t.h * 0.020f;
    return t;
}

struct RectF {
    float x0, y0, x1, y1;
};

bool InRect(const RectF& r, float x, float y) {
    return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1;
}

// The rows are laid out in reading order, two per line: row 0/1, 2/3, ... so related settings share a line.
// The touch boxes include the arrows on each end of the row.
struct TouchRowBoxes {
    RectF row;
    RectF left;
    RectF value;
    RectF right;
};

TouchRowBoxes TouchRowBoxesFor(const TouchMenuLayout& t, int row) {
    TouchRowBoxes b{};
    if (row == T_RESET) {
        const float x0 = t.colX[0];
        const float x1 = t.colX[1] + t.colW;
        const float y0 = t.listTop + 7.0f * (t.rowH + t.rowGap);
        b.row = {x0, y0, x1, y0 + t.rowH};
        b.left = b.value = b.right = b.row;
        return b;
    }
    const int col = row & 1;
    const int line = row >> 1;
    const float x0 = t.colX[col];
    const float x1 = x0 + t.colW;
    const float y0 = t.listTop + static_cast<float>(line) * (t.rowH + t.rowGap);
    const float y1 = y0 + t.rowH;
    const float pad = t.w * 0.008f;
    const float arrowW = t.w * 0.030f;
    const float valueW = t.w * 0.068f;
    b.row = {x0, y0, x1, y1};
    b.right = {x1 - pad - arrowW, y0, x1 - pad, y1};
    b.value = {b.right.x0 - valueW, y0, b.right.x0, y1};
    b.left = {b.value.x0 - arrowW, y0, b.value.x0, y1};
    return b;
}

void ChangeTouchRow(int row, int dir);
void StartAnim(int kind, int sign);

// The Android touch module drags controls straight into the shared store on the
// activity thread; pull those values back into sOpt so the rows and saving see them.
void SyncTouchFromStore() {
    PortTouchOverlay live{};
    port_touch_overlay_get(&live);
    if (memcmp(&live, &sOpt.touch, sizeof live) != 0) {
        sOpt.touch = live;
    }
}

void OpenTouchSub() {
    if (!sTouchSub) {
        sTouchSub = true;
        sTouchSel = 0;
        sTouchWasEditing = false;
        StartAnim(2, +1);
        PublishOpenState();
        MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
        port_log("[options] touch overlay submenu open");
    }
}

void CloseTouchSub() {
    if (!sTouchSub) return;
    SyncTouchFromStore();
    sTouchSub = false;
    sTouchWasEditing = false;
    StartAnim(2, -1);
    PublishOpenState();
    Save();
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[options] touch overlay submenu close");
}

void ResetTouchDefaults() {
    PortTouchOverlay def{};
    port_touch_overlay_defaults(&def);
    sOpt.touch = def;
    ApplyTouchOverlay();
    Save();
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[options] touch overlay reset to defaults");
}

void ChangeTouchRow(int row, int dir) {
    if (row == T_RESET) {
        if (dir > 0) ResetTouchDefaults();
        return;
    }
    int* field = TouchField(row);
    if (field == nullptr || dir == 0) return;
    const int before = *field;
    const int step = TouchStep(row);
    const int v = ClampInt(before + (dir > 0 ? step : -step), TouchMin(row), TouchMax(row));
    if (v == before) {
        MR::startSystemSE("SE_SY_CAMERA_NG", -1, -1);
        return;
    }
    *field = v;
    ApplyTouchOverlay();
    Save();
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[options] touch row %d -> %d", row, v);
}

// The value shown in a pill: step 0 is the value in force, -1 the one before it, +1 the one after. False when there is no
// such value (the resolution and the volumes stop at their ends); the pill is then left empty.
bool RowValue(int row, int step, char* out, int n) {
    switch (row) {
    case ROW_RES: {
        const int i = sOpt.res + step;
        if (i < 0 || i >= kResCount) return false;
        snprintf(out, n, "%s", kRes[i].label);
        return true;
    }
    case ROW_SCREEN: {
        const int i = (sOpt.screenMode + step + kScreenModeCount) % kScreenModeCount;
        snprintf(out, n, "%s", Strings().screenModes[i]);
        return true;
    }
    case ROW_LANGUAGE: {
        const int count = port_language_count();
        if (count <= 0) return false;
        const int i = (LanguageIndex() + step + count) % count;
        snprintf(out, n, "%s", LanguageLabel(port_language_name(i)));
        return true;
    }
    case ROW_AA:
        snprintf(out, n, "%s", Strings().aaModes[(sOpt.aaMode + step + kAaModeCount) % kAaModeCount]);
        return true;
    case ROW_FPS:
    case ROW_WIDE: {
        int v = row == ROW_WIDE ? (sOpt.wide ? 1 : 0) : (sOpt.fpsOverlay ? 1 : 0);
        if (step != 0) v = 1 - v;
        snprintf(out, n, "%s", v ? Strings().yes : Strings().no);
        return true;
    }
    case ROW_LIMIT: {
        const int base = FpsLimitIndex(sOpt.fpsLimit);
        const int i = (base + step + kFpsLimitCount) % kFpsLimitCount;
        snprintf(out, n, "%d", kFpsLimits[i]);
        return true;
    }
    case ROW_SFX:
    case ROW_BGM: {
        const int v = (row == ROW_SFX ? sOpt.sfx : sOpt.bgm) + step;
        if (v < 0 || v > 10) return false;
        snprintf(out, n, "%d%%", v * 10);
        return true;
    }
    case ROW_TOUCH_OVERLAY:
        if (step != 0) return false;
        snprintf(out, n, "%s", Strings().touchOpen);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- input
// Puts the chosen antialiasing into the renderer. The FXAA variants switch the present filter on at two sharpnesses; the
// MSAA variants switch it off and ask the back end to multisample the EFB (2x / 4x). The back end applies the sample
// change between pictures, so the current frame is never half of one mode and half of the other.
void ApplyAAMode() {
    switch (sOpt.aaMode) {
    case 1: // FXAA
        vgx::backend::SetMsaaSamples(1);
        vgx::backend::SetEdgeAASharpness(8);
        vgx::backend::SetEdgeAA(1);
        break;
    case 2: // FXAA suave: a wider, gentler filter
        vgx::backend::SetMsaaSamples(1);
        vgx::backend::SetEdgeAASharpness(4);
        vgx::backend::SetEdgeAA(1);
        break;
    case 3: // MSAA 2x
        vgx::backend::SetEdgeAA(0);
        vgx::backend::SetMsaaSamples(2);
        break;
    case 4: // MSAA 4x
        vgx::backend::SetEdgeAA(0);
        vgx::backend::SetMsaaSamples(4);
        break;
    default: // No
        vgx::backend::SetEdgeAA(0);
        vgx::backend::SetMsaaSamples(1);
        break;
    }
}

void Change(int row, int dir) {
    bool changed = true;
    switch (row) {
    case ROW_FPS:
        sOpt.fpsOverlay = sOpt.fpsOverlay ? 0 : 1;
        win_set_fps_overlay(sOpt.fpsOverlay);
        break;
    case ROW_WIDE: {
        const int v = sOpt.wide ? 0 : 1;
        changed = v != sOpt.wide;
        sOpt.wide = v;
        port_screen_set_wide(v);
        break;
    }
    case ROW_SFX: {
        const int v = ClampInt(sOpt.sfx + dir, 0, 10);
        changed = v != sOpt.sfx;
        sOpt.sfx = v;
        ApplyGains();
        break;
    }
    case ROW_BGM: {
        const int v = ClampInt(sOpt.bgm + dir, 0, 10);
        changed = v != sOpt.bgm;
        sOpt.bgm = v;
        ApplyGains();
        break;
    }
    case ROW_RES: {
        const int v = ClampInt(sOpt.res + dir, 0, kResCount - 1);
        changed = v != sOpt.res;
        sOpt.res = v;
        if (changed) RequestResolution();
        break;
    }
    case ROW_SCREEN: {
        const int v = (sOpt.screenMode + (dir >= 0 ? 1 : kScreenModeCount - 1)) % kScreenModeCount;
        changed = v != sOpt.screenMode;
        sOpt.screenMode = v;
        win_set_screen_mode(v);
        break;
    }
    case ROW_LANGUAGE: {
        const int count = port_language_count();
        if (count <= 0) {
            changed = false;
            break;
        }
        const int v = (LanguageIndex() + (dir >= 0 ? 1 : count - 1)) % count;
        const char* name = port_language_name(v);
        changed = strcmp(sOpt.language, name) != 0;
        snprintf(sOpt.language, sizeof sOpt.language, "%s", name);
        port_language_set(sOpt.language);
        break;
    }
    case ROW_LIMIT: {
        const int v = (FpsLimitIndex(sOpt.fpsLimit) + (dir >= 0 ? 1 : kFpsLimitCount - 1)) % kFpsLimitCount;
        changed = kFpsLimits[v] != sOpt.fpsLimit;
        sOpt.fpsLimit = kFpsLimits[v];
        win_set_fps_limit(sOpt.fpsLimit);
        break;
    }
    case ROW_AA: {
        const int v = (sOpt.aaMode + (dir >= 0 ? 1 : kAaModeCount - 1)) % kAaModeCount;
        changed = v != sOpt.aaMode;
        sOpt.aaMode = v;
        ApplyAAMode();
        break;
    }
    case ROW_TOUCH_OVERLAY:
        if (dir < 0) return;
        OpenTouchSub();
        return;
    default:
        return;
    }
    Save();
    MR::startSystemSE(changed ? "SE_SY_TALK_OK" : "SE_SY_CAMERA_NG", -1, -1);
    if (row == ROW_LANGUAGE) {
        port_log("[options] language -> %s", sOpt.language);
    } else {
        port_log("[options] row %d -> %d", row,
                 row == ROW_FPS    ? sOpt.fpsOverlay
                 : row == ROW_SFX  ? sOpt.sfx
                 : row == ROW_BGM  ? sOpt.bgm
                 : row == ROW_RES  ? sOpt.res
                 : row == ROW_SCREEN ? sOpt.screenMode
                 : row == ROW_WIDE ? sOpt.wide
                 : row == ROW_AA   ? sOpt.aaMode
                                   : sOpt.fpsLimit);
    }
}

// The movement animation, eased out: a value change slides the carousel sideways, an option change slides the whole
// option block (name, description and carousel) up or down. It fades in as it arrives. Shared by the paint and the pills.
void UpdateSlide() {
    const Layout l = MakeLayout();
    const float eased = 1.0f - (1.0f - sAnimT) * (1.0f - sAnimT);
    const float enter = 1.0f - (1.0f - sFade) * (1.0f - sFade);
    sOffX = 0.0f;
    sOffY = 0.0f;
    sEnterY = -(1.0f - enter) * l.h * 0.085f;
    sContentAlpha = 1.0f;
    if (sAnimT < 1.0f) {
        if (sAnimKind == 1) {
            sOffX = sAnimSign * (1.0f - eased) * l.w * 0.045f;
            sContentAlpha = 0.20f + 0.80f * eased;
        } else if (sAnimKind == 2) {
            sOffY = sAnimSign * (1.0f - eased) * l.h * 0.060f;
            sContentAlpha = 0.20f + 0.80f * eased;
        }
    }
}

// The native pills' words, placement and hover, once a frame. The side pills exist only when there is a value past the
// current one (the resolution and the volumes stop at their ends).
void UpdatePills() {
    if (sPillCenter == nullptr) {
        return;
    }
    const Layout l = MakeLayout();
    const float cx = l.w * 0.5f;
    const float enter = 1.0f - (1.0f - sFade) * (1.0f - sFade);
    const float grow = 0.90f + 0.10f * enter;
    if (sTouchSub) {
        // Only the back pill stays on the submenu; the carousel belongs to the Options page.
        sPillLeft->update(false);
        sPillCenter->update(false);
        sPillRight->update(false);
        sPillBack->setText(Strings().back);
        sPillBack->setPlacement(l.backX + l.backW * 0.5f, l.backY + l.backH * 0.5f + sEnterY, 0.60f * grow);
        sPillBack->update(true);
        return;
    }
    const float rowY = l.cy + sOffY + sEnterY;
    char value[64];
    const bool hasLeft = RowValue(sSel, -1, value, sizeof value);
    if (hasLeft) {
        sPillLeft->setText(value);
    }
    const bool hasRight = RowValue(sSel, +1, value, sizeof value);
    if (hasRight) {
        sPillRight->setText(value);
    }
    RowValue(sSel, 0, value, sizeof value);
    sPillCenter->setText(value);

    sPillLeft->setPlacement(cx - l.sideDx + sOffX, rowY, 0.80f * grow);
    sPillCenter->setPlacement(cx + sOffX, rowY, 1.30f * grow);
    sPillRight->setPlacement(cx + l.sideDx + sOffX, rowY, 0.80f * grow);
    sPillBack->setPlacement(l.backX + l.backW * 0.5f, l.backY + l.backH * 0.5f + sEnterY, 0.60f * grow);

    sPillLeft->update(hasLeft);
    sPillCenter->update(true);
    sPillRight->update(hasRight);
    sPillBack->update(true);
}

void Open() {
    sOpen = true;
    sTouchSub = false;
    sTouchSel = 0;
    PublishOpenState();
    sFade = 0.0f;
    sSel = 0;
    sAnimT = 1.0f;
    sAnimKind = 0;
    sOffX = 0.0f;
    sOffY = 0.0f;
    sNoticeUntil = 0;  // the language notice belongs to the previous close
    UpdateUiLanguage();
    win_pointer_pressed();  // drop a click that happened before the panel opened
    EnsurePills();
    sPillBack->setText(Strings().back);
    sPillLeft->reset();
    sPillCenter->reset();
    sPillRight->reset();
    sPillBack->reset();
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[options] open");
}

void Close() {
    sOpen = false;
    sTouchSub = false;
    PublishOpenState();
    sFade = 0.0f;
    Save();
    // Changing the language is saved now but read by the game only when it
    // starts; say so on the pause menu instead of leaving the change silent.
    if (LanguagePendingRestart()) {
        sNoticeUntil = port_host_time_ns() + 6000000000LL;
        port_log("[options] language %s saved; a restart applies it", sOpt.language);
    } else {
        sNoticeUntil = 0;
    }
    MR::startSystemSE("SE_SY_TALK_OK", -1, -1);
    port_log("[options] close");
}

// Kick the movement animation: -1 enters from the left/above, +1 from the right/below.
void StartAnim(int kind, int sign) {
    sAnimKind = kind;
    sAnimSign = sign >= 0 ? 1 : -1;
    sAnimT = 0.0f;
}

// The overlay's own input. Returns true (always) while it owns the pause menu's input.
bool HandleTouchSub() {
    // Up/Down pick a row, Left/Right or A change it, B or the back pill return to the Options carousel. A tap on a
    // row selects it; a tap on its arrows changes the value. Rows are paired two per line, so the order is reading
    // order (0 = opacity, 1 = general size, 2 = position X, ...).
    if (MR::testCorePadTriggerUp(0)) {
        if (sTouchSel > 0) {
            --sTouchSel;
            StartAnim(2, -1);
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }
    if (MR::testCorePadTriggerDown(0)) {
        if (sTouchSel < kTouchRowCount - 1) {
            ++sTouchSel;
            StartAnim(2, +1);
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }
    if (MR::testCorePadTriggerLeft(0)) {
        ChangeTouchRow(sTouchSel, -1);
    }
    if (MR::testCorePadTriggerRight(0)) {
        ChangeTouchRow(sTouchSel, +1);
    }
    if (MR::testCorePadTriggerA(0)) {
        if (sPillBack != nullptr && sPillBack->isHot()) {
            CloseTouchSub();
            return true;
        }
        ChangeTouchRow(sTouchSel, +1);
    }

    const bool onBack = sPillBack != nullptr && sPillBack->isHot();
    const bool clicked = win_pointer_pressed() != 0;
    if (clicked) {
        if (onBack) {
            CloseTouchSub();
            return true;
        }
        float nx = 0.0f, ny = 0.0f;
        port_pointer_norm(&nx, &ny);
        const TouchMenuLayout t = MakeTouchMenuLayout();
        const float px = (nx + 1.0f) * 0.5f * t.w;
        const float py = (ny + 1.0f) * 0.5f * t.h;
        for (int row = 0; row < kTouchRowCount; ++row) {
            const TouchRowBoxes b = TouchRowBoxesFor(t, row);
            if (!InRect(b.row, px, py)) continue;
            if (sTouchSel != row) {
                const int sign = row > sTouchSel ? +1 : -1;
                sTouchSel = row;
                StartAnim(2, sign);
                MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
            }
            if (row == T_RESET) {
                ResetTouchDefaults();
            } else if (InRect(b.left, px, py)) {
                ChangeTouchRow(row, -1);
            } else if (InRect(b.right, px, py)) {
                ChangeTouchRow(row, +1);
            }
            break;
        }
    } else if (MR::testCorePadTriggerB(0)) {
        CloseTouchSub();
    }
    return true;
}

bool HandleOpen() {
    if (sTouchSub) {
        return HandleTouchSub();
    }
    char test[64];

    if (MR::testCorePadTriggerUp(0)) {
        if (sSel > 0) {
            --sSel;
            StartAnim(2, -1);
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }
    if (MR::testCorePadTriggerDown(0)) {
        if (sSel < kRows - 1) {
            ++sSel;
            StartAnim(2, +1);
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        }
    }
    if (MR::testCorePadTriggerLeft(0)) {
        if (RowValue(sSel, -1, test, sizeof test)) StartAnim(1, -1);
        Change(sSel, -1);
    }
    if (MR::testCorePadTriggerRight(0)) {
        if (RowValue(sSel, +1, test, sizeof test)) StartAnim(1, +1);
        Change(sSel, +1);
    }
    if (MR::testCorePadTriggerA(0)) {
        if (sPillBack != nullptr && sPillBack->isHot()) {
            Close();
            return true;
        }
        if (RowValue(sSel, +1, test, sizeof test)) StartAnim(1, +1);
        Change(sSel, +1);
    }

    // A click on a value pill changes the value; on "Volver" it closes; anywhere else it is the stock B (back). The latch
    // keeps a mouse click distinct from a gamepad B press, so holding the pad's B while the hand rests over a pill still
    // closes the panel. A pill that is not drawn (there is no value past the end) is not a target.
    const bool onBack = sPillBack != nullptr && sPillBack->isHot();
    const bool onLeft = sPillLeft != nullptr && sPillLeft->isHot();
    const bool onCenter = sPillCenter != nullptr && sPillCenter->isHot();
    const bool onRight = sPillRight != nullptr && sPillRight->isHot();
    const bool clicked = win_pointer_pressed() != 0;
    if (clicked && onBack) {
        Close();
    } else if (clicked && onLeft) {
        if (RowValue(sSel, -1, test, sizeof test)) {
            StartAnim(1, -1);
            Change(sSel, -1);
        }
    } else if (clicked && sSel == ROW_TOUCH_OVERLAY && (onCenter || onRight)) {
        // The Touch overlay row opens its submenu (its pills show only "Open").
        Change(sSel, +1);
    } else if (clicked && (onCenter || onRight)) {
        if (RowValue(sSel, +1, test, sizeof test)) {
            StartAnim(1, +1);
            Change(sSel, +1);
        }
    } else if (MR::testCorePadTriggerB(0)) {
        Close();
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------- the game's entry points
extern "C" {

// PauseMenu::exeSelecting, first thing: true while the options screen owns the input.
int port_options_turnSelecting(void) {
    if (port_handheld()) return 0;
    EnsureLoaded();
    PollResolution();
    if (sOpen) {
        if (sFade < 1.0f) {
            sFade += 0.075f;
            if (sFade > 1.0f) sFade = 1.0f;
        }
        if (sAnimT < 1.0f) {
            sAnimT += 0.12f;
            if (sAnimT > 1.0f) sAnimT = 1.0f;
        }
        UpdateSlide();
        UpdatePills();
        if (sTouchSub) {
            SyncTouchFromStore();
            const bool editing = port_touch_overlay_dragging() != 0;
            if (sTouchWasEditing && !editing) {
                Save();
                port_log("[options] touch controls saved");
            }
            sTouchWasEditing = editing;
        } else {
            sTouchWasEditing = false;
        }
        return HandleOpen();
    }

    // Not open: the native "Opciones" button (PauseMenu's extra layout) reports its own click through port_options_open;
    // C opens the panel too, so it can be reached without the pointer.
    if (MR::testSubPadTriggerC(0)) {
        Open();
        return 1;
    }
    return 0;
}

// PauseMenu::control, every turn: whether the menu waits for a choice, for the button's visibility and the fade.
void port_options_control(int selecting) {
    sSelecting = selecting != 0;
    if (!sSelecting && sOpen) {
        sOpen = false;
        sTouchSub = false;
        sFade = 0.0f;
        PublishOpenState();
    }
}

// The pause menu's native "Opciones" button (a duplicate of its Back button, PauseMenu.cpp) calls this when clicked.
void port_options_open(void) {
    EnsureLoaded();
    if (!sOpen) Open();
}

int port_options_is_open(void) {
    return sOpenAtomic.load(std::memory_order_acquire);
}

// android_touch.cpp: true while the full-screen Touch overlay submenu owns the screen (its own rows are tapped, so the
// real overlay steps aside and every touch aims the star pointer).
int port_options_touch_fullscreen(void) {
    return sSubAtomic.load(std::memory_order_acquire);
}

// win_main.cpp, after the window is created: the saved windowed/fullscreen/borderless choice.
int port_options_screen_mode(void) {
    if (port_handheld()) return 0;
    EnsureLoaded();
    return sOpt.screenMode;
}

// The full-screen Touch overlay submenu: backdrop, two-column list, preview frame and controls. Text is drawn afterwards
// by port_options_draw.
void DrawTouchSubmenuShapes(const TouchMenuLayout& t, float px, float py) {
    const float alphaMul = sAnimKind == 2 ? sContentAlpha : 1.0f;
    auto block = [alphaMul](Col c) { return Alpha(c, alphaMul); };
    ResetVerts();
    AddQuad(0.0f, 0.0f, t.w, t.h, Faded(Col{8, 12, 24, 238}));
    AddQuad(t.w * 0.045f, t.h * 0.118f, t.w * 0.955f, t.h * 0.118f + 1.5f, Faded(kRim));

    // Rows, two per line.
    for (int row = 0; row < kTouchRowCount; ++row) {
        const TouchRowBoxes b = TouchRowBoxesFor(t, row);
        const float y0 = b.row.y0 + sEnterY;
        const float y1 = b.row.y1 + sEnterY;
        const bool selected = row == sTouchSel;
        const bool hot = InRect(b.row, px, py);
        const Col rim = selected ? block(kGold) : block(kRimRow);
        Col fill = selected ? block(kPillHot) : block(kPill);
        if (hot && !selected) fill = block(kPillHover);
        if (row == T_RESET && selected) fill = block(kPillHover);
        AddPill(b.row.x0, y0, b.row.x1, y1, (y1 - y0) * 0.24f, fill, rim);
        if (row == T_RESET) continue;

        // Arrow buttons: a slightly brighter pad when the pointer is over it or the row is selected.
        const bool leftHot = InRect(b.left, px, py);
        const bool rightHot = InRect(b.right, px, py);
        if (leftHot) {
            AddRoundRect(b.left.x0 + 2.0f, y0 + 3.0f, b.left.x1 - 1.0f, y1 - 3.0f, (y1 - y0) * 0.20f, block(kPillHot));
        }
        if (rightHot) {
            AddRoundRect(b.right.x0 + 1.0f, y0 + 3.0f, b.right.x1 - 2.0f, y1 - 3.0f, (y1 - y0) * 0.20f, block(kPillHot));
        }
        // Left arrow (decrease), pointing left, and right arrow (increase), pointing right, centred in their boxes.
        const float tri = (y1 - y0) * 0.20f;
        const float ly = (y0 + y1) * 0.5f;
        const float lx = (b.left.x0 + b.left.x1) * 0.5f;
        const Col ac = leftHot ? block(kWhite) : (selected ? block(kGold) : block(kSoft));
        {
            Vtx a = {lx - tri * 0.75f, ly, ac.r, ac.g, ac.b, ac.a};
            Vtx b1 = {lx + tri * 0.55f, ly - tri, ac.r, ac.g, ac.b, ac.a};
            Vtx c = {lx + tri * 0.55f, ly + tri, ac.r, ac.g, ac.b, ac.a};
            AddTri(a, b1, c);
        }
        const float rx = (b.right.x0 + b.right.x1) * 0.5f;
        const Col rc = rightHot ? block(kWhite) : (selected ? block(kGold) : block(kSoft));
        {
            Vtx a = {rx + tri * 0.75f, ly, rc.r, rc.g, rc.b, rc.a};
            Vtx b1 = {rx - tri * 0.55f, ly - tri, rc.r, rc.g, rc.b, rc.a};
            Vtx c = {rx - tri * 0.55f, ly + tri, rc.r, rc.g, rc.b, rc.a};
            AddTri(a, b1, c);
        }
    }

    Projection(t.w, t.h);
    DrawShapes();
}

void DrawTouchSubmenuText(const nw4r::ut::Font* font, const TouchMenuLayout& t) {
    nw4r::ut::CharWriter writer;
    writer.SetFont(*font);
    writer.SetupGX();
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    const float alphaMul = sAnimKind == 2 ? sContentAlpha : 1.0f;
    auto block = [alphaMul](Col c) { return Alpha(c, alphaMul); };

    DrawShadowedText(writer, font, Strings().touchTitle, t.titleX, t.titleY, t.titleSize, 1, Faded(kTitle));

    for (int row = 0; row < kTouchRowCount; ++row) {
        const TouchRowBoxes b = TouchRowBoxesFor(t, row);
        const float y0 = b.row.y0 + sEnterY;
        const float y1 = b.row.y1 + sEnterY;
        const float rowH = y1 - y0;
        const bool selected = row == sTouchSel;
        if (row == T_RESET) {
            const float resetSize = t.h * 0.0255f;
            const float resetY = y0 + (rowH - resetSize) * 0.50f;
            DrawShadowedText(writer, font, Strings().touchRows[row], (b.row.x0 + b.row.x1) * 0.5f, resetY, resetSize, 1,
                             selected ? block(kWhite) : block(kSoft));
            continue;
        }
        const float labelSize = t.h * 0.0235f;
        const float valueSize = t.h * 0.025f;
        const float labelY = y0 + (rowH - labelSize) * 0.50f;
        const float valueY = y0 + (rowH - valueSize) * 0.50f;
        const Col labelCol = selected ? block(kWhite) : block(Col{214, 224, 240, 255});
        const Col valueCol = selected ? block(kGold) : block(kSoft);
        DrawShadowedText(writer, font, Strings().touchRows[row], b.row.x0 + t.w * 0.010f, labelY, labelSize, 0, labelCol);
        char value[24];
        FormatTouchValue(row, TouchValue(row), value, sizeof value);
        DrawShadowedText(writer, font, value, (b.value.x0 + b.value.x1) * 0.5f, valueY, valueSize, 1, valueCol);
    }

    // Selected row's description in the strip between the rows and the controls.
    DrawShadowedText(writer, font, Strings().touchDescs[sTouchSel], t.descX, t.descY + sEnterY, t.descSize, 1,
                     block(kGold));

    DrawShadowedText(writer, font, Strings().touchHint, t.w * 0.5f, t.hintY, t.hintSize, 1, Faded(kFooter));

    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
}

// PauseMenu::draw, after the menu's own layout: the whole screen while open (the button is a real layout pane).
void port_options_draw(void) {
    if (port_handheld()) return;
    const nw4r::ut::Font* font = MR::getFontOnCurrentLanguage();
    if (!font) return;
    UpdateUiLanguage();
    if (!sOpen) {
        // A language change is waiting for the restart: the pause menu is still
        // on screen, so the notice rides over it.
        DrawNotice(font);
        return;
    }
    // F11 / Esc change the mode behind the panel: the row always shows what is really on screen, and Close() saves it.
    sOpt.screenMode = ClampInt(win_get_screen_mode(), 0, kScreenModeCount - 1);

    if (sTouchSub) {
        float nx = 0.0f, ny = 0.0f;
        port_pointer_norm(&nx, &ny);
        const TouchMenuLayout t = MakeTouchMenuLayout();
        DrawTouchSubmenuShapes(t, (nx + 1.0f) * 0.5f * t.w, (ny + 1.0f) * 0.5f * t.h);
        sPillBack->drawPill(0.0f, 0.0f);
        Projection(t.w, t.h);
        DrawTouchSubmenuText(font, t);
        GXSetCullMode(GX_CULL_NONE);
        return;
    }

    const Layout l = MakeLayout();
    const float blockAlpha = sAnimKind == 2 ? sContentAlpha : 1.0f;

    ResetVerts();

    Projection(l.w, l.h);
    DrawShapes();

    // The pills are the game's own layout actors, drawn with the pause menu's button art and animations, over the live
    // pause-menu scene: no black sheet between them.
    sPillLeft->drawPill(0.0f, 0.0f);
    sPillRight->drawPill(0.0f, 0.0f);
    sPillCenter->drawPill(0.0f, 0.0f);
    sPillBack->drawPill(0.0f, 0.0f);

    Projection(l.w, l.h);
    nw4r::ut::CharWriter writer;
    writer.SetFont(*font);
    writer.SetupGX();
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);

    // Title (fixed), then the selected option's name and description, which travel with the option block.
    DrawShadowedText(writer, font, Strings().title, l.titleX, l.titleY + sEnterY, l.titleSize, 1, Faded(kTitle));
    DrawShadowedText(writer, font, OptionName(sSel), l.w * 0.5f, l.subY + sOffY + sEnterY, l.subSize, 1,
                     Alpha(kLabel, blockAlpha));
    DrawShadowedText(writer, font, OptionDesc(sSel), l.w * 0.5f, l.descY + sOffY + sEnterY, l.descSize, 1,
                     Alpha(kFooter, blockAlpha));

    DrawShadowedText(writer, font, Strings().hint, l.w * 0.5f, l.hintY, l.hintSize, 1, Faded(kFooter));

    // (the layouts drawn after this one set their own projection, matrices, vertex format and TEV)
    GXSetZMode(GX_FALSE, GX_NEVER, GX_FALSE);
    GXSetCullMode(GX_CULL_NONE);
}

// win_main.cpp, once, before the renderer and the audio system start: the saved choices become the process' defaults.
void port_options_apply_startup(void) {
    if (port_handheld()) return;
    EnsureLoaded();
    if (!getenv("GXV_RENDER_SIZE")) {
        const ResOption& r = kRes[sOpt.res];
        char value[32];
        snprintf(value, sizeof value, "%dx%d", r.w, r.h);
        SetEnvironment("GXV_RENDER_SIZE", value);
    }
    win_set_fps_overlay(sOpt.fpsOverlay);
    win_set_fps_limit(sOpt.fpsLimit);
    ApplyAAMode();
    ApplyTouchOverlay();
    // The game reads its language once, at start (Language.cpp -> SCGetLanguage); this is where the saved choice is
    // handed to dvd.cpp before boot. The disc's own first language is used when nothing (or nothing present) is saved.
    if (sOpt.language[0] != '\0') {
        port_language_set(sOpt.language);
    }
    UpdateUiLanguage();
    port_log("[options] startup: %s, %s, widescreen %s, sfx %d%%, bgm %d%%, fps overlay %s, fps limit %d, "
             "antialiasing %s, language %s, "
             "touch opacity %d%%, scale %d%%, offset %d%%/%d%%",
             kRes[sOpt.res].label, Strings().screenModes[sOpt.screenMode], sOpt.wide ? "on" : "off", sOpt.sfx * 10,
             sOpt.bgm * 10, sOpt.fpsOverlay ? "on" : "off", sOpt.fpsLimit, Strings().aaModes[sOpt.aaMode],
             sOpt.language[0] != '\0' ? sOpt.language : "(disc)", sOpt.touch.opacity, sOpt.touch.scale, sOpt.touch.posX,
             sOpt.touch.posY);
}

// AudSystem.cpp: the player's gain multipliers (0..1) over the game's own master volumes.
float port_audio_se_gain(void) {
    EnsureLoaded();
    return SeGain();
}
float port_audio_bgm_gain(void) {
    EnsureLoaded();
    return BgmGain();
}

}  // extern "C"
