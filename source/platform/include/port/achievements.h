// Achievements for the PC/Android port (SMG_001 .. SMG_050).
//
// This header is the only interface between the platform layer (the pure logic in
// platform/src/port/achievements.cpp and the panel/toast in achievements_ui.cpp)
// and the decompiled game (decomp/src/Game/System/PortAchievements.cpp calls the
// event entry points below from the real gameplay sites). It must not include any
// decompiler header, so both CMake globs can compile it.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PORT_ACH_COUNT 50

// Snapshot of the persistent/session state polled once per game turn by the glue.
typedef struct PortAchSnapshot {
    int inGame;          // an actual gameplay stage is running (not menus/observatory)
    int playerPresent;
    int playerAlive;
    int currentIsMario;  // GameDataHolder::isDataMario()
    int currentStars;    // GameDataHolder::calcCurrentPowerStarNum() for that character
    int astroDome;       // MR::isOnGameEventFlagUseAstroDome()
    int luigiRescued;    // MR::isOnGameEventFlagLuigiRescued()
    int bowserFinal;     // ViewNormalEnding / SpecialStarGrand7
    int openedDomes;     // MR::calcOpenedAstroDomeNum()
    int galaxiesVisited;
    int galaxiesTotal;
    int grandStars;      // count of hasGrandStar(1..7)
    int secretStars;     // count of SpecialStarGreen1..3 + SpecialStarRed1 + SpecialStarFinalChallenge
    int lives;           // MR::getPlayerLeft()
    int health;          // MarioActor::getHealth()
    int playerMode;      // MarioActor::mPlayerMode (0 normal, 1..6 power-ups, 9 tornado)
    int onGround;        // MR::isOnGroundPlayer()
    int bossAlive;       // at least one live actor from the main boss list is in the stage
    float playerX, playerY, playerZ;
    char stage[64];      // MR::getCurrentStageName() or ""
} PortAchSnapshot;

typedef struct PortAchStarEvent {
    int isComet;         // GalaxyStatusAccessor::isCometStar(scenario)
    int isHidden;        // GalaxyStatusAccessor::isHiddenStar(scenario)
    int health;          // current player health at the moment the star is awarded
    int lives;           // current player lives
} PortAchStarEvent;

typedef struct PortAchInfo {
    const char* id;          // "SMG_001" ..
    const char* name;        // visible name (even when hidden)
    const char* desc;        // visible description
    int points;              // score value
    int hidden;              // 1 = show "???" until unlocked
    int unlocked;            // 1 = unlocked
    const char* unlockedAt;  // ISO-8601 UTC string or NULL
} PortAchInfo;

// ---------------------------------------------------------------- lifecycle / logic
// All entry points call EnsureLoaded() lazily; an explicit port_ach_init() is
// offered for the host to load/save the file early (it is safe to call twice).
void port_ach_init(void);

void port_ach_tick(const PortAchSnapshot* pSnapshot, double dt);
void port_ach_on_star_completed(const PortAchStarEvent* pEvent);
void port_ach_on_galaxy_enter(const char* pStageName, int scenarioNo, int isRetry);
void port_ach_on_coin_delta(int delta);
void port_ach_on_starbit(int count);
void port_ach_on_pointer_pull(void);
void port_ach_on_pointer_shoot(void);
void port_ach_on_enemy_defeated(void);
void port_ach_on_boss_defeated(void);
void port_ach_on_luma_fed(void);
void port_ach_on_checkpoint_used(void);
void port_ach_on_player_damaged(void);
void port_ach_on_player_death(int cause);  // cause 0 = normal, 1 = abyss/black hole
void port_ach_on_life_lost(void);           // miss demo finished: reset per-death state
void port_ach_on_player_mode(int mode);
void port_ach_on_boo_wall(void);
void port_ach_on_hopper_bounce(void);
void port_ach_on_air_jump(void);

// ---------------------------------------------------------------- queries / toasts
int port_ach_unlocked_count(void);
void port_ach_get_info(int index, PortAchInfo* pOut);
// Pops the next newly unlocked achievement (index 0..49) for the toast, or -1.
int port_ach_pop_toast(void);

// ---------------------------------------------------------------- panel UI (achievements_ui.cpp)
void port_ach_ui_open(void);
int port_ach_turnSelecting(void);   // called first thing in PauseMenu::exeSelecting
void port_ach_control(int selecting);  // called from PauseMenu::control
void port_ach_draw(void);           // called from PauseMenu::draw
int port_ach_is_open(void);
void port_ach_draw_toast(void);     // called every frame from GameScene::draw2D

#ifdef __cplusplus
}
#endif
