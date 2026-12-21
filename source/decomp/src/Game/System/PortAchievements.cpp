#include "Game/System/PortAchievements.hpp"

#include <cstring>

#include "Game/LiveActor/AllLiveActorGroup.hpp"
#include "Game/LiveActor/LiveActor.hpp"
#include "Game/Player/MarioAccess.hpp"
#include "Game/Player/MarioActor.hpp"
#include "Game/Scene/SceneObjHolder.hpp"
#include "Game/System/GalaxyStatusAccessor.hpp"
#include "Game/System/GameDataFunction.hpp"
#include "Game/System/GameDataGalaxyStorage.hpp"
#include "Game/System/GameDataHolder.hpp"
#include "Game/Util/EventUtil.hpp"
#include "Game/Util/LiveActorUtil.hpp"
#include "Game/Util/PlayerUtil.hpp"
#include "Game/Util/SceneUtil.hpp"

#include "port/achievements.h"

namespace {

bool sTeardown = false;

bool IsBossName(const char* pName) {
    if (pName == nullptr) {
        return false;
    }
    static const char* const sBossNames[] = {
        "BossBegoman", "BossStinkBug", "DinoPackun", "DinoPackunVs2", "Dodoryu", "KoopaVs1", "KoopaVs2",
        "KoopaVs3", "OtaKing", "Polta", "SkeletalFishBoss", "TombSpider", "BossKameck", "BossKameck2",
        "TripodBoss", "Tripod2Boss", "KoopaJrShip", "IceMerameraKing",
    };
    for (unsigned i = 0; i < sizeof(sBossNames) / sizeof(sBossNames[0]); ++i) {
        if (std::strcmp(pName, sBossNames[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool IsEnemyName(const char* pName) {
    if (pName == nullptr) {
        return false;
    }
    static const char* const sEnemyNames[] = {
        "Kuribo", "KuriboChief", "KuriboMini", "Kabokuri", "BombHei", "Bomb", "BombHeiLauncher", "BombLauncher",
        "TakoHei", "OtaRock", "Meramera", "IceMeramera", "EyeBeamer", "BigBirikyu", "Birikyu", "HomingKiller",
        "CocoSambo", "SamboHead", "BegomanBaby", "BegomanSpring", "BegomanSpringHide", "BegomanSpike", "FireBubble",
        "BallBeamer", "JumpBeamer", "JumpGuarder", "RingBeamer", "Pukupuku", "BombTeresa", "Teresa", "TeresaChief",
        "TeresaWater", "Torpedo", "Dossun", "Onimasu", "OnimasuPivot", "Unizo", "UnizoLand", "UnizoShoal", "Kiraira",
        "NokonokoLand", "Gesso", "Poihana", "Snakehead", "SnakeheadSmall", "Jellyfish", "JellyfishElectric", "Kanina",
        "KaninaRed", "Takobo", "Karikari", "KoteBug", "Balloonfish", "Jiraira", "Mogu", "Mogucchi", "JumpSpider",
        "StringSpider", "PackunPetit", "StinkBugSmall", "StinkBugParent", "BasaBasa", "BasaBasaIce", "Metbo",
        "BombBird", "MechanicKoopaMini", "Karon", "HammerHeadPackun", "DharmaSambo", "SearchBeamer", "Petari",
        "MagnumKiller", "Hanachan", "SkeletalFishBaby",
    };
    for (unsigned i = 0; i < sizeof(sEnemyNames) / sizeof(sEnemyNames[0]); ++i) {
        if (std::strcmp(pName, sEnemyNames[i]) == 0) {
            return true;
        }
    }
    return false;
}

int CountLiveBosses() {
    AllLiveActorGroup* pGroup = MR::getAllLiveActorGroup();
    if (pGroup == nullptr) {
        return 0;
    }
    int count = 0;
    const int num = pGroup->getObjNum();
    for (int i = 0; i < num; ++i) {
        LiveActor* pActor = pGroup->getActor(i);
        if (pActor == nullptr || MR::isDead(pActor)) {
            continue;
        }
        if (IsBossName(pActor->getName())) {
            ++count;
        }
    }
    return count;
}

}  // namespace

namespace PortAchievements {

void Tick() {
    // GameSequenceProgress::update also runs while the game boots, before a scene is
    // set up: none of the MR scene helpers are safe until the actor scene exists.
    if (!MR::isExistSceneObj(SceneObj_AllLiveActorGroup)) {
        return;
    }

    PortAchSnapshot snap;
    std::memset(&snap, 0, sizeof snap);

    snap.inGame = MR::isEqualSceneName("Game") && !MR::isStageFileSelect() && !MR::isStageAstroLocation();

    MarioActor* pPlayer = MR::isExistSceneObj(SceneObj_MarioHolder) ? MarioAccess::getPlayerActor() : nullptr;
    snap.playerPresent = pPlayer != nullptr ? 1 : 0;
    snap.playerAlive = (pPlayer != nullptr && !MR::isPlayerDead() && pPlayer->getHealth() > 0) ? 1 : 0;
    if (pPlayer != nullptr) {
        snap.health = static_cast<int>(pPlayer->getHealth());
        snap.playerMode = static_cast<int>(pPlayer->mPlayerMode);
    }

    snap.currentIsMario = GameDataFunction::isDataMario() ? 1 : 0;
    snap.currentStars = static_cast<int>(GameDataFunction::calcCurrentPowerStarNum());
    snap.astroDome = MR::isOnGameEventFlagUseAstroDome() ? 1 : 0;
    snap.luigiRescued = MR::isOnGameEventFlagLuigiRescued() ? 1 : 0;
    snap.bowserFinal = MR::isOnGameEventFlagViewNormalEnding() ? 1 : 0;
    snap.openedDomes = static_cast<int>(MR::calcOpenedAstroDomeNum());

    GameDataHolder* pHolder = GameDataFunction::getCurrentGameDataHolder();
    if (pHolder != nullptr && pHolder->mAllGalaxyStorage != nullptr) {
        GameDataAllGalaxyStorage* pStorage = pHolder->mAllGalaxyStorage;
        const int galaxyNum = pStorage->getGalaxyNum();
        snap.galaxiesTotal = galaxyNum;
        int visited = 0;
        for (int i = 0; i < galaxyNum; ++i) {
            GameDataSomeGalaxyStorage* pGalaxy = pStorage->getGalaxyStorage(i);
            if (pGalaxy != nullptr && pGalaxy->mAlreadyVisitedFlags != 0) {
                ++visited;
            }
        }
        snap.galaxiesVisited = visited;
    }

    int grandStars = 0;
    for (int i = 1; i <= 7; ++i) {
        if (MR::hasGrandStar(i)) {
            ++grandStars;
        }
    }
    snap.grandStars = grandStars;

    static const char* const sSecretFlags[] = {
        "SpecialStarGreen1", "SpecialStarGreen2", "SpecialStarGreen3", "SpecialStarRed1", "SpecialStarFinalChallenge",
    };
    int secretStars = 0;
    for (unsigned i = 0; i < sizeof(sSecretFlags) / sizeof(sSecretFlags[0]); ++i) {
        if (GameDataFunction::isOnGameEventFlag(sSecretFlags[i])) {
            ++secretStars;
        }
    }
    snap.secretStars = secretStars;

    snap.lives = static_cast<int>(GameDataFunction::getPlayerLeft());
    snap.onGround = (pPlayer != nullptr && MR::isOnGroundPlayer()) ? 1 : 0;
    snap.bossAlive = CountLiveBosses();

    if (pPlayer != nullptr) {
        const TVec3f* pPos = MR::getPlayerPos();
        if (pPos != nullptr) {
            snap.playerX = pPos->x;
            snap.playerY = pPos->y;
            snap.playerZ = pPos->z;
        }
    }

    const char* pStage = MR::getCurrentStageName();
    if (pStage != nullptr) {
        std::strncpy(snap.stage, pStage, sizeof snap.stage - 1);
        snap.stage[sizeof snap.stage - 1] = '\0';
    }

    port_ach_tick(&snap, 1.0 / 60.0);
}

void OnPowerStarCollected(const char* pGalaxyName, int scenarioNo, bool isOwned) {
    if (!isOwned || pGalaxyName == nullptr) {
        return;
    }

    PortAchStarEvent event;
    std::memset(&event, 0, sizeof event);

    GalaxyStatusAccessor accessor = MR::makeGalaxyStatusAccessor(pGalaxyName);
    event.isComet = accessor.isCometStar(scenarioNo) ? 1 : 0;
    event.isHidden = accessor.isHiddenStar(scenarioNo) ? 1 : 0;

    MarioActor* pPlayer = MR::isExistSceneObj(SceneObj_MarioHolder) ? MarioAccess::getPlayerActor() : nullptr;
    event.health = pPlayer != nullptr ? static_cast<int>(pPlayer->getHealth()) : 0;
    event.lives = static_cast<int>(GameDataFunction::getPlayerLeft());

    port_ach_on_star_completed(&event);
}

void OnGalaxyEnter(const char* pStageName, int scenarioNo, bool isRetry) {
    port_ach_on_galaxy_enter(pStageName, scenarioNo, isRetry ? 1 : 0);
}

void OnCoins(int delta) {
    port_ach_on_coin_delta(delta);
}

void OnStarBit(int count) {
    port_ach_on_starbit(count);
}

void OnPointerUsed() {
    port_ach_on_pointer_shoot();
}

void OnPointerPulled() {
    port_ach_on_pointer_pull();
}

void OnActorKilled(LiveActor* pActor) {
    if (pActor == nullptr || sTeardown) {
        return;
    }
    if (MR::isDead(pActor)) {
        return;
    }

    const char* pName = pActor->getName();
    if (IsBossName(pName)) {
        port_ach_on_boss_defeated();
    } else if (IsEnemyName(pName)) {
        port_ach_on_enemy_defeated();
    }
}

void OnTeardownBegin() {
    sTeardown = true;
}

void OnTeardownEnd() {
    sTeardown = false;
}

void OnLumaFed() {
    port_ach_on_luma_fed();
}

void OnCheckpointUsed() {
    port_ach_on_checkpoint_used();
}

void OnPlayerDamaged() {
    port_ach_on_player_damaged();
}

void OnPlayerDeath(int cause) {
    port_ach_on_player_death(cause);
}

void OnLifeLost() {
    port_ach_on_life_lost();
}

void OnAirJump() {
    port_ach_on_air_jump();
}

void OnBooWall() {
    port_ach_on_boo_wall();
}

void OnHopperBounce() {
    port_ach_on_hopper_bounce();
}

}  // namespace PortAchievements
