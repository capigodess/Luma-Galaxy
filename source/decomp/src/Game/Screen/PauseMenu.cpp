#include "Game/Screen/PauseMenu.hpp"
#include "Game/LiveActor/Nerve.hpp"
#include "Game/Screen/ButtonPaneController.hpp"
#include "Game/Screen/LuigiLetter.hpp"
#include "Game/Screen/SysInfoWindow.hpp"
#include "Game/System/GalaxyStatusAccessor.hpp"
#include "Game/System/GameSequenceFunction.hpp"
#include "Game/Util/EventUtil.hpp"
#include "Game/Util/DrawUtil.hpp"
#include "Game/Util/GamePadUtil.hpp"
#include "Game/Util/LayoutUtil.hpp"
#include "Game/Util/MessageUtil.hpp"
#include "Game/Util/ObjUtil.hpp"
#include "Game/Util/SceneUtil.hpp"
#include "Game/Util/ScreenUtil.hpp"
#include "Game/Util/SequenceUtil.hpp"
#include "Game/Util/SoundUtil.hpp"

#include <cstring>

#include <nw4r/lyt/pane.h>

namespace {
    const s32 cBackSequenceFadeFrame = 90;

    bool isInvalidBackAstroDome() {
        return !MR::isOnGameEventFlagUseAstroDome() || (MR::isStageAstroLocation() && !MR::isEqualStageName("HeavensDoorGalaxy"));
    }

    bool isStageHideScenarioTitle() {
        return MR::isStageBeginPrologueEvent() || MR::isStageAstroLocation();
    }
}  // namespace

#ifdef TARGET_PC
// The settings of the handheld ports (camera zoom: L / R, rear touch aiming: Triangle), shown under the pause menu's buttons while
// the menu waits for a choice. platform/src/port/settings_panel.cpp draws the panel, in the game's fonts, and decides when it shows
// (port_zoom_menu_active: platform/src/port/perf.cpp keeps the values, vita/runtime/input.cpp reads the buttons), so it can change
// without a rebuild of the game. flags: 1 = the Luigi letter button is on screen (bottom middle).
extern "C" void port_zoom_menu(int selecting);
extern "C" void port_settings_panel_draw(int flags);
// The desktop's Options screen (platform/src/port/options_menu.cpp): the overlay and its open state.
extern "C" int port_options_turnSelecting(void);
extern "C" void port_options_control(int selecting);
extern "C" void port_options_draw(void);
extern "C" void port_options_open(void);
extern "C" int port_options_is_open(void);

namespace {
// The pause menu's buttons, shared by the game's two and the port's third: a little smaller than the layout's 1:1 size, and
// moved so the three of them sit centred on screen. Scaling "BackButton" scales the buttons, their art and their text; the
// button animations only touch NBackUp/NBackDown below it, so this survives them.
const f32 cPauseButtonScale = 0.86f;
const f32 cPauseButtonOffsetX = -16.0f;                             // layout units; the group sits a little right of centre
const f32 cPauseButtonOffsetY = 43.0f;                              // layout units, up (the layout's y grows upwards)
const f32 cPauseButtonSpacing = 97.0f * cPauseButtonScale;          // between two buttons once scaled

void fitPauseButtons(LayoutActor* pActor) {
    nw4r::lyt::Pane* pPane = MR::getPane(pActor, "BackButton");
    if (pPane == nullptr) {
        return;
    }
    pPane->mScale.x *= cPauseButtonScale;
    pPane->mScale.y *= cPauseButtonScale;
    pPane->mTranslate.x += cPauseButtonOffsetX;
    pPane->mTranslate.y += cPauseButtonOffsetY;
}

// The pause menu's third button, "Opciones": the game has only two (Back and Quit), so this is a second instance of the
// PauseMenu layout with everything but the Back button hidden. It is the same panes, materials and button animations as the
// two native buttons (no new art), moved under them with a follow offset, and it uses a ButtonPaneController for the stock
// pointer hover and decide animations.
class PauseMenuOptionsButton : public LayoutActor {
public:
    PauseMenuOptionsButton()
        : LayoutActor("PauseMenuOptionsButton", true), mCtrl(nullptr), mOffset(0.0f, cPauseButtonSpacing), mResetPending(false),
          mHiddenForOptions(false) {
    }

    void initButton() {
        initLayoutManager("PauseMenu", 1);
        fitPauseButtons(this);

        // Keep only the BackButton subtree (it holds both native buttons and their shine).
        nw4r::lyt::Pane* pRoot = MR::getRootPane(this);
        if (pRoot != nullptr) {
            nw4r::lyt::PaneList& rChildren = pRoot->GetChildList();
            for (nw4r::lyt::PaneList::Iterator it = rChildren.GetBeginIter(); it != rChildren.GetEndIter(); ++it) {
                if (std::strcmp(it->mName, "BackButton") != 0) {
                    it->SetVisible(false);
                }
            }
        }

        // Of the two buttons, only the lower one ("Quit") becomes "Opciones"; its shine follows it.
        MR::hidePaneRecursive(this, "NBackUp");
        MR::hidePaneRecursive(this, "ButtonShine1");
        MR::setTextBoxMessageRecursive(this, "NBackDown", L"Opciones");

        // Below the two native buttons (the layout is 608x456: 77 units is about one button's spacing on screen).
        MR::createAndAddPaneCtrl(this, "BackButton", 1);
        MR::setFollowPos(&mOffset, this, "BackButton");
        MR::setFollowTypeAdd(this, "BackButton");

        MR::connectToSceneLayoutOnPause(this);

        mCtrl = new ButtonPaneController(this, "NBackDown", "BoxButton2", 0, true);
        // The native buttons stay put after being chosen (the menu handles the action), so the third does the same.
        mCtrl->_22 = false;
    }

    void appear() {
        LayoutActor::appear();
        if (mCtrl != nullptr) {
            mCtrl->appear();
        }
        mResetPending = false;
    }

    void kill() {
        if (mCtrl != nullptr) {
            mCtrl->forceToHide();
        }
        MR::hidePane(this, "NBackDown");
        MR::hidePane(this, "ButtonShine2");
        LayoutActor::kill();
    }

    // The pause menu plays the stock "ButtonEnd" on its own two buttons when it closes (Back or Quit); the third button
    // runs the same animation so it leaves with them instead of staying on screen until the menu is killed.
    void disappear() {
        if (mCtrl != nullptr) {
            mCtrl->disappear();
        }
    }

    bool isHidden() const {
        return mCtrl == nullptr || mCtrl->isHidden();
    }

    // Called once a frame from PauseMenu::control, beside the two native controllers: updating it from here (and not from the
    // actor's own control()) keeps the stock hover/decide animation at exactly one step a frame.
    void updateButton() {
        if (mCtrl != nullptr) {
            mCtrl->update();
        }

        // The options panel covers the screen while it is open; the button leaves with the stock "ButtonEnd" (like the
        // pause menu's other two) and comes back with "ButtonAppear" once the panel closes.
        if (port_options_is_open() != 0) {
            if (!mHiddenForOptions) {
                mHiddenForOptions = true;
                mResetPending = false;
                if (mCtrl != nullptr) {
                    mCtrl->disappear();
                }
            }
            return;
        }
        if (mHiddenForOptions) {
            mHiddenForOptions = false;
            if (mCtrl != nullptr) {
                mCtrl->appear();
            }
        }
        if (mResetPending) {
            mCtrl->forceToWait();
            mResetPending = false;
        }
    }

    bool isPointingTrigger() const {
        return mCtrl != nullptr && mCtrl->isPointingTrigger();
    }

    bool trySelect() {
        if (mCtrl == nullptr || !mCtrl->trySelect()) {
            return false;
        }
        mResetPending = true;
        return true;
    }

private:
    ButtonPaneController* mCtrl;
    TVec2f mOffset;
    bool mResetPending;
    bool mHiddenForOptions;
};

PauseMenuOptionsButton* sOptionsButton = nullptr;
// True while the Options screen is up: the pause menu's own pieces leave the stage instead of blinking out.
bool sButtonsHiddenForOptions = false;
// 0 while the pause menu is fully shown, 1 when it has made room for the Options screen. The buttons use their own stock
// "ButtonEnd"; the stage title and the counters have no "End" data in this layout, so their pane alpha follows this value.
f32 sOptionsHideT = 0.0f;

// Fades a pane and everything under it. These groups keep their own pane controllers (the counters' numbers, the star
// icons), so the fade has to reach the children explicitly instead of relying on the layout's influenced alpha.
void setPaneAlphaRecursive(nw4r::lyt::Pane* pPane, f32 alpha) {
    if (pPane == nullptr) {
        return;
    }

    pPane->mAlpha = static_cast< u8 >(alpha * 255.0f);

    nw4r::lyt::PaneList& rChildren = pPane->GetChildList();
    for (nw4r::lyt::PaneList::Iterator it = rChildren.GetBeginIter(); it != rChildren.GetEndIter(); ++it) {
        setPaneAlphaRecursive(&*it, alpha);
    }
}

// The pause menu's HUD and titles that have to leave while the Options screen is up.
void setHudAlpha(LayoutActor* pActor, f32 alpha) {
    static const char* const sPaneNames[] = {"ShaStageTitle", "TxtStageTitle", "ScenarioTitle", "Counter", "Stars"};

    for (u32 i = 0; i < ARRAY_SIZEU(sPaneNames); i++) {
        setPaneAlphaRecursive(MR::getPane(pActor, sPaneNames[i]), alpha);
    }
}
}  // namespace
#endif

namespace NrvPauseMenu {
    NEW_NERVE(PauseMenuNrvSelecting, PauseMenu, Selecting);
    NEW_NERVE(PauseMenuNrvDecided, PauseMenu, Decided);
    NEW_NERVE(PauseMenuNrvDisappear, PauseMenu, Disappear);
    NEW_NERVE(PauseMenuNrvConfirm, PauseMenu, Confirm);
    NEW_NERVE(PauseMenuNrvGameDataSave, PauseMenu, GameDataSave);
    NEW_NERVE(PauseMenuNrvLuigiLetter, PauseMenu, LuigiLetter);
}  // namespace NrvPauseMenu

PauseMenu::PauseMenu()
    : LayoutActor("\x83\x7c\x81\x5b\x83\x59\x83\x81\x83\x6a\x83\x85\x81\x5b", true), _20(), _24(), _28(0.0f, 50.0f), _30(), mLuigiLetter(), _38(), mStageTitleOffset(0.0f, 39.0f),
      mCoinNumPos(0.0f, 0.0f), mStarPieceNumPos(0.0f, 0.0f), _54(true) {
}

void PauseMenu::init(const JMapInfoIter& rIter) {
    initLayoutManager("PauseMenu", 1);
#ifdef TARGET_PC
    fitPauseButtons(this);
    sButtonsHiddenForOptions = false;
    sOptionsHideT = 0.0f;
#endif
    MR::createAndAddPaneCtrl(this, "BG", 1);
    MR::createAndAddPaneCtrl(this, "PicStagebase", 1);
    MR::createAndAddPaneCtrl(this, "PicStagebase1", 1);
    MR::createAndAddPaneCtrl(this, "Counter", 1);
    MR::createAndAddPaneCtrl(this, "Stars", 2);
    MR::createAndAddPaneCtrl(this, "Coin", 1);
    MR::createAndAddPaneCtrl(this, "Piece", 1);
    MR::setFollowPos(&mCoinNumPos, this, "Coin");
    MR::setFollowTypeReplace(this, "Coin");
    MR::setFollowPos(&mStarPieceNumPos, this, "Piece");
    MR::setFollowTypeReplace(this, "Piece");

    if (::isStageHideScenarioTitle()) {
        const char* pPaneName = "ShaStageTitle";

        MR::createAndAddPaneCtrl(this, pPaneName, 1);
        MR::setFollowPos(&mStageTitleOffset, this, pPaneName);
        MR::setFollowTypeAdd(this, pPaneName);
    }

    MR::connectToSceneLayoutOnPause(this);

    _20 = new ButtonPaneController(this, "NBackUp", "BoxButton1", 0, true);
    _20->_22 = false;

    _24 = new ButtonPaneController(this, "NBackDown", "BoxButton2", 0, true);
    _24->_22 = false;

    MR::setTextBoxGameMessageRecursive(this, "NBackDown", ::isInvalidBackAstroDome() ? "PauseMenu_ButtonEndGame" : "PauseMenu_ButtonBackAstroDome");

    if (MR::isEqualStageName("AstroDome")) {
        MR::setTextBoxMessageRecursive(this, "ShaStageTitle", MR::getCurrentScenarioNameOnCurrentLanguage());
    } else {
        MR::setTextBoxMessageRecursive(this, "ShaStageTitle", MR::getCurrentGalaxyNameOnCurrentLanguage());
    }

    if (::isStageHideScenarioTitle()) {
        MR::hidePaneRecursive(this, "ScenarioTitle");
    } else {
        MR::setTextBoxMessageRecursive(this, "ScenarioTitle", MR::getCurrentScenarioNameOnCurrentLanguage());
    }

    updateStarPane();

    _30 = MR::createSysInfoWindow();

    MR::connectToSceneLayoutOnPause(_30);

    if (MR::getLuigiLetterGalaxyName()) {
        mLuigiLetter = MR::createLuigiLetterForMenu();
        mLuigiLetter->initWithoutIter();

        _38 = new ButtonPaneController(this, "LetterButton", "BoxButton3", 0, true);
        _38->_22 = false;
    } else {
        MR::hidePaneRecursive(this, "LetterButton");
    }

#ifdef TARGET_PC
    sOptionsButton = new PauseMenuOptionsButton();
    sOptionsButton->initButton();
#endif

    initNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting));
}

void PauseMenu::appear() {
    s32 coinNum = MR::getCoinNum();
    s32 starPieceNum = MR::getStarPieceNum();

    _54 = MR::isActiveDefaultGameLayout();

    if (_54) {
        MR::deactivateDefaultGameLayout();
    }

    MR::setTextBoxNumberRecursive(this, "ShaStarNum", MR::getPowerStarNum());
    MR::setTextBoxNumberRecursive(this, "ShaMarioNum", MR::getPlayerLeft());
    MR::setTextBoxNumberRecursive(this, "ShaCoinNum", coinNum);
    MR::setTextBoxNumberRecursive(this, "ShaPieceNum", starPieceNum);
    MR::setTextBoxGameMessageRecursive(this, "ShaMario", "PlayerLeft");

    wchar_t starPieceMessage[3];

    starPieceMessage[0] = MR::isStageAstroLocation() ? 0x57 : 0x3B;
    starPieceMessage[1] = 0x40;
    starPieceMessage[2] = '\0';

    MR::setTextBoxMessageRecursive(this, "ShaPiece", starPieceMessage);
    startPaneAnimWithoutButton("Appear");
    _20->appear();

    if (_24 != nullptr) {
        _24->appear();
    }

#ifdef TARGET_PC
    if (sOptionsButton != nullptr) {
        sOptionsButton->appear();
    }
#endif

    if (MR::isOnLuigiHiding()) {
        _38->appear();
    }

    setNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting));
    LayoutActor::appear();

    const char* pCoinPanePos = "CPosition1";
    const char* pPiecePanePos = "PPosition1";

    if (coinNum >= 100) {
        pCoinPanePos = "CPosition3";
    } else if (coinNum >= 10) {
        pCoinPanePos = "CPosition2";
    }

    if (starPieceNum >= 1000) {
        pPiecePanePos = "PPosition4";
    } else if (starPieceNum >= 100) {
        pPiecePanePos = "PPosition3";
    } else if (starPieceNum >= 10) {
        pPiecePanePos = "PPosition2";
    }

    MR::copyPaneTrans(&mCoinNumPos, this, pCoinPanePos);
    MR::copyPaneTrans(&mStarPieceNumPos, this, pPiecePanePos);
}

void PauseMenu::draw() const {
    LayoutActor::draw();

    if (mLuigiLetter != nullptr) {
        mLuigiLetter->draw();
    }
#ifdef TARGET_PC
    port_settings_panel_draw(_38 != nullptr && !_38->isHidden() ? 1 : 0);
    port_options_draw();
#endif
}

void PauseMenu::kill() {
#ifdef TARGET_PC
    if (sOptionsButton != nullptr) {
        sOptionsButton->kill();
    }
#endif
    LayoutActor::kill();
#ifdef TARGET_PC
    port_vr_pause_menu(0);
    port_zoom_menu(0);
    port_options_control(0);
    sButtonsHiddenForOptions = false;
    sOptionsHideT = 0.0f;
#endif

    if (_54) {
        MR::activateDefaultGameLayout();
    }
}

void PauseMenu::control() {
    _20->update();

    if (_24 != nullptr) {
        _24->update();
    } else {
        _28.x = 0.0f;
        _28.y = 50.0f;
    }

    if (_38 != nullptr) {
        _38->update();
    }

#ifdef TARGET_PC
    if (sOptionsButton != nullptr) {
        sOptionsButton->updateButton();
    }
#endif

    mStageTitleOffset.y = 39.0f;
#ifdef TARGET_PC
    // The VR layer shows its settings panel while the buttons take input.
    port_vr_pause_menu(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_zoom_menu(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_options_control(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    // The Options screen takes the pause menu's place. Everything that leaves does so with an animation: the two native
    // buttons and "Opciones" play their stock "ButtonEnd"; the stage title and the counters fade over the same few frames,
    // so nothing blinks out. Closing plays it backwards (the buttons come back with "ButtonAppear").
    if (port_options_is_open() != 0) {
        if (!sButtonsHiddenForOptions) {
            sButtonsHiddenForOptions = true;
            sOptionsHideT = 0.0f;
            _20->disappear();

            if (_24 != nullptr) {
                _24->disappear();
            }

            if (_38 != nullptr && !_38->isHidden()) {
                _38->disappear();
            }
        }

        if (sOptionsHideT < 1.0f) {
            sOptionsHideT += 0.085f;

            if (sOptionsHideT > 1.0f) {
                sOptionsHideT = 1.0f;
            }
        }

        setHudAlpha(this, 1.0f - sOptionsHideT);
    } else {
        // Back in the pause menu: the buttons come back at once with their stock "ButtonAppear", the HUD fades back in.
        if (sButtonsHiddenForOptions) {
            sButtonsHiddenForOptions = false;
            _20->appear();

            if (_24 != nullptr) {
                _24->appear();
            }

            if (_38 != nullptr && MR::isOnLuigiHiding()) {
                _38->appear();
            }
        }

        if (sOptionsHideT > 0.0f) {
            sOptionsHideT -= 0.16f;

            if (sOptionsHideT < 0.0f) {
                sOptionsHideT = 0.0f;
            }

            setHudAlpha(this, 1.0f - sOptionsHideT);
        }
    }
#endif
}

void PauseMenu::updateStarPane() {
    GalaxyStatusAccessor accessor = MR::makeCurrentGalaxyStatusAccessor();
    const char* starPaneNames[7] = {"ShaStarA", "ShaStarB", "ShaStarC", "ShaStarD", "ShaStarE", "ShaStarF", "ShaStarG"};
    const char* starPicPaneNames[7] = {"PicStarA", "PicStarB", "PicStarC", "PicStarD", "PicStarE", "PicStarF", "PicStarG"};

    for (s32 i = 0; i < ARRAY_SIZEU(starPaneNames); i++) {
        MR::hidePaneRecursive(this, starPaneNames[i]);
    }

    if (::isStageHideScenarioTitle()) {
        return;
    }

    s32 extraStarCount = 0;
    bool isInvalidAstroDome = !MR::isOnGameEventFlagUseAstroDome();

    for (s32 i = 0; i < ARRAY_SIZEU(starPaneNames); i++) {
        if (i < accessor.getPowerStarNum()) {
            if (MR::hasPowerStarInCurrentStage(i + 1)) {
                if (i < accessor.getNormalScenarioNum()) {
                    MR::showPaneRecursive(this, starPaneNames[i]);
                } else {
                    MR::showPaneRecursive(this, starPaneNames[accessor.getNormalScenarioNum() + extraStarCount]);
                    extraStarCount++;
                }
            } else if (i < accessor.getNormalScenarioNum()) {
                MR::showPaneRecursive(this, starPaneNames[i]);
                MR::hidePaneRecursive(this, starPicPaneNames[i]);
            }
        }

        if (isInvalidAstroDome) {
            break;
        }
    }

    MR::startPaneAnim(this, "Stars", "Star", 1);

    f32 frame = isInvalidAstroDome ? 0.0f : accessor.getNormalScenarioNum() + extraStarCount - 1;
    MR::setPaneAnimFrameAndStop(this, "Stars", frame, 1);
}

void PauseMenu::startPaneAnimWithoutButton(const char* pAnimName) {
    MR::startPaneAnim(this, "BG", pAnimName, 0);
    MR::startPaneAnim(this, "PicStagebase", pAnimName, 0);
    MR::startPaneAnim(this, "PicStagebase1", pAnimName, 0);
    MR::startPaneAnim(this, "Stars", pAnimName, 0);
    MR::startPaneAnim(this, "Counter", pAnimName, 0);
}

bool PauseMenu::isPaneAnimStoppedWithoutButton() const {
    return MR::isPaneAnimStopped(this, "BG", 0) && MR::isPaneAnimStopped(this, "PicStagebase", 0) &&
           MR::isPaneAnimStopped(this, "PicStagebase1", 0) && MR::isPaneAnimStopped(this, "Stars", 0) && MR::isPaneAnimStopped(this, "Counter", 0);
}

void PauseMenu::forceToWaitAllButton() {
    _20->forceToWait();

    if (_24 != nullptr) {
        _24->forceToWait();
    }

    bool b = _38 == nullptr || _38->isHidden();

    if (!b) {
        _38->forceToWait();
    }
}

void PauseMenu::exeSelecting() {
#ifdef TARGET_PC
    // The Options panel, opened from the native "Opciones" button (or C): while it is up it owns the input.
    if (port_options_turnSelecting()) {
        return;
    }
    if (sOptionsButton != nullptr && sOptionsButton->trySelect()) {
        MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
        port_options_open();
        return;
    }
#endif
    bool isPointingTrigger = _20->isPointingTrigger() || (_24 != nullptr && _24->isPointingTrigger()) ||
                             (!(_38 == nullptr || _38->isHidden()) && _38->isPointingTrigger()) ||
                             (sOptionsButton != nullptr && sOptionsButton->isPointingTrigger());

    if (isPointingTrigger) {
        MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
    }

    bool isLetterHidden;

    if (_20->trySelect() || (_24 != nullptr && _24->trySelect()) || (!(isLetterHidden = (_38 == nullptr || _38->isHidden())) && _38->trySelect())) {
        setNerve(GET_NERVE(PauseMenu, PauseMenuNrvDecided));
        return;
    }

    bool isAnimStopped = isPaneAnimStoppedWithoutButton() && !_20->isAppearing() && (_24 == nullptr || !_24->isAppearing()) &&
                         ((_38 == nullptr || _38->isHidden()) || !_38->isAppearing());

    if (isAnimStopped && (MR::testCorePadTriggerPlus(0) || MR::testCorePadTriggerMinus(0))) {
        MR::startSystemSE("SE_SY_PAUSE_OFF", -1, -1);
        MR::startCSSound("CS_CLICK_CLOSE", nullptr, 0);
        setNerve(GET_NERVE(PauseMenu, PauseMenuNrvDisappear));
    }
}

void PauseMenu::exeDecided() {
    if (_20->mIsSelected) {
        if (_20->isTimingForSelectedSe()) {
            MR::startSystemSE("SE_SY_PAUSE_OFF", -1, -1);
            MR::startCSSound("CS_CLICK_CLOSE", nullptr, 0);
        }

        if (_20->isDecidedWait()) {
            setNerve(GET_NERVE(PauseMenu, PauseMenuNrvDisappear));
        }
    } else if (_24 != nullptr && _24->mIsSelected) {
        if (_24->isTimingForSelectedSe()) {
            MR::startSystemSE("SE_SY_PAUSE_OFF", -1, -1);
            MR::startCSSound("CS_CLICK_CLOSE", nullptr, 0);
        }

        if (_24->isDecidedWait()) {
            if (::isInvalidBackAstroDome()) {
                setNerve(GET_NERVE(PauseMenu, PauseMenuNrvGameDataSave));
            } else {
                setNerve(GET_NERVE(PauseMenu, PauseMenuNrvConfirm));
            }
        }
    } else {
        bool isLetterHidden = _38 == nullptr || _38->isHidden();

        if (!isLetterHidden && _38->mIsSelected) {
            if (_38->isTimingForSelectedSe()) {
                MR::startSystemSE("SE_SY_FILE_SEL_UPPER_DECIDE", -1, -1);
                MR::startCSSound("CS_CLICK_CLOSE", nullptr, 0);
            }

            if (_38->isDecidedWait()) {
                setNerve(GET_NERVE(PauseMenu, PauseMenuNrvLuigiLetter));
            }
        }
    }
}

void PauseMenu::exeDisappear() {
    if (MR::isFirstStep(this)) {
        startPaneAnimWithoutButton("End");
        _20->disappear();

        if (_24 != nullptr) {
            _24->disappear();
        }

        bool b = _38 == nullptr || _38->isHidden();

        if (!b) {
            _38->disappear();
        }

#ifdef TARGET_PC
        if (sOptionsButton != nullptr) {
            sOptionsButton->disappear();
        }
#endif
    }

    if (isPaneAnimStoppedWithoutButton() && _20->isHidden() && (_24 == nullptr || _24->isHidden())) {
        bool b = _38 == nullptr || _38->isHidden();

        if (b) {
#ifdef TARGET_PC
            // Wait for "Opciones" too: it runs the same "ButtonEnd" as the other two.
            if (sOptionsButton != nullptr && !sOptionsButton->isHidden()) {
                return;
            }
#endif
            kill();
        }
    }
}

void PauseMenu::exeConfirm() {
    if (MR::isFirstStep(this)) {
        const char* pMessageId = ::isInvalidBackAstroDome() ? "PauseMenu_ConfirmEndGame" : "PauseMenu_ConfirmBackAstroDome";

        _30->appear(pMessageId, SysInfoWindow::Type_YesNo, SysInfoWindow::TextPos_Center, SysInfoWindow::MessageType_System);
    }

    if (MR::isDead(_30)) {
        if (_30->isSelectedYes()) {
            MR::closeSystemWipeFadeWithCaptureScreen(::cBackSequenceFadeFrame);

            if (::isInvalidBackAstroDome()) {
                MR::requestChangeSceneTitle();
            } else {
                MR::requestChangeStageGoBackAstroDome();
            }
        } else {
            forceToWaitAllButton();
            setNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting));
        }
    }
}

void PauseMenu::exeGameDataSave() {
    if (MR::isFirstStep(this)) {
        GameSequenceFunction::startGameDataSaveSequence(false, true);
    }

    if (GameSequenceFunction::isActiveSaveDataHandleSequence()) {
        return;
    }

    if (GameSequenceFunction::isSuccessSaveDataHandleSequence()) {
        setNerve(GET_NERVE(PauseMenu, PauseMenuNrvConfirm));
    } else {
        forceToWaitAllButton();
        setNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting));
    }
}

void PauseMenu::exeLuigiLetter() {
    if (MR::isFirstStep(this)) {
        mLuigiLetter->appear();
    }

    if (MR::isDead(mLuigiLetter)) {
        forceToWaitAllButton();
        setNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting));
    }
}
