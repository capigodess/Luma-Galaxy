#include "Game/Screen/PauseMenu.hpp"
#include "Game/LiveActor/Nerve.hpp"
#include "Game/Screen/ButtonPaneController.hpp"
#include "Game/Screen/LayoutManager.hpp"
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
// The achievements panel (platform/src/port/achievements_ui.cpp): the second extra pause-menu button.
extern "C" void port_ach_ui_open(void);
extern "C" int port_ach_turnSelecting(void);
extern "C" void port_ach_control(int selecting);
extern "C" void port_ach_draw(void);
extern "C" int port_ach_is_open(void);
// The pause menu's two top-left icon buttons (platform/src/port/pause_icons.cpp).
extern "C" int port_pointer_norm(float* x, float* y);
extern "C" int port_pause_icons_hit(float normX, float normY, float screenWidth, float screenHeight);
extern "C" void port_pause_icons_draw(float screenWidth, float screenHeight, int hover, float alpha);
extern "C" void port_pause_icons_play_appear(void);
extern "C" void port_pause_icons_play_disappear(void);
extern "C" void port_pause_icons_update(void);
extern "C" void port_pause_icons_reset(void);
// win_main.cpp / android_touch.cpp: the left mouse button or a screen tap, edge-latched until read.
extern "C" int win_pointer_pressed(void);

namespace {
// True while the Options/Achievements panel is up: the pause menu's own pieces leave the stage instead of blinking out.
bool sButtonsHiddenForOptions = false;
// Which top-left icon the pointer was over last turn, so entering one plays the pause buttons' hover sound once.
int sIconHover = 0;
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
    sButtonsHiddenForOptions = false;
    sOptionsHideT = 0.0f;
    sIconHover = 0;
    port_pause_icons_reset();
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

    if (MR::isOnLuigiHiding()) {
        _38->appear();
    }

#ifdef TARGET_PC
    // The two top-left icons come in with the same stock "ButtonAppear" as the native buttons.
    port_pause_icons_play_appear();
#endif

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
    port_ach_draw();

    // The two icon buttons in the top-left corner stay over the pause menu while it waits for a choice. Their
    // appear/exit animation (the stock ButtonAppear/ButtonEnd) decides whether they are on screen.
    if (isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting))) {
        const float screenWidth = static_cast<float>(MR::getScreenWidth());
        const float screenHeight = static_cast<float>(MR::getScreenHeight());
        float pointerX = 0.0f, pointerY = 0.0f;
        port_pointer_norm(&pointerX, &pointerY);
        const int hover = port_pause_icons_hit(pointerX, pointerY, screenWidth, screenHeight);
        port_pause_icons_draw(screenWidth, screenHeight, hover, 1.0f);
    }
#endif
}

void PauseMenu::kill() {
    LayoutActor::kill();
#ifdef TARGET_PC
    port_vr_pause_menu(0);
    port_zoom_menu(0);
    port_options_control(0);
    port_ach_control(0);
    sButtonsHiddenForOptions = false;
    sOptionsHideT = 0.0f;
    sIconHover = 0;
    port_pause_icons_reset();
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

    mStageTitleOffset.y = 39.0f;
#ifdef TARGET_PC
    // The VR layer shows its settings panel while the buttons take input.
    port_vr_pause_menu(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_zoom_menu(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_options_control(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_ach_control(isNerve(GET_NERVE(PauseMenu, PauseMenuNrvSelecting)));
    port_pause_icons_update();
    // The Options screen takes the pause menu's place. Everything that leaves does so with an animation: the native
    // buttons play their stock "ButtonEnd"; the stage title and the counters fade over the same few frames, so nothing
    // blinks out. Closing plays it backwards (the buttons come back with "ButtonAppear").
    if (port_options_is_open() != 0 || port_ach_is_open() != 0) {
        sIconHover = 0;
        if (!sButtonsHiddenForOptions) {
            sButtonsHiddenForOptions = true;
            sOptionsHideT = 0.0f;
            port_pause_icons_play_disappear();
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
            port_pause_icons_play_appear();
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
    if (port_ach_turnSelecting()) {
        return;
    }

    // The two top-left icon buttons: a click/tap on the icon, or the A button while the pointer is over it.
    {
        const float screenWidth = static_cast<float>(MR::getScreenWidth());
        const float screenHeight = static_cast<float>(MR::getScreenHeight());
        float pointerX = 0.0f, pointerY = 0.0f;
        port_pointer_norm(&pointerX, &pointerY);
        const int hover = port_pause_icons_hit(pointerX, pointerY, screenWidth, screenHeight);
        if (hover != sIconHover) {
            sIconHover = hover;
            if (hover != 0) {
                MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
            }
        }
        const bool clicked = win_pointer_pressed() != 0;
        if (hover != 0 && (clicked || MR::testCorePadTriggerA(0))) {
            MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
            if (hover == 1) {
                port_options_open();
            } else {
                port_ach_ui_open();
            }
            return;
        }
        // The pause menu's own buttons (resume / back to the map / Luigi letter) are native
        // ButtonPaneControllers: a tap or click on their box chooses them just like A, instead
        // of only letting the on-screen B button work.
        if (clicked && hover == 0 && getLayoutManager() != nullptr) {
            const float px = (pointerX + 1.0f) * 0.5f * screenWidth;
            const float py = (pointerY + 1.0f) * 0.5f * screenHeight;
            const TVec2f pos(px, py);
            auto ready = [](const ButtonPaneController* c) {
                return c != nullptr && !c->isHidden() && !c->isAppearing() && !c->isDisappearing() &&
                       (c->isWait() || c->isPointing());
            };
            ButtonPaneController* picked = nullptr;
            if (ready(_20) && getLayoutManager()->isPointing("BoxButton1", pos)) {
                picked = _20;
            } else if (ready(_24) && getLayoutManager()->isPointing("BoxButton2", pos)) {
                picked = _24;
            } else if (ready(_38) && getLayoutManager()->isPointing("BoxButton3", pos)) {
                picked = _38;
            }
            if (picked != nullptr) {
                picked->decide();
                MR::startSystemSE("SE_SY_SELECT_PAUSE_ITEM", -1, -1);
                setNerve(GET_NERVE(PauseMenu, PauseMenuNrvDecided));
                return;
            }
        }
    }
#endif
    bool isPointingTrigger = _20->isPointingTrigger() || (_24 != nullptr && _24->isPointingTrigger()) ||
                             (!(_38 == nullptr || _38->isHidden()) && _38->isPointingTrigger());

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
    }

    if (isPaneAnimStoppedWithoutButton() && _20->isHidden() && (_24 == nullptr || _24->isHidden())) {
        bool b = _38 == nullptr || _38->isHidden();

        if (b) {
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
