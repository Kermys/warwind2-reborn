#include "ww2reborn.h"

#include <cstdio>
#include <cstdarg>
#include <cstring>

namespace ww2 {

Config g_config;
char g_gameDir[MAX_PATH] = {};
static FILE* g_logFile = nullptr;
static CRITICAL_SECTION g_logCs;
static bool g_logCsInit = false;

void InitLogger(const char* dir) {
    if (!g_config.enableLogging) return;
    if (!g_logCsInit) {
        InitializeCriticalSection(&g_logCs);
        g_logCsInit = true;
    }
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s\\ww2reborn.log", dir);
    g_logFile = fopen(path, "w");
    if (g_logFile) {
        Log("============================================");
        Log("War Wind II: Reborn v0.1 initialized");
        Log("============================================");
    }
}

void CloseLogger() {
    if (g_logFile) {
        Log("War Wind II: Reborn shutting down.");
        fclose(g_logFile);
        g_logFile = nullptr;
    }
    if (g_logCsInit) {
        DeleteCriticalSection(&g_logCs);
        g_logCsInit = false;
    }
}

void Log(const char* fmt, ...) {
    if (!g_logFile) return;
    EnterCriticalSection(&g_logCs);
    va_list args;
    va_start(args, fmt);
    vfprintf(g_logFile, fmt, args);
    fprintf(g_logFile, "\n");
    fflush(g_logFile);
    va_end(args);
    LeaveCriticalSection(&g_logCs);
}

static uint32_t ParseHotkey(const char* str, uint32_t fallback) {
    if (!str || !*str) return fallback;
    // Trim leading/trailing whitespace
    while (*str == ' ' || *str == '\t') ++str;
    char buf[32];
    size_t len = 0;
    while (str[len] && str[len] != ' ' && str[len] != '\t' && str[len] != ';' && len + 1 < sizeof(buf)) {
        char c = str[len];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        buf[len++] = c;
    }
    buf[len] = '\0';
    if (len == 0) return fallback;

    if (strcmp(buf, "NONE") == 0 || strcmp(buf, "OFF") == 0 || strcmp(buf, "DISABLED") == 0) return 0;
    if (len == 1) {
        if ((buf[0] >= 'A' && buf[0] <= 'Z') || (buf[0] >= '0' && buf[0] <= '9')) {
            return static_cast<uint32_t>(buf[0]);
        }
        switch (buf[0]) {
            case ',': return VK_OEM_COMMA;
            case '.': return VK_OEM_PERIOD;
            case '-': return VK_OEM_MINUS;
            case '+': case '=': return VK_OEM_PLUS;
            case '/': return VK_OEM_2;
            case ';': return VK_OEM_1;
            case '`': case '~': return VK_OEM_3;
            default: break;
        }
    }
    if (strcmp(buf, "SPACE") == 0 || strcmp(buf, "SPACEBAR") == 0) return VK_SPACE;
    if (strcmp(buf, "TAB") == 0) return VK_TAB;
    if (strcmp(buf, "PAUSE") == 0) return VK_PAUSE;
    if (strcmp(buf, "ENTER") == 0 || strcmp(buf, "RETURN") == 0) return VK_RETURN;
    if (strcmp(buf, "BACKSPACE") == 0 || strcmp(buf, "BS") == 0) return VK_BACK;
    if (strcmp(buf, "INSERT") == 0 || strcmp(buf, "INS") == 0) return VK_INSERT;
    if (strcmp(buf, "DELETE") == 0 || strcmp(buf, "DEL") == 0) return VK_DELETE;
    if (strcmp(buf, "HOME") == 0) return VK_HOME;
    if (strcmp(buf, "END") == 0) return VK_END;
    if (strcmp(buf, "PGUP") == 0 || strcmp(buf, "PAGEUP") == 0) return VK_PRIOR;
    if (strcmp(buf, "PGDN") == 0 || strcmp(buf, "PAGEDOWN") == 0) return VK_NEXT;
    if (strcmp(buf, "UP") == 0) return VK_UP;
    if (strcmp(buf, "DOWN") == 0) return VK_DOWN;
    if (strcmp(buf, "LEFT") == 0) return VK_LEFT;
    if (strcmp(buf, "RIGHT") == 0) return VK_RIGHT;
    if (strcmp(buf, "TILDE") == 0 || strcmp(buf, "GRAVE") == 0) return VK_OEM_3;
    if (buf[0] == 'F' && len >= 2 && len <= 3) {
        int n = 0;
        bool ok = true;
        for (size_t i = 1; i < len; ++i) {
            if (buf[i] < '0' || buf[i] > '9') { ok = false; break; }
            n = n * 10 + (buf[i] - '0');
        }
        if (ok && n >= 1 && n <= 12) return static_cast<uint32_t>(VK_F1 + (n - 1));
    }
    if (buf[0] == '0' && buf[1] == 'X' && len >= 3) {
        unsigned val = 0;
        if (sscanf(buf + 2, "%x", &val) == 1 && val <= 0xFF) return val;
    }
    return fallback;
}

static uint32_t ReadHotkey(const char* iniPath, const char* key, const char* defName, uint32_t fallback) {
    char buf[32] = {};
    GetPrivateProfileStringA("Hotkeys", key, defName, buf, sizeof(buf), iniPath);
    return ParseHotkey(buf, fallback);
}

void LoadConfig(const char* dir) {
    char iniPath[MAX_PATH];
    snprintf(iniPath, sizeof(iniPath), "%s\\ww2reborn.ini", dir);

    g_config.enableLogging      = GetPrivateProfileIntA("General",  "EnableLogging",      1, iniPath) != 0;
    g_config.portableMode       = GetPrivateProfileIntA("General",  "PortableMode",       1, iniPath) != 0;
    g_config.hardwareCursor     = GetPrivateProfileIntA("Cursor",   "HardwareCursor",     0, iniPath) != 0;
    g_config.logCursorIds       = GetPrivateProfileIntA("Cursor",   "LogCursorIds",       0, iniPath) != 0;
    g_config.clipCursor         = GetPrivateProfileIntA("Cursor",   "ClipCursor",         1, iniPath) != 0;
    g_config.cpuIdleYield       = GetPrivateProfileIntA("Stability","CpuIdleYield",       1, iniPath) != 0;
    g_config.singleCoreAffinity = GetPrivateProfileIntA("Stability","SingleCoreAffinity", 1, iniPath) != 0;
    g_config.focusInputReset    = GetPrivateProfileIntA("Stability","FocusInputReset",    1, iniPath) != 0;
    g_config.wasdScrolling      = GetPrivateProfileIntA("Controls", "WASDScrolling",      1, iniPath) != 0;
    g_config.tacticalPause      = GetPrivateProfileIntA("Controls", "TacticalPause",      1, iniPath) != 0;
    g_config.modernRightClick   = GetPrivateProfileIntA("Controls", "ModernRightClick",   0, iniPath) != 0;
    g_config.idleWorkerHotkey   = GetPrivateProfileIntA("Controls", "IdleWorkerHotkey",   1, iniPath) != 0;
    g_config.doubleClickSelect  = GetPrivateProfileIntA("Controls", "DoubleClickSelect",  1, iniPath) != 0;
    g_config.controlGroups      = GetPrivateProfileIntA("Controls", "ControlGroups",      1, iniPath) != 0;
    g_config.heroPriority       = GetPrivateProfileIntA("Controls", "HeroPriority",       1, iniPath) != 0;
    g_config.gameSpeedHotkeys   = GetPrivateProfileIntA("Controls", "GameSpeedHotkeys",   1, iniPath) != 0;
    g_config.middleMousePan     = GetPrivateProfileIntA("Camera",   "MiddleMousePan",     1, iniPath) != 0;
    g_config.keyPause           = ReadHotkey(iniPath, "Pause",         "SPACE", VK_SPACE);
    g_config.keyIdleWorker      = ReadHotkey(iniPath, "IdleWorker",    "F",     'F');
    g_config.keySelectArmy      = ReadHotkey(iniPath, "SelectArmy",    "F2",    VK_F2);
    g_config.keyCycleBuilding   = ReadHotkey(iniPath, "CycleBuilding", "B",     'B');
    g_config.keyScrollUp        = ReadHotkey(iniPath, "ScrollUp",      "W",     'W');
    g_config.keyScrollLeft      = ReadHotkey(iniPath, "ScrollLeft",    "A",     'A');
    g_config.keyScrollDown      = ReadHotkey(iniPath, "ScrollDown",    "S",     'S');
    g_config.keyScrollRight     = ReadHotkey(iniPath, "ScrollRight",   "D",     'D');
    g_config.smoothCamera       = GetPrivateProfileIntA("Camera",   "SmoothCamera",       1, iniPath) != 0;
    g_config.subTileCamera      = GetPrivateProfileIntA("Camera",   "SubTileCamera",      1, iniPath) != 0;
    g_config.interpolate60Fps   = GetPrivateProfileIntA("Display",  "Interpolate60FPS",   1, iniPath) != 0;
    g_config.alwaysShowHealthbars = GetPrivateProfileIntA("Display","AlwaysShowHealthbars",1, iniPath) != 0;
    g_config.skipIntro          = GetPrivateProfileIntA("General",  "SkipIntro",          0, iniPath) != 0;
    g_config.cameraScrollSpeed  = GetPrivateProfileIntA("Camera",   "CameraScrollSpeed", 24, iniPath);
    if (g_config.cameraScrollSpeed < 4)  g_config.cameraScrollSpeed = 4;
    if (g_config.cameraScrollSpeed > 80) g_config.cameraScrollSpeed = 80;
    g_config.widescreen         = GetPrivateProfileIntA("Display",  "Widescreen",         0, iniPath) != 0;
    g_config.backgroundAudio    = GetPrivateProfileIntA("Audio",    "BackgroundAudio",    1, iniPath) != 0;
    g_config.autoCheatFastBuild = GetPrivateProfileIntA("Cheats",   "AutoCheatFastBuild", 0, iniPath) != 0;
    g_config.autoCheatRevealMap = GetPrivateProfileIntA("Cheats",   "AutoCheatRevealMap", 0, iniPath) != 0;
}

} // namespace ww2

// ============================================================================
// System dsound.dll proxy forwarding
// ============================================================================

static HMODULE g_realDSound = nullptr;

static bool LoadRealDSound() {
    if (g_realDSound) return true;
    char sysDir[MAX_PATH];
    if (GetSystemDirectoryA(sysDir, MAX_PATH) == 0) return false;
    char fullPath[MAX_PATH];
    snprintf(fullPath, sizeof(fullPath), "%s\\dsound.dll", sysDir);
    g_realDSound = LoadLibraryA(fullPath);
    return g_realDSound != nullptr;
}

template <typename Fn>
static Fn GetRealProc(const char* name) {
    if (!LoadRealDSound()) return nullptr;
    return reinterpret_cast<Fn>(GetProcAddress(g_realDSound, name));
}

// ============================================================================
// Background audio hook: force DSBCAPS_GLOBALFOCUS (0x8000) on secondary buffers
// ============================================================================

struct MinimalDSBufferDesc {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwBufferBytes;
    DWORD dwReserved;
    void* lpwfxFormat;
    uint8_t extra[32];
};

using CreateSoundBufferFn = HRESULT(WINAPI*)(void* self, const MinimalDSBufferDesc* desc, void** ppBuf, void* pUnkOuter);
static CreateSoundBufferFn g_origCreateSoundBuffer = nullptr;

static HRESULT WINAPI Hook_CreateSoundBuffer(void* self, const MinimalDSBufferDesc* desc, void** ppBuf, void* pUnkOuter) {
    if (ww2::g_config.backgroundAudio && desc && desc->dwSize >= 20 && desc->dwSize <= sizeof(MinimalDSBufferDesc)) {
        constexpr DWORD kPrimaryBuffer = 0x00000001;
        constexpr DWORD kGlobalFocus   = 0x00008000;
        if (!(desc->dwFlags & kPrimaryBuffer)) {
            MinimalDSBufferDesc copy{};
            memcpy(&copy, desc, desc->dwSize);
            copy.dwFlags |= kGlobalFocus;
            return g_origCreateSoundBuffer(self, &copy, ppBuf, pUnkOuter);
        }
    }
    return g_origCreateSoundBuffer(self, desc, ppBuf, pUnkOuter);
}

static void HookDirectSoundVtable(void* pDS) {
    if (!pDS || !ww2::g_config.backgroundAudio || g_origCreateSoundBuffer) return;
    void** vtable = *reinterpret_cast<void***>(pDS);
    if (!vtable) return;
    // IDirectSound::CreateSoundBuffer is vtable index 3
    void** slot = &vtable[3];
    DWORD oldProt = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        g_origCreateSoundBuffer = reinterpret_cast<CreateSoundBufferFn>(*slot);
        *slot = reinterpret_cast<void*>(&Hook_CreateSoundBuffer);
        VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
        ww2::Log("[OK]   BackgroundAudio: hooked IDirectSound::CreateSoundBuffer (DSBCAPS_GLOBALFOCUS)");
    }
}

extern "C" {

HRESULT WINAPI DirectSoundCreate(const GUID* pcGuidDevice, void** ppDS, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCreate");
    if (!fn) return E_FAIL;
    HRESULT hr = fn(pcGuidDevice, ppDS, pUnkOuter);
    if (SUCCEEDED(hr) && ppDS && *ppDS) {
        HookDirectSoundVtable(*ppDS);
    }
    return hr;
}

HRESULT WINAPI DirectSoundEnumerateA(void* pDSEnumCallback, void* pContext) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundEnumerateA");
    return fn ? fn(pDSEnumCallback, pContext) : E_FAIL;
}

HRESULT WINAPI DirectSoundEnumerateW(void* pDSEnumCallback, void* pContext) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundEnumerateW");
    return fn ? fn(pDSEnumCallback, pContext) : E_FAIL;
}

HRESULT WINAPI DllCanUnloadNow() {
    using Fn = HRESULT(WINAPI*)();
    auto fn = GetRealProc<Fn>("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(const GUID* rclsid, const GUID* riid, void** ppv) {
    using Fn = HRESULT(WINAPI*)(const GUID*, const GUID*, void**);
    auto fn = GetRealProc<Fn>("DllGetClassObject");
    return fn ? fn(rclsid, riid, ppv) : E_FAIL;
}

HRESULT WINAPI DirectSoundCaptureCreate(const GUID* pcGuidDevice, void** ppDSC, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureCreate");
    return fn ? fn(pcGuidDevice, ppDSC, pUnkOuter) : E_FAIL;
}

HRESULT WINAPI DirectSoundCaptureEnumerateA(void* pDSEnumCallback, void* pContext) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureEnumerateA");
    return fn ? fn(pDSEnumCallback, pContext) : E_FAIL;
}

HRESULT WINAPI DirectSoundCaptureEnumerateW(void* pDSEnumCallback, void* pContext) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureEnumerateW");
    return fn ? fn(pDSEnumCallback, pContext) : E_FAIL;
}

HRESULT WINAPI GetDeviceID(const GUID* pGuidSrc, GUID* pGuidDest) {
    using Fn = HRESULT(WINAPI*)(const GUID*, GUID*);
    auto fn = GetRealProc<Fn>("GetDeviceID");
    return fn ? fn(pGuidSrc, pGuidDest) : E_FAIL;
}

HRESULT WINAPI DirectSoundFullDuplexCreate(
    const GUID* pcGuidCaptureDevice, const GUID* pcGuidRenderDevice,
    void* pcDSCBufferDesc, void* pcDSBufferDesc, HWND hWnd, DWORD dwLevel,
    void** ppDSFD, void** ppDSCBuffer8, void** ppDSBuffer8, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, const GUID*, void*, void*, HWND, DWORD, void**, void**, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundFullDuplexCreate");
    return fn ? fn(pcGuidCaptureDevice, pcGuidRenderDevice, pcDSCBufferDesc, pcDSBufferDesc,
                   hWnd, dwLevel, ppDSFD, ppDSCBuffer8, ppDSBuffer8, pUnkOuter) : E_FAIL;
}

HRESULT WINAPI DirectSoundCreate8(const GUID* pcGuidDevice, void** ppDS8, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCreate8");
    return fn ? fn(pcGuidDevice, ppDS8, pUnkOuter) : E_FAIL;
}

HRESULT WINAPI DirectSoundCaptureCreate8(const GUID* pcGuidDevice, void** ppDSC8, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureCreate8");
    return fn ? fn(pcGuidDevice, ppDSC8, pUnkOuter) : E_FAIL;
}

} // extern "C"

static void GetModuleDir(HMODULE hMod, char* outDir, size_t outSize) {
    GetModuleFileNameA(hMod, outDir, static_cast<DWORD>(outSize));
    char* slash = strrchr(outDir, '\\');
    if (slash) *slash = '\0';
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        LoadRealDSound();

        char dir[MAX_PATH];
        GetModuleDir(hModule, dir, sizeof(dir));
        strncpy(ww2::g_gameDir, dir, sizeof(ww2::g_gameDir) - 1);
        ww2::g_gameDir[sizeof(ww2::g_gameDir) - 1] = '\0';
        ww2::LoadConfig(dir);
        if (ww2::g_config.portableMode) {
            SetCurrentDirectoryA(dir);
        }
        ww2::InitLogger(dir);

        ww2::Log("Config: Portable=%d HardwareCursor=%d WASD=%d Pause=%d RightClick=%d IdleWorker=%d DblClick=%d Groups=%d HeroPrio=%d SmoothCam=%d(%dtps,SubTile=%d) 60FPS=%d SkipIntro=%d Widescreen=%d BgAudio=%d FastBuild=%d RevealMap=%d",
                 ww2::g_config.portableMode ? 1 : 0,
                 ww2::g_config.hardwareCursor ? 1 : 0,
                 ww2::g_config.wasdScrolling ? 1 : 0,
                 ww2::g_config.tacticalPause ? 1 : 0,
                 ww2::g_config.modernRightClick ? 1 : 0,
                 ww2::g_config.idleWorkerHotkey ? 1 : 0,
                 ww2::g_config.doubleClickSelect ? 1 : 0,
                 ww2::g_config.controlGroups ? 1 : 0,
                 ww2::g_config.heroPriority ? 1 : 0,
                 ww2::g_config.smoothCamera ? 1 : 0,
                 ww2::g_config.cameraScrollSpeed,
                 ww2::g_config.subTileCamera ? 1 : 0,
                 ww2::g_config.interpolate60Fps ? 1 : 0,
                 ww2::g_config.skipIntro ? 1 : 0,
                 ww2::g_config.widescreen ? 1 : 0,
                 ww2::g_config.backgroundAudio ? 1 : 0,
                 ww2::g_config.autoCheatFastBuild ? 1 : 0,
                 ww2::g_config.autoCheatRevealMap ? 1 : 0);
        ww2::Log("Hotkeys: Pause=0x%02X IdleWorker=0x%02X Scroll=0x%02X/0x%02X/0x%02X/0x%02X",
                 ww2::g_config.keyPause, ww2::g_config.keyIdleWorker,
                 ww2::g_config.keyScrollUp, ww2::g_config.keyScrollLeft,
                 ww2::g_config.keyScrollDown, ww2::g_config.keyScrollRight);

        ww2::Log("Stability: CpuIdleYield=%d SingleCoreAffinity=%d FocusInputReset=%d ClipCursor=%d",
                 ww2::g_config.cpuIdleYield ? 1 : 0,
                 ww2::g_config.singleCoreAffinity ? 1 : 0,
                 ww2::g_config.focusInputReset ? 1 : 0,
                 ww2::g_config.clipCursor ? 1 : 0);

        ww2::ApplyAllPatches();
    } else if (reason == DLL_PROCESS_DETACH) {
        ClipCursor(nullptr);
        ww2::CloseLogger();
        if (g_realDSound) {
            FreeLibrary(g_realDSound);
            g_realDSound = nullptr;
        }
    }
    return TRUE;
}
