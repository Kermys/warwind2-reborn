#pragma once

#include <windows.h>
#include <cstdint>
#include <cstddef>

namespace ww2 {

struct Config {
    bool enableLogging = true;
    bool portableMode = true;     // store all game settings/progress in <GameDir>\ww2_settings.ini (no Registry / no C:\ paths)
    bool hardwareCursor = false;
    bool logCursorIds = false;
    bool clipCursor = true;       // confine cursor to game window while focused (multi-monitor fix)
    bool cpuIdleYield = true;     // Sleep(1) when message queue is idle to prevent 100% CPU core spin
    bool singleCoreAffinity = true; // pin process to CPU 0 for 1997 DirectDraw/thread stability
    bool focusInputReset = true;  // reset stuck mouse/drag/scroll states on Alt+Tab focus loss
    bool wasdScrolling = true;
    bool tacticalPause = true;    // Spacebar = tactical pause (scroll, select, issue orders while paused)
    bool modernRightClick = false; // experimental; opt-in via ww2reborn.ini
    bool idleWorkerHotkey = true; // F = cycle through idle workers and center camera
    bool doubleClickSelect = true; // double-click own unit = select all visible of same type
    bool controlGroups = true;    // Ctrl+0..9 save, Shift+0..9 append, 0..9 recall (skipping dead), double-tap center
    bool heroPriority = true;     // promote Hero/Leader to head of mixed selections
    bool gameSpeedHotkeys = true; // +/- (or Numpad +/-) adjusts singleplayer game speed (0.5x..3.0x)
    bool middleMousePan = true;   // hold middle mouse button to drag/pan the camera
    uint32_t keyPause        = VK_SPACE;
    uint32_t keyIdleWorker   = 'F';
    uint32_t keySelectArmy   = VK_F2;
    uint32_t keyCycleBuilding= 'B';
    uint32_t keyScrollUp     = 'W';
    uint32_t keyScrollLeft   = 'A';
    uint32_t keyScrollDown   = 'S';
    uint32_t keyScrollRight  = 'D';
    bool smoothCamera = true;
    bool subTileCamera = true;
    bool interpolate60Fps = true; // true 60-FPS rendering via clean 0x46ccd0 sim/render split
    bool alwaysShowHealthbars = true; // show unit healthbars outside combat too when in-game toggle is ON
    bool skipIntro = false;
    int  cameraScrollSpeed = 24; // tiles per second
    bool widescreen = false;     // 16:9 (848x480)
    bool backgroundAudio = true; // DSBCAPS_GLOBALFOCUS
    bool autoCheatFastBuild = false;
    bool autoCheatRevealMap = false;
};

extern Config g_config;
extern char g_gameDir[MAX_PATH];
extern int g_camSubPxX;
extern int g_camSubPxY;
extern uint32_t g_simTickCounter;
extern double g_interpAlpha;
extern bool g_inInterpRender;
extern bool g_inCursorDraw;
extern bool g_tacticalPaused;
extern HCURSOR g_curActive;

void DrawTacticalPauseBanner();

void InitLogger(const char* dir);
void CloseLogger();
void Log(const char* fmt, ...);

void LoadConfig(const char* dir);
bool ApplyAllPatches();
void ApplyWidescreenPatches();

bool PatchBytes(uintptr_t addr, const uint8_t* expected, const uint8_t* replacement, size_t len, const char* label);
bool PatchPointer(uintptr_t iatAddr, void* newPtr, void** outOrigPtr, const char* label);

} // namespace ww2
