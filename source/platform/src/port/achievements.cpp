// Core achievement logic for Luma Galaxy (SMG_001 .. SMG_050).
//
// Pure C++ (no decompiler headers): the game-side glue lives in
// decomp/src/Game/System/PortAchievements.cpp and translates the game's real
// events (stars, coins, deaths, kills...) into the calls declared in
// port/achievements.h. State is stored in achievements.json next to options.ini
// with the minimal schema requested by the spec plus an internal "_stats" block
// that keeps the accumulating counters across sessions.
#include "port/achievements.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "port/port.h"

namespace {

struct AchDef {
    const char* id;
    const char* name;
    const char* desc;
    int points;
    int hidden;
};

// Table from the design document (smg_logros.md), in the same order.
const AchDef kAch[PORT_ACH_COUNT] = {
    {"SMG_001", "Primer Destello", "Consigue tu primera Power Star.", 5, 0},
    {"SMG_002", "Bienvenido al Observatorio", "Completa el prólogo y llega al Observatorio.", 5, 0},
    {"SMG_003", "Fontanero Estelar", "Consigue 10 estrellas con Mario.", 10, 0},
    {"SMG_004", "Coleccionista Orbital", "Consigue 30 estrellas con Mario.", 15, 0},
    {"SMG_005", "Constelación Personal", "Consigue 60 estrellas con Mario.", 25, 0},
    {"SMG_006", "Casi en Órbita", "Consigue 90 estrellas con Mario.", 35, 0},
    {"SMG_007", "Salvador de la Galaxia", "Derrota a Bowser final y consigue 120 estrellas con Mario.", 100, 0},
    {"SMG_008", "El Otro Fontanero", "Desbloquea a Luigi.", 25, 0},
    {"SMG_009", "Gemelo Estelar", "Consigue 120 estrellas con Luigi.", 100, 0},
    {"SMG_010", "242", "Consigue todas las estrellas del juego.", 150, 0},
    {"SMG_011", "Monedero Cósmico", "Acumula 1.000 monedas en total.", 15, 0},
    {"SMG_012", "Rey de la Caja", "Acumula 5.000 monedas en total.", 30, 0},
    {"SMG_013", "Explorador de Domos", "Visita todos los domos del Observatorio.", 30, 0},
    {"SMG_014", "Turista Galáctico", "Visita 20 galaxias distintas.", 20, 0},
    {"SMG_015", "Cartógrafo Estelar", "Visita todas las galaxias del juego.", 50, 0},
    {"SMG_016", "Amigo de los Lumas", "Alimenta a 10 Lumas hambrientos.", 20, 0},
    {"SMG_017", "Banquete Estelar", "Alimenta a 20 Lumas hambrientos.", 35, 0},
    {"SMG_018", "Cazador de Cometas", "Completa 5 estrellas de cometa.", 25, 0},
    {"SMG_019", "Cometa Imparable", "Completa 15 estrellas de cometa.", 50, 0},
    {"SMG_020", "Sin un Rasguño", "Completa una galaxia sin recibir daño.", 15, 0},
    {"SMG_021", "Intocable", "Completa 5 galaxias seguidas sin recibir daño.", 40, 0},
    {"SMG_022", "A un Toque", "Completa una estrella con 1 segmento de vida.", 30, 0},
    {"SMG_023", "Suerte Cósmica", "Completa una estrella con 1 vida restante.", 20, 0},
    {"SMG_024", "Jefe Perfecto", "Derrota a un jefe sin recibir daño.", 25, 0},
    {"SMG_025", "Jefe de Jefes", "Derrota a todos los jefes principales.", 60, 0},
    {"SMG_026", "Exterminador", "Derrota 100 enemigos.", 10, 0},
    {"SMG_027", "Plaga Cósmica", "Derrota 1.000 enemigos.", 35, 0},
    {"SMG_028", "Lluvia de Bits", "Recoge 50 Star Bits en 10 segundos.", 15, 0},
    {"SMG_029", "Coleccionista de Bits", "Recoge 1.000 Star Bits en total.", 15, 0},
    {"SMG_030", "Arquero Estelar", "Recoge 100 objetos con el puntero.", 20, 0},
    {"SMG_031", "Transformación Total", "Usa todas las transformaciones disponibles.", 30, 0},
    {"SMG_032", "Abeja Reina", "Vuela con el traje de abeja durante 30 segundos sin tocar el suelo.", 20, 0},
    {"SMG_033", "Fantasma Viajero", "Atraviesa 10 paredes con Boo Mario.", 20, 0},
    {"SMG_034", "Resorte Humano", "Rebota 50 veces con el traje de resorte.", 15, 0},
    {"SMG_035", "Sin Checkpoint", "Completa una galaxia sin usar checkpoint.", 25, 0},
    {"SMG_036", "Muerte Cero", "Completa una galaxia sin morir.", 15, 0},
    {"SMG_037", "Racha Estelar", "Consigue 3 estrellas seguidas sin morir.", 25, 0},
    {"SMG_038", "Perseverancia", "Muere 50 veces.", 10, 0},
    {"SMG_039", "¿Otra Vez?", "Muere 5 veces en el mismo punto.", 10, 0},
    {"SMG_040", "Agujero Negro Personal", "Cae 10 veces en un agujero negro.", 10, 0},
    {"SMG_041", "Velocista", "Completa una galaxia por debajo de un tiempo configurable.", 40, 0},
    {"SMG_042", "Maratón", "Juega durante 2 horas acumuladas.", 10, 0},
    {"SMG_043", "Estrella Oculta", "Encuentra una estrella secreta.", 20, 1},
    {"SMG_044", "Coleccionista de Secretos", "Encuentra 5 estrellas secretas.", 50, 1},
    {"SMG_045", "Sin Puntero", "Completa una fase sin usar el puntero.", 30, 0},
    {"SMG_046", "Salto Encadenado", "Encadena 5 saltos sin tocar el suelo.", 20, 0},
    {"SMG_047", "Gravedad Cero", "Permanece 30 segundos sin tocar ninguna superficie.", 20, 0},
    {"SMG_048", "Coleccionista de Vidas", "Consigue 99 vidas.", 15, 0},
    {"SMG_049", "Todo o Nada", "Completa una fase con 1 vida y sin recibir daño.", 50, 0},
    {"SMG_050", "Maestro del Cosmos", "Desbloquea todos los demás logros.", 200, 0},
};

const char* const kFile = "achievements.json";

struct Stats {
    int coinsTotal;
    int starBitsTotal;
    int enemiesTotal;
    int lumasTotal;
    int cometsTotal;
    int deathsTotal;
    int abyssDeathsTotal;
    double timePlayed;  // seconds
    int starsMario;     // best star count seen with Mario's save data
    int starsLuigi;     // best star count seen with Luigi's save data
    int pointerObjects;
    int booWalls;
    int hopperBounces;
    unsigned transformsMask;
};

Stats gStats = {};
bool gUnlocked[PORT_ACH_COUNT] = {};
char gUnlockedAt[PORT_ACH_COUNT][24] = {};
int gUnlockedCount = 0;
bool gInited = false;
bool gDirty = false;
double gNow = 0.0;          // real seconds since load, used by the save throttle and timers
double gLastSave = 0.0;

// Sliding window for SMG_028 (50 Star Bits in 10 seconds).
struct BitSample {
    double t;
    int n;
};
BitSample gBitWindow[256] = {};
int gBitHead = 0;
int gBitCount = 0;

// Per-attempt galaxy session state.
char gStage[64] = "";
bool gGalaxyActive = false;
double gGalaxyTime = 0.0;
bool gGalaxyDamaged = false;
int gGalaxyDeaths = 0;
bool gGalaxyCheckpoint = false;
bool gGalaxyPointerUsed = false;
bool gDeathReported = false;
int gNoDamageStreak = 0;
int gStarNoDeathStreak = 0;
int gDeathsSinceLastStar = 0;
double gBeeAirTime = 0.0;
double gNoSurfaceTime = 0.0;
int gAirJumpChain = 0;
bool gBossAlive = false;
bool gBossDamaged = false;

// Last seen player state (for the death/life-lost fallback).
PortAchSnapshot gLastSnap = {};

// Deaths at the same quantized point (SMG_039).
struct DeathPoint {
    char stage[24];
    int x, y, z;
    int count;
};
DeathPoint gDeathPoints[32] = {};
int gDeathPointCount = 0;

char gSpeedrunSecBuf[32] = "300";
double gSpeedrunSec = 300.0;

// Toast queue with the indices of newly unlocked achievements.
int gToast[32] = {};
int gToastHead = 0;
int gToastCount = 0;

void PushToast(int idx) {
    if (gToastCount >= 32) {
        return;
    }
    gToast[(gToastHead + gToastCount) % 32] = idx;
    ++gToastCount;
}

void SaveNow();

const char* IsoNow(char* out, size_t n) {
    const time_t t = time(nullptr);
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    if (strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tmv) == 0) {
        if (n > 0) out[0] = '\0';
    }
    return out;
}

void SaveNow() {
    FILE* f = fopen(kFile, "wb");
    if (f == nullptr) {
        port_log("[ach] cannot write %s", kFile);
        return;
    }
    fprintf(f, "{\n");
    for (int i = 0; i < PORT_ACH_COUNT; ++i) {
        if (gUnlocked[i]) {
            fprintf(f, "  \"%s\": {\"unlocked\": true, \"unlocked_at\": \"%s\"},\n", kAch[i].id, gUnlockedAt[i]);
        } else {
            fprintf(f, "  \"%s\": {\"unlocked\": false, \"unlocked_at\": null},\n", kAch[i].id);
        }
    }
    fprintf(f,
            "  \"_stats\": {\n"
            "    \"coins_total\": %d,\n"
            "    \"starbits_total\": %d,\n"
            "    \"enemies_total\": %d,\n"
            "    \"lumas_total\": %d,\n"
            "    \"comets_total\": %d,\n"
            "    \"deaths_total\": %d,\n"
            "    \"abyss_deaths_total\": %d,\n"
            "    \"time_played_ms\": %.0f,\n"
            "    \"stars_mario\": %d,\n"
            "    \"stars_luigi\": %d,\n"
            "    \"pointer_objects\": %d,\n"
            "    \"boo_walls\": %d,\n"
            "    \"hopper_bounces\": %d,\n"
            "    \"transforms_mask\": %u\n"
            "  }\n"
            "}\n",
            gStats.coinsTotal, gStats.starBitsTotal, gStats.enemiesTotal, gStats.lumasTotal, gStats.cometsTotal, gStats.deathsTotal,
            gStats.abyssDeathsTotal, gStats.timePlayed * 1000.0, gStats.starsMario, gStats.starsLuigi, gStats.pointerObjects, gStats.booWalls,
            gStats.hopperBounces, gStats.transformsMask);
    fclose(f);
    gDirty = false;
    gLastSave = gNow;
}

bool ReadIntKey(const char* json, const char* key, int* out) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (p == nullptr) {
        return false;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != ':') return false;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    char* end = nullptr;
    const double v = strtod(p, &end);
    if (end == p) return false;
    *out = static_cast<int>(v + (v < 0 ? -0.5 : 0.5));
    return true;
}

bool ReadDoubleKey(const char* json, const char* key, double* out) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (p == nullptr) {
        return false;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != ':') return false;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    char* end = nullptr;
    const double v = strtod(p, &end);
    if (end == p) return false;
    *out = v;
    return true;
}

void LoadFile() {
    FILE* f = fopen(kFile, "rb");
    if (f == nullptr) {
        return;
    }
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > 4 * 1024 * 1024) {
        fclose(f);
        return;
    }
    char* json = static_cast<char*>(malloc(static_cast<size_t>(len) + 1));
    if (json == nullptr) {
        fclose(f);
        return;
    }
    const size_t got = fread(json, 1, static_cast<size_t>(len), f);
    json[got] = '\0';
    fclose(f);

    gUnlockedCount = 0;
    for (int i = 0; i < PORT_ACH_COUNT; ++i) {
        gUnlocked[i] = false;
        gUnlockedAt[i][0] = '\0';
        char key[16];
        snprintf(key, sizeof key, "\"SMG_%03d\"", i + 1);
        const char* p = strstr(json, key);
        if (p == nullptr) continue;
        p += strlen(key);
        const char* unlocked = strstr(p, "\"unlocked\"");
        if (unlocked == nullptr) continue;
        const char* nextObj = strchr(p, '}');
        if (nextObj != nullptr && unlocked > nextObj) continue;
        const char* q = strchr(unlocked, ':');
        if (q == nullptr) continue;
        while (*q == ':' || *q == ' ' || *q == '\t') ++q;
        if (strncmp(q, "true", 4) == 0) {
            gUnlocked[i] = true;
            ++gUnlockedCount;
            const char* at = strstr(unlocked, "\"unlocked_at\"");
            if (at != nullptr && (nextObj == nullptr || at < nextObj)) {
                const char* c = strchr(at, ':');
                if (c != nullptr) {
                    ++c;
                    while (*c == ' ' || *c == '\t') ++c;
                    if (*c == '"') {
                        ++c;
                        int k = 0;
                        while (*c != '\0' && *c != '"' && k < 23) {
                            gUnlockedAt[i][k++] = *c++;
                        }
                        gUnlockedAt[i][k] = '\0';
                    }
                }
            }
        }
    }

    int v = 0;
    if (ReadIntKey(json, "coins_total", &v)) gStats.coinsTotal = v;
    if (ReadIntKey(json, "starbits_total", &v)) gStats.starBitsTotal = v;
    if (ReadIntKey(json, "enemies_total", &v)) gStats.enemiesTotal = v;
    if (ReadIntKey(json, "lumas_total", &v)) gStats.lumasTotal = v;
    if (ReadIntKey(json, "comets_total", &v)) gStats.cometsTotal = v;
    if (ReadIntKey(json, "deaths_total", &v)) gStats.deathsTotal = v;
    if (ReadIntKey(json, "abyss_deaths_total", &v)) gStats.abyssDeathsTotal = v;
    if (ReadIntKey(json, "stars_mario", &v)) gStats.starsMario = v;
    if (ReadIntKey(json, "stars_luigi", &v)) gStats.starsLuigi = v;
    if (ReadIntKey(json, "pointer_objects", &v)) gStats.pointerObjects = v;
    if (ReadIntKey(json, "boo_walls", &v)) gStats.booWalls = v;
    if (ReadIntKey(json, "hopper_bounces", &v)) gStats.hopperBounces = v;
    unsigned uv = 0;
    if (ReadIntKey(json, "transforms_mask", &v)) {
        uv = static_cast<unsigned>(v);
        gStats.transformsMask = uv;
    }
    double d = 0.0;
    if (ReadDoubleKey(json, "time_played_ms", &d)) {
        gStats.timePlayed = d / 1000.0;
    }
    free(json);
    port_log("[ach] loaded %s (%d/%d unlocked)", kFile, gUnlockedCount, PORT_ACH_COUNT);
}

void EnsureLoaded() {
    if (gInited) {
        return;
    }
    gInited = true;
    memset(&gStats, 0, sizeof gStats);
    gUnlockedCount = 0;
    FILE* pExisting = fopen(kFile, "rb");
    if (pExisting != nullptr) {
        fclose(pExisting);
    } else {
        // First run: write the full locked table so the file exists with the spec's schema.
        SaveNow();
    }
    LoadFile();
    const char* env = getenv("LUMA_ACH_SPEEDRUN_SEC");
    if (env != nullptr && env[0] != '\0') {
        const double sec = atof(env);
        if (sec > 0.0 && sec < 86400.0) {
            gSpeedrunSec = sec;
            snprintf(gSpeedrunSecBuf, sizeof gSpeedrunSecBuf, "%.0f", sec);
        }
    }
    port_log("[ach] speedrun threshold: %.0f s (env LUMA_ACH_SPEEDRUN_SEC)", gSpeedrunSec);
}

void Unlock(int idx) {
    if (idx < 0 || idx >= PORT_ACH_COUNT || gUnlocked[idx]) {
        return;
    }
    gUnlocked[idx] = true;
    IsoNow(gUnlockedAt[idx], sizeof gUnlockedAt[idx]);
    ++gUnlockedCount;
    PushToast(idx);
    port_log("[ach] unlocked %s (%s) +%d pts", kAch[idx].id, kAch[idx].name, kAch[idx].points);
    SaveNow();
    if (idx != PORT_ACH_COUNT - 1 && gUnlockedCount >= PORT_ACH_COUNT - 1) {
        Unlock(PORT_ACH_COUNT - 1);
    }
}

void UnlockIf(int idx, bool cond) {
    if (cond) Unlock(idx);
}

void MarkDirty() {
    gDirty = true;
}

void CountDeath(int cause) {
    if (gDeathReported) {
        return;
    }
    gDeathReported = true;
    ++gStats.deathsTotal;
    ++gDeathsSinceLastStar;
    ++gGalaxyDeaths;
    if (cause == 1) {
        ++gStats.abyssDeathsTotal;
    }
    // Same point tracking (SMG_039): quantize the death position to a 300-unit grid.
    const int qx = static_cast<int>(floorf(gLastSnap.playerX / 300.0f));
    const int qy = static_cast<int>(floorf(gLastSnap.playerY / 300.0f));
    const int qz = static_cast<int>(floorf(gLastSnap.playerZ / 300.0f));
    char shortStage[24];
    snprintf(shortStage, sizeof shortStage, "%.23s", gLastSnap.stage[0] != '\0' ? gLastSnap.stage : gStage);
    int found = -1;
    for (int i = 0; i < gDeathPointCount; ++i) {
        if (gDeathPoints[i].x == qx && gDeathPoints[i].y == qy && gDeathPoints[i].z == qz &&
            strcmp(gDeathPoints[i].stage, shortStage) == 0) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        if (gDeathPointCount < 32) {
            found = gDeathPointCount++;
        } else {
            // Evict the oldest entry.
            memmove(&gDeathPoints[0], &gDeathPoints[1], sizeof(DeathPoint) * 31);
            found = 31;
        }
        memset(&gDeathPoints[found], 0, sizeof(DeathPoint));
        snprintf(gDeathPoints[found].stage, sizeof gDeathPoints[found].stage, "%s", shortStage);
        gDeathPoints[found].x = qx;
        gDeathPoints[found].y = qy;
        gDeathPoints[found].z = qz;
        gDeathPoints[found].count = 0;
    }
    const int atPoint = ++gDeathPoints[found].count;

    UnlockIf(38, gStats.deathsTotal >= 50);
    UnlockIf(39, atPoint >= 5);
    UnlockIf(40, gStats.abyssDeathsTotal >= 10);
    MarkDirty();
    // A death breaks any "still no-damage" bonus and the air-jump chain.
    gNoSurfaceTime = 0.0;
    gBeeAirTime = 0.0;
    gAirJumpChain = 0;
    gStarNoDeathStreak = 0;
}

}  // namespace

extern "C" {

void port_ach_init(void) {
    EnsureLoaded();
}

void port_ach_tick(const PortAchSnapshot* pSnap, double dt) {
    EnsureLoaded();
    if (pSnap == nullptr) {
        return;
    }
    const PortAchSnapshot& s = *pSnap;
    if (!(dt > 0.0)) dt = 0.0;
    if (dt > 0.25) dt = 0.25;
    gNow += dt;
    gLastSnap = s;

    // Star counts per character (kept as maxima so switching save data never lowers them).
    if (s.currentStars >= 0) {
        if (s.currentIsMario) {
            if (s.currentStars > gStats.starsMario) {
                gStats.starsMario = s.currentStars;
                MarkDirty();
            }
        } else {
            if (s.currentStars > gStats.starsLuigi) {
                gStats.starsLuigi = s.currentStars;
                MarkDirty();
            }
        }
    }
    const int starsMario = gStats.starsMario;
    const int starsLuigi = gStats.starsLuigi;
    const int starsTotal = starsMario + starsLuigi;

    UnlockIf(0, starsTotal >= 1);
    UnlockIf(1, s.astroDome != 0);
    UnlockIf(2, starsMario >= 10);
    UnlockIf(3, starsMario >= 30);
    UnlockIf(4, starsMario >= 60);
    UnlockIf(5, starsMario >= 90);
    UnlockIf(6, s.bowserFinal != 0 && starsMario >= 120);
    UnlockIf(7, s.luigiRescued != 0);
    UnlockIf(8, starsLuigi >= 120);
    UnlockIf(9, starsTotal >= 242);
    UnlockIf(12, s.openedDomes >= 6);
    UnlockIf(13, s.galaxiesVisited >= 20);
    UnlockIf(14, s.galaxiesTotal > 0 && s.galaxiesVisited >= s.galaxiesTotal);
    UnlockIf(24, s.grandStars >= 7);
    UnlockIf(42, s.secretStars >= 1);
    UnlockIf(43, s.secretStars >= 5);
    UnlockIf(47, s.lives >= 99);

    // Boss arena tracking: a rising edge begins a fresh "no damage" fight.
    if (s.bossAlive != 0 && !gBossAlive) {
        gBossDamaged = false;
    }
    gBossAlive = s.bossAlive != 0;

    if (s.inGame && s.playerPresent && s.playerAlive) {
        // Power-up transformations: 1 Invincible, 2 Fire, 3 Ice, 4 Bee, 5 Hopper, 6 Boo.
        const int mode = s.playerMode;
        if (mode >= 1 && mode <= 6) {
            gStats.transformsMask |= 1u << (mode - 1);
            MarkDirty();
            UnlockIf(30, gStats.transformsMask == 0x3Fu);
        }
        // Bee flight without touching the ground (SMG_032).
        if (mode == 4 && !s.onGround) {
            gBeeAirTime += dt;
            UnlockIf(31, gBeeAirTime >= 30.0);
        } else {
            gBeeAirTime = 0.0;
        }
        // Time without touching any surface (SMG_047).
        if (!s.onGround) {
            gNoSurfaceTime += dt;
            UnlockIf(46, gNoSurfaceTime >= 30.0);
        } else {
            gNoSurfaceTime = 0.0;
            gAirJumpChain = 0;
        }
    } else {
        gBeeAirTime = 0.0;
        gNoSurfaceTime = 0.0;
        if (s.onGround || !s.playerAlive) {
            gAirJumpChain = 0;
        }
    }

    // Play time (SMG_042) and the per-galaxy clock (SMG_041).
    if (s.inGame) {
        gStats.timePlayed += dt;
        MarkDirty();
        UnlockIf(41, gStats.timePlayed >= 7200.0);
        if (gGalaxyActive) {
            gGalaxyTime += dt;
        }
    }

    // Achievements driven by the persistent counters (also catch up after loading).
    UnlockIf(10, gStats.coinsTotal >= 1000);
    UnlockIf(11, gStats.coinsTotal >= 5000);
    UnlockIf(15, gStats.lumasTotal >= 10);
    UnlockIf(16, gStats.lumasTotal >= 20);
    UnlockIf(17, gStats.cometsTotal >= 5);
    UnlockIf(18, gStats.cometsTotal >= 15);
    UnlockIf(25, gStats.enemiesTotal >= 100);
    UnlockIf(26, gStats.enemiesTotal >= 1000);
    UnlockIf(28, gStats.starBitsTotal >= 1000);
    UnlockIf(29, gStats.pointerObjects >= 100);
    UnlockIf(32, gStats.booWalls >= 10);
    UnlockIf(33, gStats.hopperBounces >= 50);

    if (gDirty && gNow - gLastSave >= 3.0) {
        SaveNow();
    }
}

void port_ach_on_star_completed(const PortAchStarEvent* pEvent) {
    EnsureLoaded();
    if (pEvent == nullptr) {
        return;
    }
    const PortAchStarEvent& e = *pEvent;

    if (e.isComet) {
        ++gStats.cometsTotal;
        MarkDirty();
        UnlockIf(17, gStats.cometsTotal >= 5);
        UnlockIf(18, gStats.cometsTotal >= 15);
    }
    // SMG_020 / SMG_021: galaxy completed without damage.
    if (!gGalaxyDamaged) {
        Unlock(19);
        ++gNoDamageStreak;
        UnlockIf(20, gNoDamageStreak >= 5);
    } else {
        gNoDamageStreak = 0;
    }
    // SMG_022: 1 health segment left when the star is awarded.
    UnlockIf(21, e.health == 1);
    // SMG_023: 1 life left.
    UnlockIf(22, e.lives == 1);
    // SMG_035: no checkpoint used in this galaxy.
    UnlockIf(34, !gGalaxyCheckpoint);
    // SMG_036: no deaths in this galaxy.
    UnlockIf(35, gGalaxyDeaths == 0);
    // SMG_037: 3 stars in a row without dying.
    if (gDeathsSinceLastStar == 0) {
        ++gStarNoDeathStreak;
        UnlockIf(36, gStarNoDeathStreak >= 3);
    } else {
        gStarNoDeathStreak = 1;
    }
    gDeathsSinceLastStar = 0;
    // SMG_041: galaxy under the configured time.
    if (gGalaxyTime > 1.0) {
        UnlockIf(40, gGalaxyTime <= gSpeedrunSec);
    }
    // SMG_045: completed without using the pointer.
    UnlockIf(44, !gGalaxyPointerUsed);
    // SMG_049: 1 life and no damage.
    UnlockIf(48, e.lives == 1 && !gGalaxyDamaged);
    if (gDirty) {
        SaveNow();
    }
}

void port_ach_on_galaxy_enter(const char* pStageName, int scenarioNo, int isRetry) {
    EnsureLoaded();
    (void)scenarioNo;
    snprintf(gStage, sizeof gStage, "%.63s", pStageName != nullptr ? pStageName : "");
    gGalaxyActive = true;
    gDeathReported = false;
    if (!isRetry) {
        gGalaxyTime = 0.0;
        gGalaxyDamaged = false;
        gGalaxyDeaths = 0;
        gGalaxyCheckpoint = false;
        gGalaxyPointerUsed = false;
        gAirJumpChain = 0;
        gNoSurfaceTime = 0.0;
        gBeeAirTime = 0.0;
    }
}

void port_ach_on_coin_delta(int delta) {
    EnsureLoaded();
    if (delta <= 0) {
        return;
    }
    gStats.coinsTotal += delta;
    MarkDirty();
    UnlockIf(10, gStats.coinsTotal >= 1000);
    UnlockIf(11, gStats.coinsTotal >= 5000);
}

void port_ach_on_starbit(int count) {
    EnsureLoaded();
    if (count <= 0) {
        return;
    }
    gStats.starBitsTotal += count;
    MarkDirty();
    UnlockIf(28, gStats.starBitsTotal >= 1000);

    // Sliding 10-second window (SMG_028).
    gBitWindow[gBitHead].t = gNow;
    gBitWindow[gBitHead].n = count;
    gBitHead = (gBitHead + 1) % 256;
    if (gBitCount < 256) ++gBitCount;
    int sum = 0;
    const double cutoff = gNow - 10.0;
    for (int i = 0; i < gBitCount; ++i) {
        const int idx = (gBitHead - 1 - i + 512) % 256;
        if (gBitWindow[idx].t < cutoff) {
            break;
        }
        sum += gBitWindow[idx].n;
    }
    UnlockIf(27, sum >= 50);
}

void port_ach_on_pointer_pull(void) {
    EnsureLoaded();
    ++gStats.pointerObjects;
    gGalaxyPointerUsed = true;
    MarkDirty();
    UnlockIf(29, gStats.pointerObjects >= 100);
}

void port_ach_on_pointer_shoot(void) {
    EnsureLoaded();
    gGalaxyPointerUsed = true;
}

void port_ach_on_enemy_defeated(void) {
    EnsureLoaded();
    ++gStats.enemiesTotal;
    MarkDirty();
    UnlockIf(25, gStats.enemiesTotal >= 100);
    UnlockIf(26, gStats.enemiesTotal >= 1000);
}

void port_ach_on_boss_defeated(void) {
    EnsureLoaded();
    if (gBossAlive && !gBossDamaged) {
        Unlock(23);
    }
    gBossAlive = false;
    gBossDamaged = false;
}

void port_ach_on_luma_fed(void) {
    EnsureLoaded();
    ++gStats.lumasTotal;
    MarkDirty();
    UnlockIf(15, gStats.lumasTotal >= 10);
    UnlockIf(16, gStats.lumasTotal >= 20);
}

void port_ach_on_checkpoint_used(void) {
    EnsureLoaded();
    gGalaxyCheckpoint = true;
}

void port_ach_on_player_damaged(void) {
    EnsureLoaded();
    gGalaxyDamaged = true;
    gNoDamageStreak = 0;
    if (gBossAlive) {
        gBossDamaged = true;
    }
    // Taking damage also interrupts the "no surface" / bee flight timers.
    gNoSurfaceTime = 0.0;
    gBeeAirTime = 0.0;
}

void port_ach_on_player_death(int cause) {
    EnsureLoaded();
    CountDeath(cause);
}

void port_ach_on_life_lost(void) {
    EnsureLoaded();
    // Fallback for deaths that do not pass through forceGameOver (race misses):
    // report one if the game did not already, then re-arm for the next death.
    if (!gDeathReported) {
        CountDeath(0);
    }
    gDeathReported = false;
}

void port_ach_on_player_mode(int mode) {
    EnsureLoaded();
    if (mode >= 1 && mode <= 6) {
        gStats.transformsMask |= 1u << (mode - 1);
        MarkDirty();
        UnlockIf(30, gStats.transformsMask == 0x3Fu);
    }
}

void port_ach_on_boo_wall(void) {
    EnsureLoaded();
    ++gStats.booWalls;
    MarkDirty();
    UnlockIf(32, gStats.booWalls >= 10);
}

void port_ach_on_hopper_bounce(void) {
    EnsureLoaded();
    ++gStats.hopperBounces;
    MarkDirty();
    UnlockIf(33, gStats.hopperBounces >= 50);
}

void port_ach_on_air_jump(void) {
    EnsureLoaded();
    if (!gLastSnap.inGame) {
        return;
    }
    if (gLastSnap.onGround) {
        gAirJumpChain = 0;
    }
    ++gAirJumpChain;
    UnlockIf(45, gAirJumpChain >= 5);
}

int port_ach_unlocked_count(void) {
    EnsureLoaded();
    return gUnlockedCount;
}

void port_ach_get_info(int index, PortAchInfo* pOut) {
    if (pOut == nullptr) {
        return;
    }
    EnsureLoaded();
    memset(pOut, 0, sizeof *pOut);
    if (index < 0 || index >= PORT_ACH_COUNT) {
        return;
    }
    pOut->id = kAch[index].id;
    pOut->name = kAch[index].name;
    pOut->desc = kAch[index].desc;
    pOut->points = kAch[index].points;
    pOut->hidden = kAch[index].hidden;
    pOut->unlocked = gUnlocked[index] ? 1 : 0;
    pOut->unlockedAt = gUnlocked[index] ? gUnlockedAt[index] : nullptr;
}

int port_ach_pop_toast(void) {
    EnsureLoaded();
    if (gToastCount <= 0) {
        return -1;
    }
    const int idx = gToast[gToastHead];
    gToastHead = (gToastHead + 1) % 32;
    --gToastCount;
    return idx;
}

}  // extern "C"
