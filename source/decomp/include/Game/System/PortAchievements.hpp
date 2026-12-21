#pragma once

// Game-side glue for the port's achievements (SMG_001 .. SMG_050).
//
// The pure logic and the JSON persistence live in platform/src/port/achievements.cpp;
// this glue is compiled into the decomp and calls the platform API from the real
// gameplay sites (stars, coins, deaths, kills, jumps...). The only platform header
// used here is <port/achievements.h>; the gameplay hooks include this header.

class LiveActor;

namespace PortAchievements {
    void Tick();

    void OnPowerStarCollected(const char* pGalaxyName, int scenarioNo, bool isOwned);
    void OnGalaxyEnter(const char* pStageName, int scenarioNo, bool isRetry);
    void OnCoins(int delta);
    void OnStarBit(int count);
    void OnPointerUsed();
    void OnPointerPulled();
    void OnActorKilled(LiveActor* pActor);
    void OnTeardownBegin();
    void OnTeardownEnd();
    void OnLumaFed();
    void OnCheckpointUsed();
    void OnPlayerDamaged();
    void OnPlayerDeath(int cause);
    void OnLifeLost();
    void OnAirJump();
    void OnBooWall();
    void OnHopperBounce();
}  // namespace PortAchievements
