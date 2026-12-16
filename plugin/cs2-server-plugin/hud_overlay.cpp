#include "hud_overlay.h"

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#endif

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

#include "buttons_overlay.h"
#include "hud_panel.h"
#include "hud_review.h"
#include "hud_settings.h"
#include "hud_state.h"
#include "imgui.h"
#include "log.h"
#include "maths.h"
#include "overlay.h"
#include "playback_overlay.h"
#include "playback_overlay_state.h"
#include "plugin.h"

namespace {

struct Panel {
    std::atomic<float> left{0.f};
    std::atomic<float> top{0.f};
    std::atomic<float> width{0.f};
    std::atomic<float> height{0.f};
    std::atomic<float> fractionX{0.f};
    std::atomic<float> fractionY{0.f};
    std::atomic<bool> isPlaced{false};
    std::atomic<bool> isDragging{false};
    float grabX = 0.f;
    float grabY = 0.f;
    bool hasMoved = false;

    bool Contains(float x, float y) const {
        float l = left;
        float t = top;
        float w = width;
        return w > 0.f && x >= l && x <= l + w && y >= t && y <= t + height;
    }

    void Publish(ImVec2 position, ImVec2 size) {
        left = position.x;
        top = position.y;
        width = size.x;
        height = size.y;
    }

    void Grab(float x, float y) {
        isDragging = true;
        hasMoved = false;
        grabX = x - left;
        grabY = y - top;
    }

    void Place(float x, float y) {
        if (x < 0.f || y < 0.f) {
            isPlaced = false;
            return;
        }
        fractionX = ClampToRange(x, 0.f, 1.f);
        fractionY = ClampToRange(y, 0.f, 1.f);
        isPlaced = true;
    }

    bool GetPlace(float* x, float* y) const {
        if (!isPlaced) {
            return false;
        }
        *x = fractionX;
        *y = fractionY;
        return true;
    }
};

}  // namespace

static Panel mainPanel;
static Panel keysPanel;
static Panel buttonsPanel;
static Panel controlPanel;
static std::atomic<float> displayWidth{0.f};
static std::atomic<float> displayHeight{0.f};

static bool DragTo(Panel& panel, float x, float y, float bodyTop, float* fractionX, float* fractionY) {
    float w = displayWidth;
    float h = displayHeight;
    if (w <= 0.f || h <= 0.f) {
        return false;
    }
    float panelWidth = panel.width;
    float panelHeight = panel.height;
    x = ClampToRange(x - panel.grabX, 0.f, w - panelWidth);
    y = ClampToRange(y - panel.grabY, 0.f, h - panelHeight);
    HudPlaceOf({x, y + bodyTop, x + panelWidth, y + panelHeight}, w, h, fractionX, fractionY);
    panel.hasMoved = true;
    return true;
}

static std::mutex layoutMutex;
// On the heap: a static one can land in read-only memory (finding 12).
static HudPanelLayout& mainLayout = *new HudPanelLayout();
static HudButtonsPanelLayout& buttonsLayout = *new HudButtonsPanelLayout();
static HudControlPanelLayout& controlLayout = *new HudControlPanelLayout();
static std::atomic<HudControl> activeControl{HudControl::None};
static std::atomic<int> activeMarkerTick{-1};
static std::atomic<bool> isMenuOpen{false};
static float resizeGrabOffset = 0.f;
static float resizeRight = 0.f;
static float markerPressX = 0.f;
static float markerPressY = 0.f;
static std::atomic<float> graphZoom{1.f};
// The panels' places as last laid out, drawn or not. Used by the drawing thread only.
static HudRect mainPlace;
static HudRect buttonsPlace;
static float placeScale = 1.f;
static bool isCursorNear = false;
static bool wereControlsShown = false;

static HudRect RectOf(ImVec2 position, ImVec2 size) {
    return {position.x, position.y, position.x + size.x, position.y + size.y};
}

void HudSetKeysPanelRightMiddle(float fractionX, float fractionY) { keysPanel.Place(fractionX, fractionY); }

bool HudGetKeysPanelRightMiddle(float* fractionX, float* fractionY) { return keysPanel.GetPlace(fractionX, fractionY); }

void HudSetButtonsPanelRightMiddle(float fractionX, float fractionY) { buttonsPanel.Place(fractionX, fractionY); }

bool HudGetButtonsPanelRightMiddle(float* fractionX, float* fractionY) {
    return buttonsPanel.GetPlace(fractionX, fractionY);
}

void HudSetControlPanelRightMiddle(float fractionX, float fractionY) { controlPanel.Place(fractionX, fractionY); }

bool HudGetControlPanelRightMiddle(float* fractionX, float* fractionY) {
    return controlPanel.GetPlace(fractionX, fractionY);
}

static HudControl MainControlAt(float x, float y) {
    std::lock_guard<std::mutex> lock(layoutMutex);
    if (mainLayout.size.x <= 0.f || mainLayout.scale <= 0.f) {
        return HudControl::None;
    }
    return HudControlAt(mainLayout.geometry, (x - mainLayout.position.x) / mainLayout.scale,
                        (y - mainLayout.position.y) / mainLayout.scale);
}

static int MarkerTickAt(float x, float y) {
    std::lock_guard<std::mutex> lock(layoutMutex);
    if (mainLayout.size.x <= 0.f || mainLayout.scale <= 0.f) {
        return -1;
    }
    int i = HudMarkerAt(mainLayout.markers, mainLayout.markerCount, (x - mainLayout.position.x) / mainLayout.scale,
                        (y - mainLayout.position.y) / mainLayout.scale);
    return i >= 0 ? mainLayout.markers[i].tick : -1;
}

static bool IsInsideOpenMenu(float x, float y) {
    std::lock_guard<std::mutex> lock(layoutMutex);
    const HudRect& menu = mainLayout.geometry.menu;
    float s = mainLayout.scale;
    if (menu.IsEmpty() || s <= 0.f) {
        return false;
    }
    return menu.Contains((x - mainLayout.position.x) / s, (y - mainLayout.position.y) / s);
}

static HudControl ButtonsControlAt(float x, float y) {
    std::lock_guard<std::mutex> lock(layoutMutex);
    float s = buttonsLayout.scale;
    if (buttonsLayout.size.x <= 0.f || s <= 0.f) {
        return HudControl::None;
    }
    float rowY = buttonsLayout.position.y + buttonsLayout.rowTop;
    return HudButtonsPanelControlAt(buttonsLayout.geometry, (x - buttonsLayout.position.x) / s, (y - rowY) / s);
}

static HudControl ControlPanelControlAt(float x, float y) {
    std::lock_guard<std::mutex> lock(layoutMutex);
    float s = controlLayout.scale;
    if (!controlLayout.isDrawn || s <= 0.f) {
        return HudControl::None;
    }
    float bodyY = controlLayout.position.y + controlLayout.bodyTop;
    return HudControlPanelControlAt(controlLayout.geometry, (x - controlLayout.position.x) / s, (y - bodyY) / s);
}

static void SetTimeScale(float timeScale) {
    PlaybackAction action = {};
    action.type = PLAYBACK_ACTION_SET_SPEED;
    action.speed = timeScale;
    ApplyPlaybackAction(action);
}

#ifndef _WIN32
extern char** environ;

// The game runs in Steam's runtime container: xdg-open there hands the link to the desktop's browser.
static void OpenCreditLink() {
    char program[] = "xdg-open";
    char link[] = "https://www.youtube.com/@HOUNGOUNGAGNE69";
    char* arguments[] = {program, link, nullptr};
    pid_t pid = 0;
    int result = posix_spawnp(&pid, program, nullptr, nullptr, arguments, environ);
    if (result != 0) {
        Log("HUD: the credit link didn't open, posix_spawnp %d", result);
        return;
    }
    // Reaped on a thread so the game doesn't keep a zombie.
    std::thread([pid]() { waitpid(pid, nullptr, 0); }).detach();
}
#else
static void OpenCreditLink() {
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INT_PTR result =
        (INT_PTR)ShellExecuteW(NULL, L"open", L"https://www.youtube.com/@HOUNGOUNGAGNE69", NULL, NULL, SW_SHOWNORMAL);
    if (result <= 32) {
        Log("HUD: the credit link didn't open, ShellExecute %d", (int)result);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
}
#endif

static bool DockButtonsPanelIfNear() {
    std::lock_guard<std::mutex> lock(layoutMutex);
    const HudButtonsPanelLayout& b = buttonsLayout;
    float rowRight = b.position.x + b.size.x;
    float rowTop = b.position.y + b.rowTop;
    if (b.size.x <= 0.f || !HudIsNearDock(rowRight, rowTop, b.dockedRight, b.dockedTop, b.scale)) {
        return false;
    }
    buttonsPanel.isPlaced = false;
    return true;
}

enum class PanelUnder { None, Main, Menu, Keys, Buttons, Control };

static PanelUnder PanelAt(float x, float y) {
    if (IsInsideOpenMenu(x, y)) {
        return PanelUnder::Menu;
    }
    if (keysPanel.Contains(x, y)) {
        return PanelUnder::Keys;
    }
    if (controlPanel.Contains(x, y)) {
        return PanelUnder::Control;
    }
    if (buttonsPanel.Contains(x, y)) {
        return PanelUnder::Buttons;
    }
    return mainPanel.Contains(x, y) ? PanelUnder::Main : PanelUnder::None;
}

static PanelUnder PanelUnderCursor() {
    float x, y;
    return OverlayGetCursorPositionInFrame(&x, &y) ? PanelAt(x, y) : PanelUnder::None;
}

static HudControl AnyControlAt(float x, float y) {
    switch (PanelAt(x, y)) {
        case PanelUnder::Menu:
        case PanelUnder::Main:
            return MainControlAt(x, y);
        case PanelUnder::Buttons:
            return ButtonsControlAt(x, y);
        case PanelUnder::Control:
            return ControlPanelControlAt(x, y);
        default:
            return HudControl::None;
    }
}

static bool IsAnyPanelDragged() {
    return mainPanel.isDragging || keysPanel.isDragging || buttonsPanel.isDragging || controlPanel.isDragging;
}

static void ResizeGraph(float x) {
    float scale;
    float tickInterval;
    {
        std::lock_guard<std::mutex> lock(layoutMutex);
        scale = mainLayout.scale;
        tickInterval = mainLayout.tickInterval;
    }
    if (scale <= 0.f) {
        return;
    }
    float width = (resizeRight - (x - resizeGrabOffset)) / scale;
    HudSetGraphSeconds(HudGraphSecondsForWidth(width, tickInterval));
}

static void FinishResize() {
    float seconds = std::round(HudGraphSeconds() * 100.f) / 100.f;
    HudSetGraphSeconds(seconds);
    char command[48];
    snprintf(command, sizeof(command), "%s %.2f", kHudGraphSecondsSetting, seconds);
    QueueEngineCommand(command);
    Log("HUD: graph_resize released, %.2f s", seconds);
}

static void Replay(HudControl control) {
    float tickInterval;
    {
        std::lock_guard<std::mutex> lock(layoutMutex);
        tickInterval = mainLayout.tickInterval;
    }
    float seconds = HudReplaySecondsOf(control);
    // During a seek, playbackTick is its target.
    int tick = playbackTick;
    int target = HudReplayTargetTick(tick, seconds, tickInterval, playbackTotalTicks);
    if (!SeekPlaybackToTick(target)) {
        Log("HUD: %s pressed, no demo playing", HudControlName(control));
        return;
    }
    // A seek keeps CS2's pause, so a paused demo stays paused.
    const HudFrameReading& snapshot = GetHudFrameReading();
    if (snapshot.isPaused) {
        Log("HUD: %s pressed at tick %d, seeking to tick %d (%+g s), paused", HudControlName(control), tick, target,
            seconds);
        return;
    }
    bool isFast = HudResumeAtMostRealTime(snapshot.timeScale);
    Log("HUD: %s pressed at tick %d, seeking to tick %d (%+g s) and playing%s", HudControlName(control), tick, target,
        seconds, isFast ? " at 1x" : "");
}

static void Press(HudControl control) {
    switch (control) {
        case HudControl::ReplayBack:
        case HudControl::ReplayForward:
        case HudControl::ReplayBack5:
        case HudControl::ReplayForward5:
        case HudControl::ReplayBack10:
        case HudControl::ReplayForward10:
            Replay(control);
            break;
        case HudControl::PreviousStep:
        case HudControl::NextStep:
            Log("HUD: %s pressed", HudControlName(control));
            HudRequestStep(HudStepMode::Duels, control == HudControl::NextStep ? 1 : -1);
            break;
        case HudControl::PreviousTick:
        case HudControl::NextTick:
            Log("HUD: %s pressed", HudControlName(control));
            HudRequestTickStep(control == HudControl::NextTick ? 1 : -1);
            break;
        case HudControl::LanesToggle:
            Log("HUD: %s pressed, %s the key lanes", HudControlName(control),
                HudIsOn(HudToggle::KeyLanes) ? "hiding" : "showing");
            QueueEngineCommand(HudFlipCommand(HudToggle::KeyLanes));
            break;
        case HudControl::PlayPause: {
            Log("HUD: %s pressed, %s", HudControlName(control), isPlaybackPaused ? "playing" : "pausing");
            PlaybackAction action = {};
            action.type = PLAYBACK_ACTION_TOGGLE_PAUSE;
            ApplyPlaybackAction(action);
            break;
        }
        case HudControl::SpeedPreset0:
        case HudControl::SpeedPreset1:
        case HudControl::SpeedPreset2:
        case HudControl::SpeedPreset3:
        case HudControl::SpeedPreset4: {
            int index = 0;
            HudSpeedPresetOf(control, &index);
            Log("HUD: %s pressed", HudControlName(control));
            SetTimeScale(kHudSpeedPresets[index]);
            break;
        }
        case HudControl::Xray: {
            Log("HUD: %s pressed, X-ray %s", HudControlName(control), isXrayEnabled ? "off" : "on");
            PlaybackAction action = {};
            action.type = PLAYBACK_ACTION_TOGGLE_XRAY;
            ApplyPlaybackAction(action);
            break;
        }
        case HudControl::KillerPov:
            Log("HUD: %s pressed", HudControlName(control));
            HudRequestKillerPov();
            break;
        case HudControl::ControlPanelClose:
            Log("HUD: %s pressed", HudControlName(control));
            QueueEngineCommand(HudFlipCommand(HudToggle::ControlPanel));
            break;
        case HudControl::Credit:
            Log("HUD: %s pressed, opening the YouTube channel", HudControlName(control));
            std::thread(OpenCreditLink).detach();
            break;
        case HudControl::PanelSmaller:
        case HudControl::PanelBigger: {
            float scale = HudStepOverlayScale(GetOverlayScale(), control == HudControl::PanelBigger ? 1 : -1);
            Log("HUD: %s pressed, panel size %d%%", HudControlName(control), (int)std::lround(scale * 100.f));
            PlaybackAction action = {};
            action.type = PLAYBACK_ACTION_SET_SCALE;
            action.scale = scale;
            ApplyPlaybackAction(action);
            break;
        }
        case HudControl::MenuToggle:
            isMenuOpen = !isMenuOpen;
            Log("HUD: menu %s", isMenuOpen ? "opened" : "closed");
            break;
        default: {
            HudToggle toggle = HudToggle::KeysPanel;
            HudStepMode mode = HudStepMode::Duels;
            bool isPrevious = false;
            if (HudModeStepOf(control, &mode, &isPrevious)) {
                Log("HUD: %s pressed", HudControlName(control));
                HudRequestStep(mode, isPrevious ? -1 : 1);
                break;
            }
            if (HudToggleOf(control, &toggle)) {
                std::string command = HudFlipCommand(toggle);
                Log("HUD: %s pressed: %s", HudControlName(control), command.c_str());
                QueueEngineCommand(command);
            }
            break;
        }
    }
}

bool HudOverlayMouseDown(float x, float y) {
    PanelUnder under = PanelAt(x, y);
    if (under == PanelUnder::None) {
        // The click still goes to the game.
        if (isMenuOpen.exchange(false)) {
            Log("HUD: menu closed");
        }
        return false;
    }
    if (isMenuOpen && under != PanelUnder::Menu &&
        !(under == PanelUnder::Main && MainControlAt(x, y) == HudControl::MenuToggle)) {
        isMenuOpen = false;
        Log("HUD: menu closed");
        return true;
    }
    if (under == PanelUnder::Keys) {
        keysPanel.Grab(x, y);
        return true;
    }
    if (under == PanelUnder::Buttons) {
        HudControl control = ButtonsControlAt(x, y);
        if (control != HudControl::None) {
            activeControl = control;
        } else {
            buttonsPanel.Grab(x, y);
        }
        return true;
    }
    if (under == PanelUnder::Control) {
        HudControl control = ControlPanelControlAt(x, y);
        if (control != HudControl::None) {
            activeControl = control;
        } else {
            controlPanel.Grab(x, y);
        }
        return true;
    }

    HudControl control = MainControlAt(x, y);
    if (control != HudControl::None) {
        activeControl = control;
        if (control == HudControl::GraphResize) {
            resizeGrabOffset = x - mainPanel.left;
            resizeRight = mainPanel.left + mainPanel.width;
            Log("HUD: graph_resize grabbed at %.2f s", HudGraphSeconds());
        }
        return true;
    }
    int markerTick = MarkerTickAt(x, y);
    if (markerTick >= 0) {
        activeMarkerTick = markerTick;
        activeControl = HudControl::ShotMarker;
        markerPressX = x;
        markerPressY = y;
        return true;
    }
    mainPanel.Grab(x, y);
    return true;
}

bool HudOverlayMouseMove(float x, float y, bool isLeftButtonHeld) {
    float fractionX = 0.f;
    float fractionY = 0.f;
    if (keysPanel.isDragging) {
        if (!isLeftButtonHeld) {
            keysPanel.isDragging = false;
            return false;
        }
        if (DragTo(keysPanel, x, y, 0.f, &fractionX, &fractionY)) {
            keysPanel.Place(fractionX, fractionY);
        }
        return true;
    }
    if (controlPanel.isDragging) {
        if (!isLeftButtonHeld) {
            controlPanel.isDragging = false;
            return false;
        }
        float bodyTop;
        {
            std::lock_guard<std::mutex> lock(layoutMutex);
            bodyTop = controlLayout.bodyTop;
        }
        if (DragTo(controlPanel, x, y, bodyTop, &fractionX, &fractionY)) {
            controlPanel.Place(fractionX, fractionY);
        }
        return true;
    }
    if (buttonsPanel.isDragging) {
        if (!isLeftButtonHeld) {
            buttonsPanel.isDragging = false;
            return false;
        }
        float bodyTop;
        {
            std::lock_guard<std::mutex> lock(layoutMutex);
            bodyTop = buttonsLayout.rowTop;
        }
        if (DragTo(buttonsPanel, x, y, bodyTop, &fractionX, &fractionY)) {
            buttonsPanel.Place(fractionX, fractionY);
        }
        return true;
    }

    HudControl active = activeControl;
    if (active != HudControl::None) {
        if (!isLeftButtonHeld) {
            activeControl = HudControl::None;
            if (active == HudControl::GraphResize) {
                FinishResize();
            }
            return false;
        }
        if (active == HudControl::GraphResize) {
            ResizeGraph(x);
        }
        return true;
    }

    if (mainPanel.isDragging) {
        if (!isLeftButtonHeld) {
            mainPanel.isDragging = false;
            return false;
        }
        if (DragTo(mainPanel, x, y, 0.f, &fractionX, &fractionY)) {
            SetButtonsOverlayPosition(fractionX, fractionY);
        }
        return true;
    }
    return false;
}

bool HudOverlayMouseUp(float x, float y) {
    if (controlPanel.isDragging.exchange(false)) {
        if (controlPanel.hasMoved) {
            Log("HUD: control panel dropped at %.3f %.3f", (float)controlPanel.fractionX,
                (float)controlPanel.fractionY);
        }
        return true;
    }
    if (keysPanel.isDragging.exchange(false)) {
        if (keysPanel.hasMoved) {
            Log("HUD: keys panel dropped at %.3f %.3f", (float)keysPanel.fractionX, (float)keysPanel.fractionY);
        }
        return true;
    }
    if (buttonsPanel.isDragging.exchange(false)) {
        if (buttonsPanel.hasMoved) {
            if (DockButtonsPanelIfNear()) {
                Log("HUD: buttons panel docked on the main panel");
            } else {
                Log("HUD: buttons panel dropped at %.3f %.3f", (float)buttonsPanel.fractionX,
                    (float)buttonsPanel.fractionY);
            }
        }
        return true;
    }
    HudControl active = activeControl.exchange(HudControl::None);
    if (active == HudControl::GraphResize) {
        ResizeGraph(x);
        FinishResize();
        return true;
    }
    if (active == HudControl::ShotMarker) {
        int tick = activeMarkerTick.exchange(-1);
        float scale;
        {
            std::lock_guard<std::mutex> lock(layoutMutex);
            scale = mainLayout.scale > 0.f ? mainLayout.scale : 1.f;
        }
        if (tick >= 0 && HudIsMarkerClick(markerPressX / scale, markerPressY / scale, x / scale, y / scale)) {
            Log("HUD: shot_marker pressed, the shot at tick %d", tick);
            HudRequestShotReplay(tick);
        }
        return true;
    }
    if (active != HudControl::None) {
        if (AnyControlAt(x, y) == active) {
            Press(active);
        }
        return true;
    }
    return mainPanel.isDragging.exchange(false);
}

bool HudOverlayMouseWheel(float x, float y, float notches) {
    if (PanelAt(x, y) != PanelUnder::Main || IsAnyPanelDragged() || activeControl != HudControl::None) {
        return false;
    }
    int windowTicks = 0;
    float tickInterval = 0.f;
    {
        std::lock_guard<std::mutex> lock(layoutMutex);
        float s = mainLayout.scale;
        if (mainLayout.size.x <= 0.f || s <= 0.f ||
            !mainLayout.geometry.graphArea.Contains((x - mainLayout.position.x) / s, (y - mainLayout.position.y) / s)) {
            return false;
        }
        windowTicks = mainLayout.geometry.windowTicks;
        tickInterval = mainLayout.tickInterval;
    }
    float zoom = HudWheelGraphZoom(graphZoom, notches, windowTicks, tickInterval);
    if (zoom != graphZoom) {
        graphZoom = zoom;
        Log("HUD: graph zoom %.2fx, %.2f s shown", zoom,
            (windowTicks - 1) / zoom * HudTickIntervalOrDefault(tickInterval));
    }
    return true;
}

void HudOverlayCancelDrag() {
    mainPanel.isDragging = false;
    keysPanel.isDragging = false;
    buttonsPanel.isDragging = false;
    controlPanel.isDragging = false;
    if (activeControl.exchange(HudControl::None) == HudControl::GraphResize) {
        FinishResize();
    }
}

bool HudOverlayIsMouseBusy(bool isOverlayOn) {
    if (IsAnyPanelDragged() || activeControl != HudControl::None) {
        return true;
    }
    return isOverlayOn && PanelUnderCursor() != PanelUnder::None;
}

static bool IsHighlighted(const Panel& panel, PanelUnder which, PanelUnder under, HudControl hoveredControl) {
    if (panel.isDragging) {
        return true;
    }
    bool isIdle = !IsAnyPanelDragged() && (which == PanelUnder::Main || activeControl == HudControl::None);
    bool hasButtons = which == PanelUnder::Buttons || which == PanelUnder::Control;
    return isIdle && under == which && (!hasButtons || hoveredControl == HudControl::None);
}

void HudOverlayDrawFrame(float width, float height, bool isShown) {
    ImVec2 displaySize = ImVec2(width, height);
    displayWidth = width;
    displayHeight = height;
    if (!isShown) {
        isMenuOpen = false;
        mainPanel.Publish(ImVec2(), ImVec2());
        keysPanel.Publish(ImVec2(), ImVec2());
        buttonsPanel.Publish(ImVec2(), ImVec2());
        controlPanel.Publish(ImVec2(), ImVec2());
        mainPlace = HudRect();
        buttonsPlace = HudRect();
        isCursorNear = false;
        wereControlsShown = false;
        std::lock_guard<std::mutex> lock(layoutMutex);
        mainLayout = HudPanelLayout();
        buttonsLayout = HudButtonsPanelLayout();
        controlLayout = HudControlPanelLayout();
        return;
    }

    float cursorX = 0.f;
    float cursorY = 0.f;
    bool isMouseUsable = OverlayGetCursorPositionInFrame(&cursorX, &cursorY);
    PanelUnder under = isMouseUsable ? PanelAt(cursorX, cursorY) : PanelUnder::None;
    HudControl hoveredControl = under == PanelUnder::Buttons   ? ButtonsControlAt(cursorX, cursorY)
                                : under == PanelUnder::Control ? ControlPanelControlAt(cursorX, cursorY)
                                                               : HudControl::None;
    if (!isMouseUsable) {
        isMenuOpen = false;
    }
    float distance = HudDistanceToRect(mainPlace, cursorX, cursorY);
    float buttonsDistance = HudDistanceToRect(buttonsPlace, cursorX, cursorY);
    distance = buttonsDistance < distance ? buttonsDistance : distance;
    isCursorNear = isMouseUsable && HudIsCursorNear(isCursorNear, distance, placeScale);
    bool isInUse = isMenuOpen || IsAnyPanelDragged() || activeControl != HudControl::None;
    bool showsControls = isMouseUsable && (isCursorNear || isInUse);
    if (showsControls != wereControlsShown) {
        wereControlsShown = showsControls;
        Log("HUD: controls %s", showsControls ? "out" : "away");
    }

    float fractionX = 0.f;
    float fractionY = 0.f;
    GetButtonsOverlayPosition(&fractionX, &fractionY);
    HudPanelStyle style = {fractionX, fractionY, IsHighlighted(mainPanel, PanelUnder::Main, under, hoveredControl),
                           GetOverlayBackgroundOpacity(), GetOverlayScale()};
    style.showsControls = showsControls;
    style.cursorX = cursorX;
    style.cursorY = cursorY;
    style.activeControl = activeControl;
    style.activeMarkerTick = activeMarkerTick;
    style.isMenuOpen = isMenuOpen;
    style.hasCursor = under == PanelUnder::Main || under == PanelUnder::Menu;
    style.graphZoom = graphZoom;
    HudPanelLayout drawn = DrawHudPanel(style, displaySize);
    mainPlace = RectOf(drawn.position, drawn.size);
    placeScale = drawn.scale;
    mainPanel.Publish(drawn.position, drawn.isDrawn ? drawn.size : ImVec2());

    HudButtonsPanelStyle buttonsStyle = {
        buttonsPanel.fractionX,        buttonsPanel.fractionY,
        !buttonsPanel.isPlaced,        IsHighlighted(buttonsPanel, PanelUnder::Buttons, under, hoveredControl),
        GetOverlayBackgroundOpacity(), GetOverlayScale()};
    buttonsStyle.showsControls = showsControls;
    buttonsStyle.hasCursor = under == PanelUnder::Buttons;
    buttonsStyle.cursorX = cursorX;
    buttonsStyle.cursorY = cursorY;
    buttonsStyle.activeControl = activeControl;
    bool isControlPanelOut = HudIsOn(HudToggle::ControlPanel);
    HudButtonsPanelLayout buttons;
    if (!isControlPanelOut) {
        buttons = DrawHudButtonsPanel(buttonsStyle, drawn, displaySize);
    }
    buttonsPlace = RectOf(buttons.position, buttons.size);
    buttonsPanel.Publish(buttons.position, buttons.isDrawn ? buttons.size : ImVec2());

    HudControlPanelLayout control;
    if (isControlPanelOut) {
        HudControlPanelStyle controlStyle = {
            controlPanel.fractionX,        controlPanel.fractionY,
            controlPanel.isPlaced,         IsHighlighted(controlPanel, PanelUnder::Control, under, hoveredControl),
            GetOverlayBackgroundOpacity(), GetOverlayScale()};
        controlStyle.hasCursor = under == PanelUnder::Control;
        controlStyle.cursorX = cursorX;
        controlStyle.cursorY = cursorY;
        controlStyle.activeControl = activeControl;
        controlStyle.isPaused = isPlaybackPaused;
        controlStyle.timeScale = playbackSpeed;
        controlStyle.isXrayOn = isXrayEnabled;
        control = DrawHudControlPanel(controlStyle, displaySize);
    }
    controlPanel.Publish(control.position, control.isDrawn ? control.size : ImVec2());

    HudKeysPanelStyle keysStyle = {keysPanel.fractionX, keysPanel.fractionY, !keysPanel.isPlaced,
                                   IsHighlighted(keysPanel, PanelUnder::Keys, under, hoveredControl),
                                   GetOverlayScale()};
    HudKeysPanelLayout keys = DrawHudKeysPanel(keysStyle, drawn, displaySize);
    keysPanel.Publish(keys.position, keys.size);
    {
        std::lock_guard<std::mutex> lock(layoutMutex);
        mainLayout = drawn.isDrawn ? drawn : HudPanelLayout();
        buttonsLayout = buttons.isDrawn ? buttons : HudButtonsPanelLayout();
        controlLayout = control.isDrawn ? control : HudControlPanelLayout();
    }
    DrawHudPanelMenu(style, drawn);
}
