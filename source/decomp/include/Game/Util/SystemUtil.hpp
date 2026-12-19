#pragma once

#include <revolution/types.h>

// NameObj must be complete here: a pointer-to-member-function of an
// incomplete class uses a different (larger) representation in the MSVC
// ABI than the one produced where NameObj is complete, which corrupts the
// argument on a cross-translation-unit call.
#include "Game/NameObj/NameObj.hpp"

class GameSystemObjHolder;
class JMapIdInfo;
class ParticleResourceHolder;

namespace MR {
    class FunctorBase;
};

namespace nw4r {
    namespace ut {
        class Font;
    };
};  // namespace nw4r

namespace MR {
    GameSystemObjHolder* getGameSystemObjHolder();
    nw4r::ut::Font* getFontOnCurrentLanguage();
    nw4r::ut::Font* getPictureFontNW4R();
    nw4r::ut::Font* getMenuFontNW4R();
    nw4r::ut::Font* getNumberFontNW4R();
    nw4r::ut::Font* getCinemaFontNW4R();
    ParticleResourceHolder* getParticleResourceHolder();
    void requestChangeArchivePlayer(bool);
    void waitEndChangeArchivePlayer();
    void callMethodAllSceneNameObj(void (NameObj::*)());
    void suspendAllSceneNameObj();
    void resumeAllSceneNameObj();
    void syncWithFlagsAllSceneNameObj();
    void setRandomSeedFromStageName();
    void clearFileLoaderRequestFileInfo(bool);
    void startFunctionAsyncExecute(const MR::FunctorBase&, int, const char*);
    bool startFunctionAsyncExecuteOnMainThread(const MR::FunctorBase&, const char*);
    void waitForEndFunctionAsyncExecute(const char*);
    bool isEndFunctionAsyncExecute(const char*);
    bool tryEndFunctionAsyncExecute(const char*);
    void suspendAsyncExecuteThread(const char*);
    void resumeAsyncExecuteThread(const char*);
    bool isSuspendedAsyncExecuteThread(const char*);
    bool isScreen16Per9();
    void initSceneMessage();
    void destroySceneMessage();
    void resetSystemAndGameStatus();
    void stopAllSound(u32);
    void setLayoutDefaultAllocator();
    bool isDisplayEncouragePal60Window();
    JMapIdInfo* getPlayerRestartIdInfo();
    void setPlayerRestartIdInfo(const JMapIdInfo&);
};  // namespace MR
