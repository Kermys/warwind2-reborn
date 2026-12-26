#include "ww2reborn.h"

#include <cstring>

namespace ww2 {

// ============================================================================
// Feature 5 (Milestone 3a + 3b): 16:9 Widescreen (848x480)
//
// Layout at 848x480 (+208px wider than 640x480):
// - Battlefield viewport: x = 8..696 (688px = ~29 tiles wide, +45% FOV)
// - Right HUD sidebar:    x = 696..848 (shifted by +208px from 488..640)
// - Minimap:              x = 708..836 (shifted by +208px from 500..628)
// - Menus / briefings:    640x480 on left, right margin 640..848 cleared black
// ============================================================================

static constexpr int kWideShiftX = 208; // 848 - 640

using VoidFn         = void(__cdecl*)();
using FillRectFn     = void(__cdecl*)(int x, int y, int w, int h, uint32_t color);
using SetClipRectFn  = void(__cdecl*)(int top, int bottom, int left, int right, void* outOld);
using DrawSpriteFn   = int(__cdecl*)(uint32_t resId, int frame, int x, int y, int flags);
using DrawSpriteExFn = int(__cdecl*)(uint32_t resId, int frame, int x, int y, int flags, void* surf, void* outRect, int extra);
using HudClickFn     = int(__cdecl*)(uint32_t lParam);
using MainWndProcFn  = LRESULT(WINAPI*)(HWND, UINT, WPARAM, LPARAM);
using DrawMapFn      = void(__cdecl*)(int fullRedraw);

static VoidFn         g_trampPresent      = nullptr;
static FillRectFn     g_trampFillRect     = nullptr;
static SetClipRectFn  g_trampSetClipRect  = nullptr;
static DrawSpriteFn   g_trampDrawSprite   = nullptr;
static DrawSpriteExFn g_trampDrawSpriteEx = nullptr;
static MainWndProcFn  g_trampMainWndProc  = nullptr;
static DrawMapFn      g_trampDrawMap      = nullptr;

static int  g_inHudDraw      = 0;
static int  g_hudShiftX      = 0;
static bool g_inTopBar       = false;
static bool g_reentering     = false;
static bool g_inDrawSprite   = false;
static bool g_inMinimapQueue = false;
static bool g_inPresent      = false;
bool g_inCursorDraw          = false;
static bool g_menuCenteredThisFrame = false;
static uint8_t g_menuBackup[640 * 480];

using DrawCursorFn     = void(__cdecl*)(void* surf, int bufIdx);
using DrawEntityItemFn = void(__cdecl*)(int type, void* item);
static DrawCursorFn     g_trampDrawCursor     = nullptr;
static DrawEntityItemFn g_trampDrawEntityItem = nullptr;

struct UnitInterpState {
    int prevX = 0;
    int prevY = 0;
    int currX = 0;
    int currY = 0;
    uint32_t lastTick = 0xFFFFFFFFu;
};
static UnitInterpState g_unitInterp[4096];
static int g_queueCamX = 0;
static int g_queueCamY = 0;

static inline bool ShouldCenter43Menu() {
    int gs = *reinterpret_cast<int*>(0x004C6D3C);
    // Keep full 16:9 during all in-game states (5=play, 6/7/10=Esc menu/dialogs)
    if (gs == 5 || gs == 6 || gs == 7 || gs == 10) return false;
    // Skip centering during Smacker intro/cutscene videos (cursor hidden: ds:0x4dc0e0 <= 0)
    int8_t cursorVis = *reinterpret_cast<int8_t*>(0x004DC0E0);
    return cursorVis > 0;
}

// ----------------------------------------------------------------------------
// Hook: DrawEntityQueueItem (0x479b70) -> 60-FPS camera-locked & interpolated entities
// ----------------------------------------------------------------------------
static void __cdecl Hook_DrawEntityItem(int type, void* item) {
    if (g_config.interpolate60Fps && !g_inMinimapQueue && item != nullptr) {
        int camX = *reinterpret_cast<int*>(0x00743314);
        int camY = *reinterpret_cast<int*>(0x00743318);
        if (!g_inInterpRender && !g_tacticalPaused) {
            g_queueCamX = camX;
            g_queueCamY = camY;
        }

        auto* raw = static_cast<uint8_t*>(item);
        int16_t* pX = reinterpret_cast<int16_t*>(raw + 0x00);
        int16_t* pY = reinterpret_cast<int16_t*>(raw + 0x02);
        int16_t origX = *pX;
        int16_t origY = *pY;

        bool useCamDelta = g_inInterpRender || g_tacticalPaused;
        int camDeltaX = useCamDelta ? (camX - g_queueCamX) * 24 : 0;
        int camDeltaY = useCamDelta ? (camY - g_queueCamY) * 24 : 0;

        if (type == 1) {
            uint16_t unitId = *reinterpret_cast<uint16_t*>(raw + 0x14);
            if (unitId > 0 && unitId < 4096) {
                int wx = origX + g_queueCamX * 24;
                int wy = origY + g_queueCamY * 24;

                UnitInterpState& st = g_unitInterp[unitId];
                if (st.lastTick != g_simTickCounter) {
                    int dx = wx - st.currX; if (dx < 0) dx = -dx;
                    int dy = wy - st.currY; if (dy < 0) dy = -dy;
                    if (st.lastTick + 1 == g_simTickCounter && dx <= 48 && dy <= 48) {
                        st.prevX = st.currX;
                        st.prevY = st.currY;
                    } else {
                        st.prevX = wx;
                        st.prevY = wy;
                    }
                    st.currX = wx;
                    st.currY = wy;
                    st.lastTick = g_simTickCounter;
                }

                double a = g_tacticalPaused ? 1.0 : g_interpAlpha;
                int ix = static_cast<int>(st.prevX + (st.currX - st.prevX) * a + 0.5);
                int iy = static_cast<int>(st.prevY + (st.currY - st.prevY) * a + 0.5);
                int newX = ix - camX * 24;
                int newY = iy - camY * 24;
                if (newX != origX || newY != origY) {
                    *pX = static_cast<int16_t>(newX);
                    *pY = static_cast<int16_t>(newY);
                    g_trampDrawEntityItem(type, item);
                    *pX = origX;
                    *pY = origY;
                    return;
                }
            } else if (camDeltaX != 0 || camDeltaY != 0) {
                *pX = static_cast<int16_t>(origX - camDeltaX);
                *pY = static_cast<int16_t>(origY - camDeltaY);
                g_trampDrawEntityItem(type, item);
                *pX = origX;
                *pY = origY;
                return;
            }
        } else if ((type == 2 || type == 3 || type == 4) && (camDeltaX != 0 || camDeltaY != 0)) {
            *pX = static_cast<int16_t>(origX - camDeltaX);
            *pY = static_cast<int16_t>(origY - camDeltaY);
            g_trampDrawEntityItem(type, item);
            *pX = origX;
            *pY = origY;
            return;
        }
    }
    g_trampDrawEntityItem(type, item);
}

struct MinimalDDSD {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwHeight;
    DWORD dwWidth;
    LONG  lPitch;
    DWORD dwBackBufferCount;
    DWORD dwMipMapCount;
    DWORD dwAlphaBitDepth;
    DWORD dwReserved;
    void* lpSurface;
    uint8_t rest[68];
};

static bool LockBackbuffer(void** outSurf, uint8_t** outPixels, LONG* outPitch) {
    void* surf = *reinterpret_cast<void**>(0x008CDCEC);
    if (!surf) return false;
    void** vtbl = *reinterpret_cast<void***>(surf);
    if (!vtbl) return false;
    using LockFn = HRESULT(WINAPI*)(void*, LPRECT, MinimalDDSD*, DWORD, HANDLE);
    auto lockFn = reinterpret_cast<LockFn>(vtbl[25]); // IDirectDrawSurface::Lock
    MinimalDDSD ddsd{};
    ddsd.dwSize = sizeof(MinimalDDSD); // 108 bytes
    if (FAILED(lockFn(surf, nullptr, &ddsd, 1 /* DDLOCK_WAIT */, nullptr))) {
        return false;
    }
    if (!ddsd.lpSurface || ddsd.dwWidth < 848 || ddsd.dwHeight < 480) {
        using UnlockFn = HRESULT(WINAPI*)(void*, void*);
        reinterpret_cast<UnlockFn>(vtbl[32])(surf, nullptr);
        return false;
    }
    *outSurf = surf;
    *outPixels = static_cast<uint8_t*>(ddsd.lpSurface);
    *outPitch = ddsd.lPitch;
    return true;
}

static void UnlockBackbuffer(void* surf) {
    if (!surf) return;
    void** vtbl = *reinterpret_cast<void***>(surf);
    using UnlockFn = HRESULT(WINAPI*)(void*, void*);
    reinterpret_cast<UnlockFn>(vtbl[32])(surf, nullptr); // IDirectDrawSurface::Unlock
}

static void* MakeTrampoline(uintptr_t target, const uint8_t* origBytes, size_t len) {
    auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stub) return nullptr;
    memcpy(stub, origBytes, len);
    stub[len] = 0xE9; // jmp target + len
    int32_t rel = static_cast<int32_t>((target + len) - (reinterpret_cast<uintptr_t>(stub + len) + 5));
    memcpy(stub + len + 1, &rel, 4);
    FlushInstructionCache(GetCurrentProcess(), stub, len + 5);
    return stub;
}

static bool InstallDetour(uintptr_t target, const uint8_t* origBytes, size_t len, void* hookFn, void** outTramp, const char* label) {
    if (memcmp(reinterpret_cast<void*>(target), origBytes, len) != 0) {
        Log("[WARN] %s: signature mismatch at 0x%08X", label, static_cast<unsigned>(target));
        return false;
    }
    void* stub = MakeTrampoline(target, origBytes, len);
    if (!stub) return false;
    *outTramp = stub;

    uint8_t patch[16];
    patch[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(hookFn) - (target + 5));
    memcpy(patch + 1, &rel, 4);
    for (size_t i = 5; i < len; ++i) patch[i] = 0x90;
    return PatchBytes(target, origBytes, patch, len, label);
}

static bool PatchRelCall(uintptr_t callSite, const uint8_t* orig5, void* hookFn, const char* label) {
    uint8_t patch[5] = { 0xE8, 0, 0, 0, 0 };
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(hookFn) - (callSite + 5));
    memcpy(patch + 1, &rel, 4);
    return PatchBytes(callSite, orig5, patch, 5, label);
}

// ----------------------------------------------------------------------------
// Hooks: Minimap overlay queue (0x46ae2c -> 0x47da40) & its 3 primitive calls
//        in 0x479b70 (filled block 0x44d1b0, outline rect 0x44d3b0, pixel 0x44d500)
// ----------------------------------------------------------------------------
using FlushQueueFn = void(__cdecl*)(void* queue);
using MiniFillFn   = void(__cdecl*)(uint32_t xy, uint32_t wh, int color);
using MiniRectFn   = void(__cdecl*)(int x1, int y1, int x2, int y2, int thick, int color);
using MiniPixelFn  = void(__cdecl*)(int x, int y, int color);

static void __cdecl Hook_FlushMinimapQueue(void* queue) {
    RECT oldClip{};
    if (g_trampSetClipRect) {
        g_trampSetClipRect(325, 453, 708, 836, &oldClip);
    }
    g_inMinimapQueue = true;
    ++g_inHudDraw;
    reinterpret_cast<FlushQueueFn>(0x0047DA40)(queue);
    --g_inHudDraw;
    g_inMinimapQueue = false;
    if (g_trampSetClipRect) {
        g_trampSetClipRect(oldClip.top, oldClip.bottom, oldClip.left, oldClip.right, nullptr);
    }
}

static void __cdecl Hook_MinimapCamBox(int x1, int y1, int x2, int y2, int thick, int color) {
    RECT oldClip{};
    if (g_trampSetClipRect) {
        g_trampSetClipRect(325, 453, 708, 836, &oldClip);
    }
    reinterpret_cast<MiniRectFn>(0x0044D3B0)(x1, y1, x2, y2, thick, color);
    if (g_trampSetClipRect) {
        g_trampSetClipRect(oldClip.top, oldClip.bottom, oldClip.left, oldClip.right, nullptr);
    }
}

static void __cdecl Hook_MiniFill(uint32_t xy, uint32_t wh, int color) {
    if (g_inMinimapQueue) {
        int16_t x = static_cast<int16_t>(xy & 0xFFFF);
        x = static_cast<int16_t>(x + kWideShiftX);
        xy = (xy & 0xFFFF0000u) | static_cast<uint16_t>(x);
    }
    reinterpret_cast<MiniFillFn>(0x0044D1B0)(xy, wh, color);
}

static void __cdecl Hook_MiniRect(int x1, int y1, int x2, int y2, int thick, int color) {
    if (g_inMinimapQueue) {
        x1 += kWideShiftX;
        x2 += kWideShiftX;
    } else if (g_config.subTileCamera && *reinterpret_cast<int*>(0x004C6D3C) == 5 &&
               (g_camSubPxX != 0 || g_camSubPxY != 0)) {
        x1 -= g_camSubPxX;
        x2 -= g_camSubPxX;
        y1 -= g_camSubPxY;
        y2 -= g_camSubPxY;
    }
    reinterpret_cast<MiniRectFn>(0x0044D3B0)(x1, y1, x2, y2, thick, color);
}

static void __cdecl Hook_MiniPixel(int x, int y, int color) {
    if (g_inMinimapQueue) {
        x += kWideShiftX;
    }
    reinterpret_cast<MiniPixelFn>(0x0044D500)(x, y, color);
}

// ----------------------------------------------------------------------------
// Hook: MapBlit (0x46bba6 -> 0x44b2b0) -> apply sub-tile pixel offset to srcRect
// ----------------------------------------------------------------------------
using BltSurfaceFn = int(__cdecl*)(void* srcSurf, RECT* srcRect, void* dstSurf, RECT* dstRect, int flags, void* fx);

static int __cdecl Hook_MapBlit(void* srcSurf, RECT* srcRect, void* dstSurf, RECT* dstRect, int flags, void* fx) {
    if (g_config.subTileCamera && srcRect && (g_camSubPxX != 0 || g_camSubPxY != 0)) {
        RECT shifted = *srcRect;
        shifted.left   += g_camSubPxX;
        shifted.right  += g_camSubPxX;
        shifted.top    += g_camSubPxY;
        shifted.bottom += g_camSubPxY;
        return reinterpret_cast<BltSurfaceFn>(0x0044B2B0)(srcSurf, &shifted, dstSurf, dstRect, flags, fx);
    }
    return reinterpret_cast<BltSurfaceFn>(0x0044B2B0)(srcSurf, srcRect, dstSurf, dstRect, flags, fx);
}

// ----------------------------------------------------------------------------
// Hook: DrawMap (0x46b8d0) -> clamp initial/script camX to 29-tile 16:9 width
//       so mission start never leaves brown dirt or a right-edge seam
// ----------------------------------------------------------------------------
static void __cdecl Hook_DrawMap(int fullRedraw) {
    int mapW = *reinterpret_cast<int*>(0x004C61A8);
    if (mapW > 0) {
        bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
        int maxCamX = mapW - (hudOn ? 29 : 35);
        if (maxCamX < 0) maxCamX = 0;
        int* pCamX   = reinterpret_cast<int*>(0x00743314);
        int* pChunkX = reinterpret_cast<int*>(0x0072B184);
        if (*pCamX > maxCamX) {
            *pCamX = maxCamX;
            *pChunkX = maxCamX >> 2;
            fullRedraw = 1;
        } else if (*pCamX < 0) {
            *pCamX = 0;
            *pChunkX = 0;
            fullRedraw = 1;
        }
    }
    g_trampDrawMap(fullRedraw);
}

// ----------------------------------------------------------------------------
// Hook: DrawSoftwareCursor (0x44c1d0)
//   1. Sets g_inCursorDraw so SubTileCamera NEVER shifts/vibrates the cursor.
//   2. On centered menus (gameState != 5), when drawing directly to the primary
//      surface (WM_MOUSEMOVE), temporarily adds +104px to mouseX so the primary
//      cursor matches the +104px centered backbuffer cursor (zero double cursor
//      and exact 1:1 button alignment!).
// ----------------------------------------------------------------------------
static void __cdecl Hook_DrawCursor(void* surf, int bufIdx) {
    g_inCursorDraw = true;
    bool shiftMenu = (ShouldCenter43Menu() && surf != nullptr);
    int16_t* pMouseX = reinterpret_cast<int16_t*>(0x004DC0E1);
    int16_t savedX = 0;
    if (shiftMenu) {
        savedX = *pMouseX;
        *pMouseX = static_cast<int16_t>(savedX + (kWideShiftX / 2));
    }
    g_trampDrawCursor(surf, bufIdx);
    if (shiftMenu) {
        *pMouseX = savedX;
    }
    g_inCursorDraw = false;
}

// ----------------------------------------------------------------------------
// Hook: Pre-flip cursor draw (0x44cf00 -> 0x44c360) & Present (0x44cef0)
//       Cleanly centers 640x480 menus/briefings at +104px BEFORE drawing cursor
//       so both backbuffer and primary surface save/erase cursor at x + 104!
// ----------------------------------------------------------------------------
static void __cdecl Hook_PreFlipCursor() {
    if (ShouldCenter43Menu()) {
        void* surf = nullptr;
        uint8_t* px = nullptr;
        LONG pitch = 0;
        if (LockBackbuffer(&surf, &px, &pitch)) {
            constexpr int kCenterX = kWideShiftX / 2; // 104
            for (int y = 0; y < 480; ++y) {
                uint8_t* row = px + y * pitch;
                memcpy(g_menuBackup + y * 640, row, 640);
                memmove(row + kCenterX, row, 640);
                memset(row, 0, kCenterX);
                memset(row + kCenterX + 640, 0, 848 - (kCenterX + 640));
            }
            UnlockBackbuffer(surf);
            g_menuCenteredThisFrame = true;
        }
        reinterpret_cast<VoidFn>(0x0044C360)();
        return;
    }
    reinterpret_cast<VoidFn>(0x0044C360)();
}

static void __cdecl Hook_Present() {
    g_inPresent = true;
    g_menuCenteredThisFrame = false;
    g_trampPresent();
    if (g_menuCenteredThisFrame) {
        // Restore clean (cursor-free) 640x480 menu to [0..640] of the newly swapped backbuffer
        void* surf = nullptr;
        uint8_t* px = nullptr;
        LONG pitch = 0;
        if (LockBackbuffer(&surf, &px, &pitch)) {
            for (int y = 0; y < 480; ++y) {
                uint8_t* row = px + y * pitch;
                memcpy(row, g_menuBackup + y * 640, 640);
                memset(row + 640, 0, kWideShiftX);
            }
            UnlockBackbuffer(surf);
        }
        g_menuCenteredThisFrame = false;
    }
    g_inPresent = false;
}

// ----------------------------------------------------------------------------
// Hook: Main WndProc (0x44dab0) -> shift menu mouse X by -104px in 848x480 space
// ----------------------------------------------------------------------------
static LRESULT WINAPI Hook_MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && g_config.hardwareCursor && g_curActive != nullptr) {
        SetCursor(g_curActive);
        return TRUE;
    }
    if (ShouldCenter43Menu() &&
        msg >= WM_MOUSEMOVE && msg <= WM_MBUTTONDBLCLK) {
        constexpr int kCenterX = kWideShiftX / 2; // 104
        int16_t x = static_cast<int16_t>(lParam & 0xFFFF);
        int16_t y = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
        x = static_cast<int16_t>(x - kCenterX);
        if (x < 0)   x = 0;
        if (x > 639) x = 639;
        lParam = (static_cast<LPARAM>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x);
    }
    return g_trampMainWndProc(hwnd, msg, wParam, lParam);
}

// ----------------------------------------------------------------------------
// Hook: FillRect (0x44d100) -> shift HUD HP bars & fills at x >= 470 by +208px
// ----------------------------------------------------------------------------
static void __cdecl Hook_FillRect(int x, int y, int w, int h, uint32_t color) {
    // Suppress full-screen black clears during active gameplay / in-game Esc menu (eliminates black flash!)
    if (x == 0 && y == 0 && w >= 640 && h >= 480 && color == 0) {
        int gs = *reinterpret_cast<int*>(0x004C6D3C);
        if (gs == 5 || gs == 6 || gs == 7 || gs == 10) return;
        // Widen 640x480 full-screen clears to 848x480 so the right 640..847 margin never holds stale VRAM
        if (w == 640) w = 848;
    }
    if (g_inHudDraw > 0 && x >= 470) {
        x += kWideShiftX;
    }
    g_trampFillRect(x, y, w, h, color);
}

// ----------------------------------------------------------------------------
// Hook: DrawSpriteEx (0x44ba30) -> shift direct HUD icons (horn/star) at x>=470
// ----------------------------------------------------------------------------
static int __cdecl Hook_DrawSpriteEx(uint32_t resId, int frame, int x, int y, int flags, void* surf, void* outRect, int extra) {
    if (!g_inDrawSprite && !g_reentering && !g_inCursorDraw) {
        if (g_inHudDraw > 0 && x >= 470) {
            x += kWideShiftX;
        } else if (g_config.subTileCamera && g_inHudDraw == 0 && !g_inPresent && !g_inMinimapQueue &&
                   surf == *reinterpret_cast<void**>(0x008CDCEC) &&
                   *reinterpret_cast<int*>(0x004C6D3C) == 5 && (g_camSubPxX != 0 || g_camSubPxY != 0)) {
            x -= g_camSubPxX;
            y -= g_camSubPxY;
        }
    }
    return g_trampDrawSpriteEx(resId, frame, x, y, flags, surf, outRect, extra);
}

// ----------------------------------------------------------------------------
// Hooks: HUD drawing wrappers (0x466460, 0x466d20, 0x469340)
// ----------------------------------------------------------------------------
static void __cdecl Hook_DrawHud1() {
    ++g_inHudDraw;
    g_hudShiftX = 0;
    g_inTopBar = false;
    // Clear the full 848x25 bottom HUD strip before DrawHud1 repaints frame 3/0x2A/1/2
    // so no narrow vertical or horizontal gap in x=640..847 can ever expose stale VRAM
    if (g_trampFillRect && *reinterpret_cast<uint8_t*>(0x004C5FA0) != 0) {
        g_trampFillRect(0, 455, 848, 25, 0);
    }
    reinterpret_cast<VoidFn>(0x00466460)();
    g_hudShiftX = 0;
    g_inTopBar = false;
    --g_inHudDraw;
}

static bool g_inStatusText = false;

static void __cdecl Hook_DrawHud2() {
    // DrawHud2 (0x466D20) renders bottom status-bar help text at (x=13, y=465).
    // Guard with g_inStatusText so neither +208px right-HUD shifts nor sub-tile camera
    // offsets ever move status-bar text, and guarantee full 848x480 clip rect.
    RECT oldClip{};
    if (g_trampSetClipRect) {
        g_trampSetClipRect(0, 480, 0, 848, &oldClip);
    }
    g_inStatusText = true;
    reinterpret_cast<VoidFn>(0x00466D20)();
    g_inStatusText = false;
    if (g_trampSetClipRect && oldClip.right > oldClip.left && oldClip.bottom > oldClip.top) {
        g_trampSetClipRect(oldClip.top, oldClip.bottom, oldClip.left, oldClip.right, nullptr);
    }
}

static void __cdecl Hook_DrawHud3() {
    ++g_inHudDraw;
    g_hudShiftX = kWideShiftX;
    g_inTopBar = false;
    reinterpret_cast<VoidFn>(0x00469340)();
    g_hudShiftX = 0;
    g_inTopBar = false;
    --g_inHudDraw;
}

// ----------------------------------------------------------------------------
// Hook: SetClipRect (0x44d570) -> relocate right sidebar clips by +208px
// ----------------------------------------------------------------------------
static void __cdecl Hook_SetClipRect(int top, int bottom, int left, int right, void* outOld) {
    if (g_inHudDraw > 0 && !g_reentering && !g_inCursorDraw) {
        if (left >= 470 && right <= 640) {
            // Right HUD sidebar, portrait box (left=478), minimap frame -> shift +208px
            left  += kWideShiftX;
            right += kWideShiftX;
            g_hudShiftX = kWideShiftX;
            g_inTopBar = false;
        } else if (left == 0 && right == 640) {
            // Full-width HUD bar (top bar y=0..25 or full frame) -> allow up to 848
            right = 848;
            g_hudShiftX = 0;
            g_inTopBar = (top == 0 && bottom <= 32);
        } else {
            g_hudShiftX = 0;
            g_inTopBar = false;
        }
    }
    g_trampSetClipRect(top, bottom, left, right, outOld);
}

// ----------------------------------------------------------------------------
// Hook: DrawSprite (0x44be50) -> shift HUD elements + extend top/bottom frame
// ----------------------------------------------------------------------------
static int __cdecl Hook_DrawSprite(uint32_t resId, int frame, int x, int y, int flags) {
    int gameState = *reinterpret_cast<int*>(0x004C6D3C);
    bool hudVisible = (gameState == 5 && *reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);

    if (!g_reentering && (g_inHudDraw > 0 || hudVisible)) {
        g_inDrawSprite = true;
        int res = 0;

        if (g_inHudDraw > 0) {
            if (g_hudShiftX != 0) {
                res = g_trampDrawSprite(resId, frame, x + g_hudShiftX, y, flags);
                g_inDrawSprite = false;
                return res;
            }
            if (x >= 470) {
                res = g_trampDrawSprite(resId, frame, x + kWideShiftX, y, flags);
                g_inDrawSprite = false;
                return res;
            }
            if (g_inTopBar && x == 0 && y == 0) {
                g_reentering = true;
                g_trampSetClipRect(0, 25, 0, 480, nullptr);
                res = g_trampDrawSprite(resId, frame, 0, 0, flags);
                g_trampSetClipRect(0, 25, 480, 588, nullptr);
                g_trampDrawSprite(resId, frame, 140, 0, flags);
                g_trampSetClipRect(0, 25, 588, 696, nullptr);
                g_trampDrawSprite(resId, frame, 248, 0, flags);
                g_trampSetClipRect(0, 25, 696, 848, nullptr);
                g_trampDrawSprite(resId, frame, kWideShiftX, 0, flags);
                g_trampSetClipRect(0, 25, 0, 848, nullptr);
                g_reentering = false;
                g_inDrawSprite = false;
                return res;
            }
            if (frame == 2 && x == 0 && y == 0) {
                g_reentering = true;
                // Clear the 1px separator seam (y=455..456, x=0..696) to solid black before drawing
                // the bottom HUD bar so x=640..695 never exposes stale/uninitialized backbuffer pixels
                if (g_trampFillRect) {
                    g_trampFillRect(0, 455, 696, 2, 0);
                }
                g_trampSetClipRect(455, 480, 0, 480, nullptr);
                res = g_trampDrawSprite(resId, frame, 0, 0, flags);
                g_trampSetClipRect(455, 480, 480, 588, nullptr);
                g_trampDrawSprite(resId, frame, 140, 0, flags);
                g_trampSetClipRect(455, 480, 588, 696, nullptr);
                g_trampDrawSprite(resId, frame, 248, 0, flags);
                g_trampSetClipRect(455, 480, 696, 848, nullptr);
                g_trampDrawSprite(resId, frame, kWideShiftX, 0, flags);
                g_trampSetClipRect(0, 480, 0, 848, nullptr);
                g_reentering = false;
                g_inDrawSprite = false;
                return res;
            }
            // Full-screen-anchored HUD border overlays (frame 3 & 0x2a):
            // draw left stone border (0..8) at x=0 and right sidebar border (686..848) at +208px
            if (x == 0 && (frame == 3 || frame == 0x2A)) {
                g_reentering = true;
                g_trampSetClipRect(0, 480, 0, 8, nullptr);
                res = g_trampDrawSprite(resId, frame, 0, y, flags);
                g_trampSetClipRect(0, 480, 686, 848, nullptr);
                g_trampDrawSprite(resId, frame, kWideShiftX, y, flags);
                g_trampSetClipRect(0, 480, 0, 848, nullptr);
                g_reentering = false;
                g_inDrawSprite = false;
                return res;
            }
            // All other x==0 HUD overlays in DrawHud1/2/3 belong to the right sidebar:
            // frame 4/5 = horn/alert, frame 6 = prestige star (y <= 0!),
            // frames 7..14 = leader ability buttons, 0x29 = full prestige, 0x2b = hidden-HUD border
            if (x == 0 && frame != 0 && frame != 2) {
                res = g_trampDrawSprite(resId, frame, kWideShiftX, y, flags);
                g_inDrawSprite = false;
                return res;
            }
        } else if (g_config.subTileCamera && g_inHudDraw == 0 && !g_inStatusText && !g_inPresent && !g_inCursorDraw && !g_inMinimapQueue &&
                   gameState == 5 && (g_camSubPxX != 0 || g_camSubPxY != 0)) {
            // Shift battlefield units/buildings/effects in lockstep with sub-tile map scroll
            res = g_trampDrawSprite(resId, frame, x - g_camSubPxX, y - g_camSubPxY, flags);
            g_inDrawSprite = false;
            return res;
        }
        g_inDrawSprite = false;
    }
    return g_trampDrawSprite(resId, frame, x, y, flags);
}

// ----------------------------------------------------------------------------
// Hook: HUD click handlers (LButtonDown -> 0x471570 & HUD mouse2 -> 0x470e80)
// ----------------------------------------------------------------------------
using HudMouse2Fn = int(__cdecl*)(uint32_t lParam, int isRight);

static int __cdecl Hook_HudClick(uint32_t lParam) {
    int16_t x = static_cast<int16_t>(lParam & 0xFFFF);
    int16_t y = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
    if (x >= 696) {
        x = static_cast<int16_t>(x - kWideShiftX);
        lParam = (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x);
    }
    ++g_inHudDraw;
    int r = reinterpret_cast<HudClickFn>(0x00471570)(lParam);
    --g_inHudDraw;
    return r;
}

static int __cdecl Hook_HudMouse2(uint32_t lParam, int isRight) {
    int16_t x = static_cast<int16_t>(lParam & 0xFFFF);
    int16_t y = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
    if (x >= 696) {
        x = static_cast<int16_t>(x - kWideShiftX);
        lParam = (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x);
    }
    ++g_inHudDraw;
    int r = reinterpret_cast<HudMouse2Fn>(0x00470E80)(lParam, isRight);
    --g_inHudDraw;
    return r;
}

static int __cdecl Hook_HudLButtonUp(uint32_t lParam, int flag) {
    int16_t x = static_cast<int16_t>(lParam & 0xFFFF);
    int16_t y = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
    if (x >= 696) {
        x = static_cast<int16_t>(x - kWideShiftX);
        lParam = (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x);
    }
    ++g_inHudDraw;
    int r = reinterpret_cast<HudMouse2Fn>(0x00471F00)(lParam, flag);
    --g_inHudDraw;
    return r;
}

static void __cdecl Hook_UpdateHudTooltip() {
    auto* pMouseX = reinterpret_cast<int16_t*>(0x004DC0E1);
    int16_t savedX = *pMouseX;
    if (savedX >= 696) {
        *pMouseX = static_cast<int16_t>(savedX - kWideShiftX);
    }
    reinterpret_cast<VoidFn>(0x00456F70)();
    *pMouseX = savedX;
}

void ApplyWidescreenPatches() {
    if (!g_config.widescreen) return;

    Log("[WIDE] Applying 16:9 (848x480) widescreen patches (Phase 3a + 3b)...");

    // 1. InitDirectDraw width: 640 (0x280) -> 848 (0x350)
    static const uint8_t kOrigW[5] = { 0x68, 0x80, 0x02, 0x00, 0x00 };
    static const uint8_t kNewW[5]  = { 0x68, 0x50, 0x03, 0x00, 0x00 };
    if (!PatchBytes(0x0047BEA2, kOrigW, kNewW, 5, "Widescreen: InitDirectDraw width=848")) {
        Log("[WIDE] Aborting widescreen patches due to signature mismatch.");
        return;
    }

    // 2. Offscreen map surface (ds:0x4dc8f0) creation: 640x480 -> 960x560!
    //    Extra +112px width & +80px height safety margin prevents DDRAW.dll 0xC0000005
    //    out-of-bounds Blt crashes during 704x455 incremental scroll & sub-tile sampling!
    static const uint8_t kNewMapW[5]  = { 0x68, 0xC0, 0x03, 0x00, 0x00 }; // 960
    static const uint8_t kOrigMapH[5] = { 0x68, 0xE0, 0x01, 0x00, 0x00 }; // 480
    static const uint8_t kNewMapH[5]  = { 0x68, 0x30, 0x02, 0x00, 0x00 }; // 560
    PatchBytes(0x00474E1E, kOrigW,    kNewMapW, 5, "Widescreen: MapSurface width=960");
    PatchBytes(0x00474E23, kOrigMapH, kNewMapH, 5, "Widescreen: MapSurface height=560");

    // 3. Map-to-backbuffer blit right edge (0x46bb70): 488 (0x1e8) -> 696 (0x2b8)
    static const uint8_t kOrigAdd1e8[5] = { 0x05, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd2b8[5]  = { 0x05, 0xB8, 0x02, 0x00, 0x00 };
    PatchBytes(0x0046BB70, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: MapBlit right=696");

    // 4. Map viewport clip rect width (0x46b8d0): HUD on 480->720 (+24px sub-tile buffer), HUD off 624->848
    //    and height 431 (0x1af) -> 455 (0x1c7) for +24px vertical sub-tile buffer!
    static const uint8_t kOrigClipOn[5]  = { 0x68, 0xE0, 0x01, 0x00, 0x00 };
    static const uint8_t kNewClipOn[5]   = { 0x68, 0xD0, 0x02, 0x00, 0x00 }; // 720
    static const uint8_t kOrigClipOff[5] = { 0x68, 0x70, 0x02, 0x00, 0x00 };
    static const uint8_t kNewClipOff[5]  = { 0x68, 0x50, 0x03, 0x00, 0x00 }; // 848
    static const uint8_t kOrigClipBot[5] = { 0x68, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewClipBot[5]  = { 0x68, 0xC7, 0x01, 0x00, 0x00 }; // 455
    PatchBytes(0x0046B8EF, kOrigClipOn,  kNewClipOn,  5, "Widescreen: MapClip HUD-on=720");
    PatchBytes(0x0046B8F6, kOrigClipOff, kNewClipOff, 5, "Widescreen: MapClip HUD-off=848");
    PatchBytes(0x0046B8FD, kOrigClipBot, kNewClipBot, 5, "Widescreen: MapClip bottom=455");

    // Hook MapBlit (0x46bba6 -> 0x44b2b0) for sub-tile pixel scrolling
    static const uint8_t kOrigMapBlit[5] = { 0xE8, 0x05, 0xF7, 0xFD, 0xFF };
    PatchRelCall(0x0046BBA6, kOrigMapBlit, reinterpret_cast<void*>(&Hook_MapBlit), "SubTileCamera: wrap MapBlit");

    // 5. Unit & effect clip rects (Phase 3b): 488 (0x1e8) -> 696 (0x2b8)
    PatchBytes(0x0046AFC4, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: MapOverlayClip left-max=696");
    static const uint8_t kOrigCmpEdi1e8[6] = { 0x81, 0xFF, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewCmpEdi2b8[6]  = { 0x81, 0xFF, 0xB8, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigMovEdi1e8[5] = { 0xBF, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewMovEdi2b8[5]  = { 0xBF, 0xB8, 0x02, 0x00, 0x00 };
    PatchBytes(0x0046AFE6, kOrigCmpEdi1e8, kNewCmpEdi2b8, 6, "Widescreen: MapOverlayClip right-cmp=696");
    PatchBytes(0x0046AFEE, kOrigMovEdi1e8, kNewMovEdi2b8, 5, "Widescreen: MapOverlayClip right-clamp=696");
    PatchBytes(0x0046CE8A, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: UnitClip0 right=696");
    PatchBytes(0x0046CF1E, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: UnitClip1 right=696");
    PatchBytes(0x0046D389, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: UnitClip2 right=696");
    PatchBytes(0x0046D598, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: RenderOverlay right=696");
    PatchBytes(0x0046D86A, kOrigAdd1e8, kNewAdd2b8, 5, "Widescreen: UnitClip3 right=696");
    static const uint8_t kOrigPush279[5] = { 0x68, 0x79, 0x02, 0x00, 0x00 }; // 633
    static const uint8_t kNewPush349[5]  = { 0x68, 0x49, 0x03, 0x00, 0x00 }; // 841
    PatchBytes(0x0046C6FD, kOrigAdd1e8,  kNewAdd2b8,  5, "Widescreen: MarkerClip1 right=696");
    PatchBytes(0x0046C706, kOrigPush279, kNewPush349, 5, "Widescreen: MarkerClip1 HUD-off=841");
    PatchBytes(0x0046C900, kOrigAdd1e8,  kNewAdd2b8,  5, "Widescreen: MarkerClip2 right=696");
    PatchBytes(0x0046C909, kOrigPush279, kNewPush349, 5, "Widescreen: MarkerClip2 HUD-off=841");
    PatchBytes(0x0046CA14, kOrigAdd1e8,  kNewAdd2b8,  5, "Widescreen: MarkerClip3 right=696");
    PatchBytes(0x0046CA1D, kOrigPush279, kNewPush349, 5, "Widescreen: MarkerClip3 HUD-off=841");
    static const uint8_t kOrigPush1e8[5] = { 0x68, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewPush2b8[5]  = { 0x68, 0xB8, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigPush278[5] = { 0x68, 0x78, 0x02, 0x00, 0x00 };
    static const uint8_t kNewPush348[5]  = { 0x68, 0x48, 0x03, 0x00, 0x00 };
    static const uint8_t kOrigHpCull[5]  = { 0x3D, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewHpCull[5]   = { 0x3D, 0x48, 0x03, 0x00, 0x00 }; // 840 (HUD-on & HUD-off)
    PatchBytes(0x0047A1C4, kOrigHpCull,  kNewHpCull,  5, "Widescreen: UnitHealthbar cull=840");
    PatchBytes(0x0047A1FC, kOrigPush1e8, kNewPush2b8, 5, "Widescreen: UnitClip4 right=696");
    PatchBytes(0x0047A203, kOrigPush278, kNewPush348, 5, "Widescreen: UnitClip4b right=840");

    // 6. Upgrade all 4 incremental scroll helpers (0x46b040..0x46b8cf) to 688px widescreen!
    //    This eliminates scroll FPS hiccups (hardware surface shift + draw only the new strip).
    static const uint8_t kOrigClipSkip[2]  = { 0x75, 0x2B };
    static const uint8_t kNop2[2]          = { 0x90, 0x90 };
    PatchBytes(0x0046B8DF, kOrigClipSkip, kNop2, 2, "Widescreen: always set 696px map clip");

    // ScrollUp (0x46b040): width 480->720 (720+144=864 <= 960 MapSurface, covers 688+23 sub-tile!), height 431->455, chunks +7->+10
    static const uint8_t kOrigAdd1e0Eax[5] = { 0x05, 0xE0, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd2d0Eax[5]  = { 0x05, 0xD0, 0x02, 0x00, 0x00 }; // 720
    static const uint8_t kOrigAdd7[3]      = { 0x83, 0xC0, 0x07 };
    static const uint8_t kNewAdd10[3]      = { 0x83, 0xC0, 0x0A };
    static const uint8_t kOrigH28[8]       = { 0xC7, 0x44, 0x24, 0x28, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewH28[8]        = { 0xC7, 0x44, 0x24, 0x28, 0xC7, 0x01, 0x00, 0x00 };
    static const uint8_t kOrigAdd1af[5]    = { 0x05, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd1c7[5]     = { 0x05, 0xC7, 0x01, 0x00, 0x00 };
    PatchBytes(0x0046B07B, kOrigH28,       kNewH28,       8, "Widescreen: ScrollUp height=455");
    PatchBytes(0x0046B088, kOrigAdd1e0Eax, kNewAdd2d0Eax, 5, "Widescreen: ScrollUp width=720");
    PatchBytes(0x0046B0B0, kOrigAdd1af,    kNewAdd1c7,    5, "Widescreen: ScrollUp srcH=455");
    PatchBytes(0x0046B112, kOrigAdd7,      kNewAdd10,     3, "Widescreen: ScrollUp chunks +10");

    // ScrollDown (0x46b260): width 480->720, height 431->455, chunks +7->+10
    static const uint8_t kOrigAdd1e0Edx[6] = { 0x81, 0xC2, 0xE0, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd2d0Edx[6]  = { 0x81, 0xC2, 0xD0, 0x02, 0x00, 0x00 }; // 720
    static const uint8_t kOrigH38[8]       = { 0xC7, 0x44, 0x24, 0x38, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewH38[8]        = { 0xC7, 0x44, 0x24, 0x38, 0xC7, 0x01, 0x00, 0x00 };
    static const uint8_t kOrigH30[8]       = { 0xC7, 0x44, 0x24, 0x30, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewH30[8]        = { 0xC7, 0x44, 0x24, 0x30, 0xC7, 0x01, 0x00, 0x00 };
    static const uint8_t kOrigPush1af[5]   = { 0x68, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewPush1c7[5]    = { 0x68, 0xC7, 0x01, 0x00, 0x00 };
    PatchBytes(0x0046B291, kOrigAdd1e0Edx, kNewAdd2d0Edx, 6, "Widescreen: ScrollDown width=720");
    PatchBytes(0x0046B2A5, kOrigAdd1af,    kNewAdd1c7,    5, "Widescreen: ScrollDown srcH=455");
    PatchBytes(0x0046B2AE, kOrigH38,       kNewH38,       8, "Widescreen: ScrollDown dstH=455");
    PatchBytes(0x0046B352, kOrigAdd7,      kNewAdd10,     3, "Widescreen: ScrollDown chunks +10");
    PatchBytes(0x0046B387, kOrigH30,       kNewH30,       8, "Widescreen: ScrollDown clipH1=455");
    PatchBytes(0x0046B39C, kOrigPush1af,   kNewPush1c7,   5, "Widescreen: ScrollDown clipH2=455");

    // ScrollLeft (0x46b490): width 488->728 (728-8=720), height 431->455
    static const uint8_t kOrigAdd1e8Edx[6] = { 0x81, 0xC2, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd2d8Edx[6]  = { 0x81, 0xC2, 0xD8, 0x02, 0x00, 0x00 }; // 728
    static const uint8_t kOrigMov1af[5]    = { 0xB8, 0xAF, 0x01, 0x00, 0x00 };
    static const uint8_t kNewMov1c7[5]     = { 0xB8, 0xC7, 0x01, 0x00, 0x00 };
    PatchBytes(0x0046B4CD, kOrigAdd1e8Edx, kNewAdd2d8Edx, 6, "Widescreen: ScrollLeft width=728");
    PatchBytes(0x0046B4E4, kOrigMov1af,    kNewMov1c7,    5, "Widescreen: ScrollLeft height=455");

    // ScrollRight (0x46b6a0): width 488->728, height 431->455, start chunk +4->+5, end chunk +8->+11, clip 480->720
    static const uint8_t kOrigStartChk[3]  = { 0x8D, 0x78, 0x04 };
    static const uint8_t kNewStartChk[3]   = { 0x8D, 0x78, 0x05 };
    static const uint8_t kOrigEndChk[3]    = { 0x83, 0xC0, 0x08 };
    static const uint8_t kNewEndChk[3]     = { 0x83, 0xC0, 0x0B };
    PatchBytes(0x0046B6D1, kOrigAdd1e8Edx, kNewAdd2d8Edx, 6, "Widescreen: ScrollRight width=728");
    PatchBytes(0x0046B6F3, kOrigMov1af,    kNewMov1c7,    5, "Widescreen: ScrollRight height=455");
    PatchBytes(0x0046B73C, kOrigStartChk,  kNewStartChk,  3, "Widescreen: ScrollRight startChunk +5");
    PatchBytes(0x0046B789, kOrigEndChk,    kNewEndChk,    3, "Widescreen: ScrollRight endChunk +11");
    PatchBytes(0x0046B7D1, kOrigAdd1e0Eax, kNewAdd2d0Eax, 5, "Widescreen: ScrollRight clip=720");

    // Map-surface Fog-of-War & static object redraw (0x46bf40): clip right 480->720 & bottom 431->455
    PatchBytes(0x0046BFBD, kOrigAdd1e0Eax, kNewAdd2d0Eax, 5, "Widescreen: FogMapRedraw clip right=720");
    PatchBytes(0x0046BFC5, kOrigPush1af,   kNewPush1c7,   5, "Widescreen: FogMapRedraw clip bottom=455");

    // ScreenToTile (0x46c5c0): minimap bounds 500..628 -> 708..836, tile X 2*(x-500) -> 2*(x-708), battlefield right 488->696
    static const uint8_t kOrigSttMiniL[7]  = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0xF4, 0x01 };
    static const uint8_t kNewSttMiniL[7]   = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0xC4, 0x02 };
    static const uint8_t kOrigSttMiniR[7]  = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0x74, 0x02 };
    static const uint8_t kNewSttMiniR[7]   = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0x44, 0x03 };
    static const uint8_t kOrigSttMiniX[7]  = { 0x8D, 0x04, 0x45, 0x18, 0xFC, 0xFF, 0xFF }; // lea eax, [2*eax - 1000]
    static const uint8_t kNewSttMiniX[7]   = { 0x8D, 0x04, 0x45, 0x78, 0xFA, 0xFF, 0xFF }; // lea eax, [2*eax - 1416]
    static const uint8_t kOrigAdd1e8Ecx[6] = { 0x81, 0xC1, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewAdd2b8Ecx[6]  = { 0x81, 0xC1, 0xB8, 0x02, 0x00, 0x00 };
    PatchBytes(0x0046C5EA, kOrigSttMiniL,  kNewSttMiniL,  7, "Widescreen: ScreenToTile minimap left=708");
    PatchBytes(0x0046C5F3, kOrigSttMiniR,  kNewSttMiniR,  7, "Widescreen: ScreenToTile minimap right=836");
    PatchBytes(0x0046C618, kOrigSttMiniX,  kNewSttMiniX,  7, "Widescreen: ScreenToTile minimap tileX -1416");
    PatchBytes(0x0046C647, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: ScreenToTile right=696");

    // DrawEntityQueueItem (0x479b70): 6 entity/building/effect right-edge clip bounds (488 -> 696, HUD-off 632 -> 840)
    PatchBytes(0x00479C6C, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip1 right=696");
    PatchBytes(0x00479D02, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip2 right=696");
    PatchBytes(0x00479DF7, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip3 right=696");
    PatchBytes(0x00479E8A, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip4 right=696");
    PatchBytes(0x00479F6B, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip5 right=696");
    PatchBytes(0x00479FCE, kOrigAdd1e8Ecx, kNewAdd2b8Ecx, 6, "Widescreen: EntityQueueClip6 right=696");

    // 7. Map chunk loop horizontal count (+7 -> +10), GetMaxCamX (-20 -> -29), MinimapCamClamp (-20 -> -29)
    //    29 tiles * 24px = 696px >= 688px viewport, eliminating the right-edge seam completely!
    static const uint8_t kOrigChunks[3] = { 0x83, 0xC0, 0x07 };
    static const uint8_t kNewChunks[3]  = { 0x83, 0xC0, 0x0A };
    PatchBytes(0x0046B937, kOrigChunks, kNewChunks, 3, "Widescreen: ChunkLoopX +10");

    static const uint8_t kOrigMaxX[3] = { 0x83, 0xE8, 0x14 };
    static const uint8_t kNewMaxX[3]  = { 0x83, 0xE8, 0x1D };
    PatchBytes(0x0046DC17, kOrigMaxX, kNewMaxX, 3, "Widescreen: GetMaxCamX -29");

    // CenterCameraOnUnit (0x479110): center offset -12 -> -14 tiles, clamp mapW-20 -> mapW-29
    static const uint8_t kOrigCenterOff[3] = { 0x83, 0xEA, 0x0C };
    static const uint8_t kNewCenterOff[3]  = { 0x83, 0xEA, 0x0E };
    PatchBytes(0x00479126, kOrigCenterOff, kNewCenterOff, 3, "Widescreen: CenterCameraOnUnit offset -14");
    PatchBytes(0x0047912F, kOrigMaxX,      kNewMaxX,      3, "Widescreen: CenterCameraOnUnit maxX -29");

    static const uint8_t kOrigMiniMaxX[3] = { 0x83, 0xE9, 0x14 };
    static const uint8_t kNewMiniMaxX[3]  = { 0x83, 0xE9, 0x1D };
    PatchBytes(0x0046DE81, kOrigMiniMaxX, kNewMiniMaxX, 3, "Widescreen: MinimapCamMaxX -29");

    // Clamp camX & chunkX inside DrawMap (0x46b8d0) so mission-start script camera never exceeds maxCamX
    static const uint8_t kOrigDrawMap[7] = { 0x8B, 0x44, 0x24, 0x04, 0x83, 0xEC, 0x1C };
    InstallDetour(0x0046B8D0, kOrigDrawMap, 7, reinterpret_cast<void*>(&Hook_DrawMap),
                  reinterpret_cast<void**>(&g_trampDrawMap), "Widescreen: detour DrawMap (clamp camX)");

    // 7. Horizontal entity & map culling bounds (+24/+25/+28 -> +36 tiles, covers 29 HUD-on & 35 HUD-off + overhang)
    static const uint8_t kOrigCull1[3]  = { 0x83, 0xC1, 0x18 }; // add ecx, 24
    static const uint8_t kNewCull1[3]   = { 0x83, 0xC1, 0x24 }; // add ecx, 36
    static const uint8_t kOrigCull2[3]  = { 0x83, 0xC0, 0x18 }; // add eax, 24
    static const uint8_t kNewCull2[3]   = { 0x83, 0xC0, 0x24 }; // add eax, 36
    static const uint8_t kOrigCull3[3]  = { 0x83, 0xC0, 0x1C }; // add eax, 28
    static const uint8_t kNewCull3[3]   = { 0x83, 0xC0, 0x24 }; // add eax, 36
    static const uint8_t kOrigCull6[3]  = { 0x83, 0xC5, 0x19 }; // add ebp, 25 (PopulateEntities unit X)
    static const uint8_t kNewCull6[3]   = { 0x83, 0xC5, 0x24 }; // add ebp, 36
    static const uint8_t kOrigCull7[3]  = { 0x83, 0xC0, 0x19 }; // add eax, 25 (PopulateEntities unit X path 2)
    static const uint8_t kNewCull7[3]   = { 0x83, 0xC0, 0x24 }; // add eax, 36
    static const uint8_t kOrigCull8[3]  = { 0x8D, 0x47, 0x1C }; // lea eax, [edi+28] (RenderFrame effect/unit X)
    static const uint8_t kNewCull8[3]   = { 0x8D, 0x47, 0x24 }; // lea eax, [edi+36]
    static const uint8_t kOrigCull9[3]  = { 0x8D, 0x46, 0x1C }; // lea eax, [esi+28] (Overlay/effect X)
    static const uint8_t kNewCull9[3]   = { 0x8D, 0x46, 0x24 }; // lea eax, [esi+36]
    static const uint8_t kOrigCull11[3] = { 0x83, 0xC6, 0x1C }; // add esi, 28 (Map tile redraw end X)
    static const uint8_t kNewCull11[3]  = { 0x83, 0xC6, 0x24 }; // add esi, 36
    PatchBytes(0x0040D299, kOrigCull1,  kNewCull1,  3, "Widescreen: UnitCull1 +36");
    PatchBytes(0x0040D36B, kOrigCull2,  kNewCull2,  3, "Widescreen: UnitCull2 +36");
    PatchBytes(0x0049DC38, kOrigCull3,  kNewCull3,  3, "Widescreen: UnitCull3 +36");
    PatchBytes(0x0049DC8B, kOrigCull3,  kNewCull3,  3, "Widescreen: UnitCull4 +36");
    PatchBytes(0x004A6FAD, kOrigCull3,  kNewCull3,  3, "Widescreen: UnitCull5 +36");
    PatchBytes(0x0040D9CA, kOrigCull6,  kNewCull6,  3, "Widescreen: UnitCull6 (PopulateEntities) +36");
    PatchBytes(0x0040DA6F, kOrigCull7,  kNewCull7,  3, "Widescreen: UnitCull7 (PopulateEntities2) +36");
    PatchBytes(0x0046D40E, kOrigCull8,  kNewCull8,  3, "Widescreen: UnitCull8 (RenderFrame) +36");
    PatchBytes(0x00478A26, kOrigCull9,  kNewCull9,  3, "Widescreen: UnitCull9 (Overlay) +36");
    PatchBytes(0x00481903, kOrigCull2,  kNewCull2,  3, "Widescreen: UnitCull10 (IsUnitOnScreen) +36");
    PatchBytes(0x0046BF69, kOrigCull11, kNewCull11, 3, "Widescreen: MapTileCullX +36");

    // Static map objects / Fog-of-War remembered objects (0x4a36e0, 0x4a3971),
    // tile overlay loop (0x439cea, 0x439d81), and positional SFX horizontal culling (0x450xxx): +24 -> +36 tiles
    static const uint8_t kOrigLeaEcx18[3] = { 0x8D, 0x41, 0x18 }; // lea eax, [ecx+24]
    static const uint8_t kNewLeaEcx24[3]  = { 0x8D, 0x41, 0x24 }; // lea eax, [ecx+36]
    static const uint8_t kOrigLeaEdx18[3] = { 0x8D, 0x4A, 0x18 }; // lea ecx, [edx+24]
    static const uint8_t kNewLeaEdx24[3]  = { 0x8D, 0x4A, 0x24 }; // lea ecx, [edx+36]
    PatchBytes(0x004A36E0, kOrigLeaEcx18, kNewLeaEcx24, 3, "Widescreen: FogObjCullX1 +36");
    PatchBytes(0x004A3971, kOrigLeaEcx18, kNewLeaEcx24, 3, "Widescreen: FogObjCullX2 +36");
    PatchBytes(0x00439CEA, kOrigLeaEcx18, kNewLeaEcx24, 3, "Widescreen: TileOverlayCullX1 +36");
    PatchBytes(0x00439D81, kOrigLeaEcx18, kNewLeaEcx24, 3, "Widescreen: TileOverlayCullX2 +36");
    PatchBytes(0x00450171, kOrigLeaEdx18, kNewLeaEdx24, 3, "Widescreen: SfxCullX1 +36");
    PatchBytes(0x004502DB, kOrigLeaEdx18, kNewLeaEdx24, 3, "Widescreen: SfxCullX2 +36");
    PatchBytes(0x00450878, kOrigLeaEdx18, kNewLeaEdx24, 3, "Widescreen: SfxCullX3 +36");
    PatchBytes(0x00450982, kOrigLeaEdx18, kNewLeaEdx24, 3, "Widescreen: SfxCullX4 +36");

    // Fog of War clip-rect right (0x46c410: 488 -> 696 / 840) & X-tile loop end (0x46c42c: +24 -> +36 tiles)
    static const uint8_t kOrigFogClip[5] = { 0x05, 0xE8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewFogClip[5]  = { 0x05, 0xB8, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigFogW[3]    = { 0x83, 0xC0, 0x18 };
    static const uint8_t kNewFogW[3]     = { 0x83, 0xC0, 0x24 };
    PatchBytes(0x0046C410, kOrigFogClip, kNewFogClip, 5, "Widescreen: FogOfWar clip right=696");
    PatchBytes(0x0046C42C, kOrigFogW,    kNewFogW,    3, "Widescreen: FogOfWar width +36 tiles");

    // 8. Minimap destination rect & green camera box (+208px right: 500..628 -> 708..836)
    static const uint8_t kOrigMiniL[8] = { 0xC7, 0x44, 0x24, 0x10, 0xF4, 0x01, 0x00, 0x00 };
    static const uint8_t kNewMiniL[8]  = { 0xC7, 0x44, 0x24, 0x10, 0xC4, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigMiniR[8] = { 0xC7, 0x44, 0x24, 0x18, 0x74, 0x02, 0x00, 0x00 };
    static const uint8_t kNewMiniR[8]  = { 0xC7, 0x44, 0x24, 0x18, 0x44, 0x03, 0x00, 0x00 };
    PatchBytes(0x0046ADB3, kOrigMiniL, kNewMiniL, 8, "Widescreen: Minimap left=708");
    PatchBytes(0x0046ADC3, kOrigMiniR, kNewMiniR, 8, "Widescreen: Minimap right=836");

    static const uint8_t kOrigBoxL1[6] = { 0x8D, 0x82, 0xF3, 0x01, 0x00, 0x00 };
    static const uint8_t kNewBoxL1[6]  = { 0x8D, 0x82, 0xC3, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigBoxL2[5] = { 0x3D, 0xF4, 0x01, 0x00, 0x00 };
    static const uint8_t kNewBoxL2[5]  = { 0x3D, 0xC4, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigBoxL3[5] = { 0xB8, 0xF4, 0x01, 0x00, 0x00 };
    static const uint8_t kNewBoxL3[5]  = { 0xB8, 0xC4, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigBoxR1[6] = { 0x81, 0xC2, 0x08, 0x02, 0x00, 0x00 };
    static const uint8_t kNewBoxR1[6]  = { 0x81, 0xC2, 0xE1, 0x02, 0x00, 0x00 }; // 708 + 29 tiles
    static const uint8_t kOrigBoxR2[6] = { 0x81, 0xFA, 0x73, 0x02, 0x00, 0x00 };
    static const uint8_t kNewBoxR2[6]  = { 0x81, 0xFA, 0x43, 0x03, 0x00, 0x00 };
    static const uint8_t kOrigBoxR3[5] = { 0xBA, 0x73, 0x02, 0x00, 0x00 };
    static const uint8_t kNewBoxR3[5]  = { 0xBA, 0x43, 0x03, 0x00, 0x00 };
    PatchBytes(0x0046AE3A, kOrigBoxL1, kNewBoxL1, 6, "Widescreen: MinimapBox left");
    PatchBytes(0x0046AE40, kOrigBoxL2, kNewBoxL2, 5, "Widescreen: MinimapBox cmp left");
    PatchBytes(0x0046AE47, kOrigBoxL3, kNewBoxL3, 5, "Widescreen: MinimapBox clamp left");
    PatchBytes(0x0046AE68, kOrigBoxR1, kNewBoxR1, 6, "Widescreen: MinimapBox right (+29)");
    PatchBytes(0x0046AE72, kOrigBoxR2, kNewBoxR2, 6, "Widescreen: MinimapBox cmp right");
    PatchBytes(0x0046AE7A, kOrigBoxR3, kNewBoxR3, 5, "Widescreen: MinimapBox clamp right");

    // Minimap unit/building dot queue (0x46ae2c -> 0x47da40), camera box (0x46aea8 -> 0x44d3b0), and queue primitives
    static const uint8_t kOrigMiniQueue[5] = { 0xE8, 0x0F, 0x2C, 0x01, 0x00 };
    static const uint8_t kOrigMiniBox[5]   = { 0xE8, 0x03, 0x25, 0xFE, 0xFF };
    static const uint8_t kOrigMiniFill[5]  = { 0xE8, 0x19, 0x30, 0xFD, 0xFF };
    static const uint8_t kOrigMiniRect[5]  = { 0xE8, 0xE9, 0x30, 0xFD, 0xFF };
    static const uint8_t kOrigMiniPix[5]   = { 0xE8, 0x18, 0x32, 0xFD, 0xFF };
    PatchRelCall(0x0046AE2C, kOrigMiniQueue, reinterpret_cast<void*>(&Hook_FlushMinimapQueue), "Widescreen: wrap MinimapQueue");
    PatchRelCall(0x0046AEA8, kOrigMiniBox,   reinterpret_cast<void*>(&Hook_MinimapCamBox),     "Widescreen: wrap MinimapCamBox clip");
    PatchRelCall(0x0047A192, kOrigMiniFill,  reinterpret_cast<void*>(&Hook_MiniFill),          "Widescreen: shift MinimapFill (+208)");
    PatchRelCall(0x0047A2C2, kOrigMiniRect,  reinterpret_cast<void*>(&Hook_MiniRect),          "Widescreen: shift MinimapRect (+208)");
    PatchRelCall(0x0047A2E3, kOrigMiniPix,   reinterpret_cast<void*>(&Hook_MiniPixel),         "Widescreen: shift MinimapPixel (+208)");

    // 9. Present hook (center 640x480 menu/briefing screens) + MainWndProc hook (mouse -104px)
    // 44cef0: 83 ec 04 (3 bytes) + 44cef3: c7 05 78 c4 4d 00 01 00 00 00 (10 bytes) = 13 bytes
    static const uint8_t kOrigPresent[13] = {
        0x83, 0xEC, 0x04,
        0xC7, 0x05, 0x78, 0xC4, 0x4D, 0x00, 0x01, 0x00, 0x00, 0x00
    };
    InstallDetour(0x0044CEF0, kOrigPresent, 13, reinterpret_cast<void*>(&Hook_Present),
                  reinterpret_cast<void**>(&g_trampPresent), "Widescreen: detour Present (center menus)");

    // Wrap pre-flip software cursor draw (0x44cf00 -> 0x44c360) for clean menu centering
    static const uint8_t kOrigPreFlip[5] = { 0xE8, 0x5B, 0xF4, 0xFF, 0xFF };
    PatchRelCall(0x0044CF00, kOrigPreFlip, reinterpret_cast<void*>(&Hook_PreFlipCursor), "Widescreen: wrap PreFlipCursor (center menus)");

    // Eliminate black flash when closing Esc in-game menu:
    // NOP both the black FillRect(0,0,640,480,0) clears (0x4861b1, 0x4861ce) AND their Present() calls!
    static const uint8_t kOrigEscClr1[5]  = { 0xE8, 0x4A, 0x6F, 0xFC, 0xFF };
    static const uint8_t kOrigEscFlip1[5] = { 0xE8, 0x32, 0x6D, 0xFC, 0xFF };
    static const uint8_t kOrigEscClr2[5]  = { 0xE8, 0x2D, 0x6F, 0xFC, 0xFF };
    static const uint8_t kOrigEscFlip2[5] = { 0xE8, 0x15, 0x6D, 0xFC, 0xFF };
    static const uint8_t kNop5[5]         = { 0x90, 0x90, 0x90, 0x90, 0x90 };
    PatchBytes(0x004861B1, kOrigEscClr1,  kNop5, 5, "Polish: eliminate Esc-close black clear 1");
    PatchBytes(0x004861B9, kOrigEscFlip1, kNop5, 5, "Polish: eliminate Esc-close black flash 1");
    PatchBytes(0x004861CE, kOrigEscClr2,  kNop5, 5, "Polish: eliminate Esc-close black clear 2");
    PatchBytes(0x004861D6, kOrigEscFlip2, kNop5, 5, "Polish: eliminate Esc-close black flash 2");

    // Detour DrawSoftwareCursor (0x44c1d0: 56 a0 e0 c0 4d 00 = 6 bytes) to fix menu primary cursor & scroll jitter
    // Skip when HardwareCursor=1 since patches.cpp disables DrawSoftwareCursor (0xC3) in that mode.
    if (!g_config.hardwareCursor) {
        static const uint8_t kOrigDrawCur[6] = { 0x56, 0xA0, 0xE0, 0xC0, 0x4D, 0x00 };
        InstallDetour(0x0044C1D0, kOrigDrawCur, 6, reinterpret_cast<void*>(&Hook_DrawCursor),
                      reinterpret_cast<void**>(&g_trampDrawCursor), "Widescreen: detour DrawSoftwareCursor");
    }

    // Detour DrawEntityQueueItem (0x479b70: 0f bf 44 24 04 83 ec 14 = 8 bytes) for 60-FPS unit interpolation
    if (g_config.interpolate60Fps) {
        static const uint8_t kOrigDrawEnt[8] = { 0x0F, 0xBF, 0x44, 0x24, 0x04, 0x83, 0xEC, 0x14 };
        InstallDetour(0x00479B70, kOrigDrawEnt, 8, reinterpret_cast<void*>(&Hook_DrawEntityItem),
                      reinterpret_cast<void**>(&g_trampDrawEntityItem), "60FPS: detour DrawEntityQueueItem");
    }

    // 44dab0: 83 ec 40 53 56 57 55 (7 bytes)
    static const uint8_t kOrigWndProc[7] = { 0x83, 0xEC, 0x40, 0x53, 0x56, 0x57, 0x55 };
    InstallDetour(0x0044DAB0, kOrigWndProc, 7, reinterpret_cast<void*>(&Hook_MainWndProc),
                  reinterpret_cast<void**>(&g_trampMainWndProc), "Widescreen: detour MainWndProc (menu mouse)");

    // 10. HUD relocation hooks (SetClipRect, DrawSprite, DrawSpriteEx, FillRect, and 3 HUD draw calls)
    static const uint8_t kOrigSetClip[6] = { 0x8B, 0x4C, 0x24, 0x14, 0x85, 0xC9 };
    static const uint8_t kOrigDrawSpr[7] = { 0x6A, 0x00, 0xA1, 0xEC, 0xDC, 0x8C, 0x00 };
    static const uint8_t kOrigFill[8]    = { 0x8B, 0x44, 0x24, 0x04, 0x8B, 0x54, 0x24, 0x08 };
    static const uint8_t kOrigDrawEx[5]  = { 0x83, 0xEC, 0x20, 0x53, 0x56 };
    InstallDetour(0x0044D570, kOrigSetClip, 6, reinterpret_cast<void*>(&Hook_SetClipRect),
                  reinterpret_cast<void**>(&g_trampSetClipRect), "Widescreen: detour SetClipRect");
    InstallDetour(0x0044BE50, kOrigDrawSpr, 7, reinterpret_cast<void*>(&Hook_DrawSprite),
                  reinterpret_cast<void**>(&g_trampDrawSprite), "Widescreen: detour DrawSprite");
    InstallDetour(0x0044D100, kOrigFill, 8, reinterpret_cast<void*>(&Hook_FillRect),
                  reinterpret_cast<void**>(&g_trampFillRect), "Widescreen: detour FillRect");
    InstallDetour(0x0044BA30, kOrigDrawEx, 5, reinterpret_cast<void*>(&Hook_DrawSpriteEx),
                  reinterpret_cast<void**>(&g_trampDrawSpriteEx), "Widescreen: detour DrawSpriteEx");

    static const uint8_t kOrigHud1[5] = { 0xE8, 0x1B, 0xB9, 0xFF, 0xFF };
    static const uint8_t kOrigHud2[5] = { 0xE8, 0xD6, 0xC1, 0xFF, 0xFF };
    static const uint8_t kOrigHud3[5] = { 0xE8, 0xB8, 0xE7, 0xFF, 0xFF };
    PatchRelCall(0x0046AB40, kOrigHud1, reinterpret_cast<void*>(&Hook_DrawHud1), "Widescreen: wrap DrawHud1");
    PatchRelCall(0x0046AB45, kOrigHud2, reinterpret_cast<void*>(&Hook_DrawHud2), "Widescreen: wrap DrawHud2");
    PatchRelCall(0x0046AB83, kOrigHud3, reinterpret_cast<void*>(&Hook_DrawHud3), "Widescreen: wrap DrawHud3");

    // 11. In-game mouse bounds (drag-box, hover cursor, left/right-click orders): 488 (0x1e8) -> 696 (0x2b8)
    static const uint8_t kOrigPreviewCmp[9]  = { 0x66, 0x81, 0x3D, 0xD0, 0x67, 0x4C, 0x00, 0xE8, 0x01 };
    static const uint8_t kNewPreviewCmp[9]   = { 0x66, 0x81, 0x3D, 0xD0, 0x67, 0x4C, 0x00, 0xB8, 0x02 };
    static const uint8_t kOrigCmpEsp10[7]    = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0xE8, 0x01 };
    static const uint8_t kNewCmpEsp10[7]     = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0xB8, 0x02 };
    static const uint8_t kOrigClickCmp[7]    = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0xE8, 0x01 };
    static const uint8_t kNewClickCmp[7]     = { 0x66, 0x81, 0x7C, 0x24, 0x08, 0xB8, 0x02 };
    static const uint8_t kOrigCmpEsp1c[7]    = { 0x66, 0x81, 0x7C, 0x24, 0x1C, 0xE8, 0x01 };
    static const uint8_t kNewCmpEsp1c[7]     = { 0x66, 0x81, 0x7C, 0x24, 0x1C, 0xB8, 0x02 };

    // Drag-selection box (ds:0x5c6d08) right clamp: 0x1f8 (504) -> 0x2b8 (696)
    static const uint8_t kOrigBoxCmp[4]  = { 0x66, 0x3D, 0xF8, 0x01 };
    static const uint8_t kNewBoxCmp[4]   = { 0x66, 0x3D, 0xB8, 0x02 };
    static const uint8_t kOrigBoxMov[4]  = { 0x66, 0xB8, 0xF8, 0x01 };
    static const uint8_t kNewBoxMov[4]   = { 0x66, 0xB8, 0xB8, 0x02 };
    static const uint8_t kOrigBoxAdd[5]  = { 0x05, 0xF8, 0x01, 0x00, 0x00 };
    static const uint8_t kNewBoxAdd[5]   = { 0x05, 0xB8, 0x02, 0x00, 0x00 };
    PatchBytes(0x0046E72C, kOrigBoxCmp, kNewBoxCmp, 4, "Widescreen: SelectBox cmp right=696");
    PatchBytes(0x0046E732, kOrigBoxMov, kNewBoxMov, 4, "Widescreen: SelectBox mov right=696");
    PatchBytes(0x0046E85E, kOrigBoxAdd, kNewBoxAdd, 5, "Widescreen: SelectBox add right=696");

    // Drag-selection box start-X guards (0x46d509 draw, 0x4730cc LButtonUp): 0x1f4 (500) -> 0x2b8 (696)
    static const uint8_t kOrigBoxStart[9] = { 0x66, 0x81, 0x3D, 0xC8, 0x67, 0x4C, 0x00, 0xF4, 0x01 };
    static const uint8_t kNewBoxStart[9]  = { 0x66, 0x81, 0x3D, 0xC8, 0x67, 0x4C, 0x00, 0xB8, 0x02 };
    PatchBytes(0x0046D509, kOrigBoxStart, kNewBoxStart, 9, "Widescreen: SelectBox startX=696");
    PatchBytes(0x004730CC, kOrigBoxStart, kNewBoxStart, 9, "Widescreen: LButtonUp SelectBox startX=696");

    // IsPointInMinimap (0x474080): 500..628 -> 708..836 so LButtonDown routes minimap clicks to camera jump instead of HudClick
    static const uint8_t kOrigInMiniL[4] = { 0x66, 0x3D, 0xF4, 0x01 };
    static const uint8_t kNewInMiniL[4]  = { 0x66, 0x3D, 0xC4, 0x02 };
    static const uint8_t kOrigInMiniR[4] = { 0x66, 0x3D, 0x74, 0x02 };
    static const uint8_t kNewInMiniR[4]  = { 0x66, 0x3D, 0x44, 0x03 };
    PatchBytes(0x0047408E, kOrigInMiniL, kNewInMiniL, 4, "Widescreen: IsPointInMinimap left=708");
    PatchBytes(0x00474094, kOrigInMiniR, kNewInMiniR, 4, "Widescreen: IsPointInMinimap right=836");

    // Right-edge mouse scroll trigger (0x46df29): 638 (0x27e) -> 846 (0x34e)
    // Plus minimap drag-scroll box (0x46de27..0x46de70): 500..628 -> 708..836
    static const uint8_t kOrigEdgeR[7]     = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0x7E, 0x02 };
    static const uint8_t kNewEdgeR[7]      = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0x4E, 0x03 };
    static const uint8_t kOrigMiniDragL[5] = { 0xB8, 0xF4, 0x01, 0x00, 0x00 };
    static const uint8_t kNewMiniDragL[5]  = { 0xB8, 0xC4, 0x02, 0x00, 0x00 };
    static const uint8_t kOrigMiniDragR[7] = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0x74, 0x02 };
    static const uint8_t kNewMiniDragR[7]  = { 0x66, 0x81, 0x7C, 0x24, 0x10, 0x44, 0x03 };
    static const uint8_t kOrigMiniDragS[5] = { 0x2D, 0x00, 0x02, 0x00, 0x00 };
    static const uint8_t kNewMiniDragS[5]  = { 0x2D, 0xD0, 0x02, 0x00, 0x00 };
    PatchBytes(0x0046DF29, kOrigEdgeR,     kNewEdgeR,     7, "Widescreen: RightEdgeScroll=846");
    PatchBytes(0x0046DE27, kOrigMiniDragL, kNewMiniDragL, 5, "Widescreen: MinimapDrag left=708");
    PatchBytes(0x0046DE44, kOrigMiniDragR, kNewMiniDragR, 7, "Widescreen: MinimapDrag right=836");
    PatchBytes(0x0046DE70, kOrigMiniDragS, kNewMiniDragS, 5, "Widescreen: MinimapDrag sub=720");

    // Backspace "Select All Visible Units" (0x44739a): right bound 488 (0x1e8) -> 696 (0x2b8)
    static const uint8_t kOrigSelAllR[7] = { 0x66, 0xC7, 0x44, 0x24, 0x08, 0xE8, 0x01 };
    static const uint8_t kNewSelAllR[7]  = { 0x66, 0xC7, 0x44, 0x24, 0x08, 0xB8, 0x02 };
    PatchBytes(0x0044739A, kOrigSelAllR, kNewSelAllR, 7, "Widescreen: Backspace SelectAll right=696");

    PatchBytes(0x0046E6BB, kOrigPreviewCmp, kNewPreviewCmp, 9, "Widescreen: BuildPreview right=696");
    PatchBytes(0x0046E929, kOrigCmpEsp10,   kNewCmpEsp10,   7, "Widescreen: HoverCursor right=696");
    PatchBytes(0x0046FFB8, kOrigAdd1e8,     kNewAdd2b8,     5, "Widescreen: DragBox right=696");
    PatchBytes(0x0047310B, kOrigCmpEsp10,   kNewCmpEsp10,   7, "Widescreen: LButtonUp HUD split=696");
    PatchBytes(0x0047314F, kOrigCmpEsp10,   kNewCmpEsp10,   7, "Widescreen: LButtonUp map order1=696");
    PatchBytes(0x00473251, kOrigCmpEsp10,   kNewCmpEsp10,   7, "Widescreen: LButtonUp map order2=696");
    PatchBytes(0x0047414B, kOrigClickCmp,   kNewClickCmp,   7, "Widescreen: LButtonDown split=696");
    PatchBytes(0x0047478A, kOrigCmpEsp1c,   kNewCmpEsp1c,   7, "Widescreen: RButton map order=696");

    static const uint8_t kOrigHudClick[5]  = { 0xE8, 0x0D, 0xD4, 0xFF, 0xFF };
    static const uint8_t kOrigHudM2a[5]    = { 0xE8, 0x58, 0xDD, 0xFF, 0xFF };
    static const uint8_t kOrigHudM2b[5]    = { 0xE8, 0xE1, 0xC6, 0xFF, 0xFF };
    static const uint8_t kOrigHudUp[5]     = { 0xE8, 0xB2, 0xDE, 0xFF, 0xFF };
    PatchRelCall(0x0047415E, kOrigHudClick, reinterpret_cast<void*>(&Hook_HudClick),     "Widescreen: wrap HudClick (-208)");
    PatchRelCall(0x00473123, kOrigHudM2a,   reinterpret_cast<void*>(&Hook_HudMouse2),    "Widescreen: wrap LBtnUp HUD (-208)");
    PatchRelCall(0x0047479A, kOrigHudM2b,   reinterpret_cast<void*>(&Hook_HudMouse2),    "Widescreen: wrap RBtn HUD (-208)");
    PatchRelCall(0x00474049, kOrigHudUp,    reinterpret_cast<void*>(&Hook_HudLButtonUp), "Widescreen: wrap LBtnUp sidebar (-208)");

    // HUD hover tooltips / status-bar help (0x46abd9..0x46abfc): split 488->696 & wrap UpdateHudTooltip (-208)
    static const uint8_t kOrigTipCmp[7]   = { 0x66, 0x81, 0x7C, 0x24, 0x0C, 0xE8, 0x01 };
    static const uint8_t kNewTipCmp[7]    = { 0x66, 0x81, 0x7C, 0x24, 0x0C, 0xB8, 0x02 };
    static const uint8_t kOrigTipCall[5]  = { 0xE8, 0x6F, 0xC3, 0xFE, 0xFF };
    PatchBytes(0x0046ABD9, kOrigTipCmp, kNewTipCmp, 7, "Widescreen: HudTooltip split=696");
    PatchRelCall(0x0046ABFC, kOrigTipCall, reinterpret_cast<void*>(&Hook_UpdateHudTooltip), "Widescreen: wrap HudTooltip (-208)");

    // Right-click on top-right unit portrait (0x476ab4, 0x476abd): 537..590 -> 745..798 (+208)
    static const uint8_t kOrigPortL[7] = { 0x66, 0x81, 0x7C, 0x24, 0x00, 0x19, 0x02 };
    static const uint8_t kNewPortL[7]  = { 0x66, 0x81, 0x7C, 0x24, 0x00, 0xE9, 0x02 };
    static const uint8_t kOrigPortR[7] = { 0x66, 0x81, 0x7C, 0x24, 0x00, 0x4E, 0x02 };
    static const uint8_t kNewPortR[7]  = { 0x66, 0x81, 0x7C, 0x24, 0x00, 0x1E, 0x03 };
    PatchBytes(0x00476AB4, kOrigPortL, kNewPortL, 7, "Widescreen: RBtn Portrait left=745");
    PatchBytes(0x00476ABD, kOrigPortR, kNewPortR, 7, "Widescreen: RBtn Portrait right=798");
}

} // namespace ww2
