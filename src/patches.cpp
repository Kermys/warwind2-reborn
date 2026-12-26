#include "ww2reborn.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ww2 {

// ============================================================================
// Safe memory patching helpers (verify expected bytes before touching memory)
// ============================================================================

bool PatchBytes(uintptr_t addr, const uint8_t* expected, const uint8_t* replacement, size_t len, const char* label) {
    uint8_t* ptr = reinterpret_cast<uint8_t*>(addr);
    if (expected && memcmp(ptr, expected, len) != 0) {
        Log("[WARN] %s: signature mismatch at 0x%08X (skipping)", label, static_cast<unsigned>(addr));
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(ptr, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Log("[ERR]  %s: VirtualProtect failed at 0x%08X (err=%lu)", label, static_cast<unsigned>(addr), GetLastError());
        return false;
    }
    memcpy(ptr, replacement, len);
    VirtualProtect(ptr, len, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), ptr, len);
    Log("[OK]   %s patched at 0x%08X (%u bytes)", label, static_cast<unsigned>(addr), static_cast<unsigned>(len));
    return true;
}

bool PatchPointer(uintptr_t iatAddr, void* newPtr, void** outOrigPtr, const char* label) {
    void** slot = reinterpret_cast<void**>(iatAddr);
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        Log("[ERR]  %s: VirtualProtect failed at 0x%08X", label, static_cast<unsigned>(iatAddr));
        return false;
    }
    if (outOrigPtr) *outOrigPtr = *slot;
    *slot = newPtr;
    VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    Log("[OK]   %s IAT hooked at 0x%08X", label, static_cast<unsigned>(iatAddr));
    return true;
}

// ============================================================================
// Executable version check (Steam / GOG v1.2, timestamp 1997-10-31)
// ============================================================================

static bool VerifySupportedExe() {
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    DWORD ts = nt->FileHeader.TimeDateStamp;
    Log("Host EXE: base=0x%08X TimeDateStamp=0x%08X", static_cast<unsigned>(base), ts);

    // Check expected signature at ResetCheats (0x479770)
    static const uint8_t kSig[] = { 0x33, 0xC0, 0xA2, 0xA4, 0x5F, 0x4C, 0x00 };
    if (base == 0x00400000 && memcmp(reinterpret_cast<void*>(0x00479770), kSig, sizeof(kSig)) == 0) {
        Log("Detected supported WARWIND2.EXE v1.2 (Steam/GOG).");
        return true;
    }
    Log("[WARN] Unsupported WARWIND2.EXE build (or already pre-patched on disk).");
    return false;
}

// ============================================================================
// Unit struct & selection helpers (base 0x005C8D60, stride 0x280, id 1..2048)
// ============================================================================

static inline uintptr_t UnitBase(uint32_t id) {
    return 0x005C8D60u + static_cast<uintptr_t>(id) * 0x280u;
}
static inline int32_t   UnitType(uint32_t id)        { return *reinterpret_cast<int32_t*>(UnitBase(id) + 0x00); }
static inline int32_t   UnitCategory(uint32_t id)    { return *reinterpret_cast<int32_t*>(UnitBase(id) + 0x04); }
static inline uint8_t   UnitInsideFlag(uint32_t id)  { return *reinterpret_cast<uint8_t*>(UnitBase(id) + 0x49); }
static inline uint32_t  UnitOwner(uint32_t id)       { return *reinterpret_cast<uint32_t*>(UnitBase(id) + 0x4A); }
static inline int16_t   UnitTileX(uint32_t id)       { return *reinterpret_cast<int16_t*>(UnitBase(id) + 0x4E); }
static inline int16_t   UnitTileY(uint32_t id)       { return *reinterpret_cast<int16_t*>(UnitBase(id) + 0x50); }
static inline uint32_t  UnitFlags(uint32_t id)       { return *reinterpret_cast<uint32_t*>(UnitBase(id) + 0x56); }
static inline uint32_t& UnitSelPrevRef(uint32_t id)  { return *reinterpret_cast<uint32_t*>(UnitBase(id) + 0x82); }
static inline uint32_t& UnitSelNextRef(uint32_t id)  { return *reinterpret_cast<uint32_t*>(UnitBase(id) + 0x86); }
static inline int32_t   UnitActionState(uint32_t id) { return *reinterpret_cast<int32_t*>(UnitBase(id) + 0x13A); }
static inline uint32_t  UnitFlags2(uint32_t id)      { return *reinterpret_cast<uint32_t*>(UnitBase(id) + 0x14E); }

static bool IsInGamePlayable() {
    int gs   = *reinterpret_cast<int*>(0x004C6D3C);
    int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
    int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
    int pop1 = *reinterpret_cast<int*>(0x004C5F98);
    int pop2 = *reinterpret_cast<int*>(0x004C5F9C);
    uint16_t escFlag = *reinterpret_cast<uint16_t*>(0x004C60F4);
    return (gs == 5 && dlg1 == 0 && dlg2 == 0 && pop1 == 0 && pop2 == 0 && escFlag == 0);
}

static bool IsSelectableOwnUnit(uint32_t id, uint32_t myClan) {
    if (id < 1 || id > 2048) return false;
    int32_t cat = UnitCategory(id);
    if (cat != 1 && cat != 2) return false; // 1 = unit, 2 = Hero/Leader
    if (UnitOwner(id) != myClan) return false;
    if ((UnitFlags(id) & 0x20u) != 0) return false;        // dead
    if ((UnitFlags2(id) & 0x40200u) != 0) return false;    // unselectable / hidden
    if ((UnitInsideFlag(id) & 0x02u) != 0) return false;   // inside building / transport
    int32_t act = UnitActionState(id);
    if (act == 6 || act == 7) return false;                // dying / dead
    return true;
}

static bool IsWorkerUnitType(int32_t unitType) {
    // Priority-0 entries in WW2's unit priority table (0x4C65B0): the 4 factions' Workers
    return (unitType == 12 || unitType == 13 || unitType == 31 || unitType == 32);
}

using DeselectAllFn       = void(__cdecl*)();
using RemoveFromSelFn     = void(__cdecl*)(int unitId);
using AddToSelectionFn    = void(__cdecl*)(int unitId, int a, int b, int flag1, int myClan, int c);
using CenterCamOnUnitFn   = void(__cdecl*)(int unitId);
using SaveControlGroupFn  = void(__cdecl*)(int groupIdx);
using InsertSelListFn     = void(__cdecl*)(uint32_t unitId);

// Properly clears BOTH the unit selection list (0x4C5E58 via 0x470BB0 RemoveFromSelection,
// matching vanilla 0x44725F-0x447290) AND the HUD sidebar/panel state (0x47A4B0).
static void ClearUnitSelection() {
    uint32_t cur = *reinterpret_cast<uint32_t*>(0x004C5E58);
    int guard = 0;
    while (cur >= 1 && cur <= 2048 && guard < 2048) {
        uint32_t next = UnitSelNextRef(cur);
        reinterpret_cast<RemoveFromSelFn>(0x00470BB0)(static_cast<int>(cur));
        cur = next;
        ++guard;
    }
    *reinterpret_cast<uint32_t*>(0x004C5E58) = 0;
    reinterpret_cast<DeselectAllFn>(0x0047A4B0)();
}

static void PromoteHeroToSelectionHead() {
    auto* pHead = reinterpret_cast<uint32_t*>(0x004C5E58);
    uint32_t head = *pHead;
    if (head < 1 || head > 2048) return;
    if (UnitCategory(head) == 2) return; // Hero already at head

    uint32_t cur = UnitSelNextRef(head);
    for (int guard = 0; cur >= 1 && cur <= 2048 && guard < 32; ++guard) {
        if (UnitCategory(cur) == 2) {
            uint32_t prev = UnitSelPrevRef(cur);
            uint32_t next = UnitSelNextRef(cur);
            if (prev >= 1 && prev <= 2048) UnitSelNextRef(prev) = next;
            if (next >= 1 && next <= 2048) UnitSelPrevRef(next) = prev;
            UnitSelPrevRef(cur) = 0;
            UnitSelNextRef(cur) = head;
            UnitSelPrevRef(head) = cur;
            *pHead = cur;
            *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
            return;
        }
        cur = UnitSelNextRef(cur);
    }
}

static void __cdecl Hook_InsertIntoSelectionList(uint32_t unitId) {
    reinterpret_cast<InsertSelListFn>(0x00470370)(unitId);
    if (g_config.heroPriority) {
        PromoteHeroToSelectionHead();
    }
}

static uint32_t g_lastIdleWorkerId = 0;

static void CycleIdleWorker() {
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    for (uint32_t step = 0; step < 2048; ++step) {
        uint32_t id = ((g_lastIdleWorkerId + step) % 2048u) + 1u;
        if (IsSelectableOwnUnit(id, myClan) &&
            UnitCategory(id) == 1 &&
            IsWorkerUnitType(UnitType(id)) &&
            UnitActionState(id) == 0) {
            g_lastIdleWorkerId = id;
            ClearUnitSelection();
            reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
            reinterpret_cast<CenterCamOnUnitFn>(0x00479110)(static_cast<int>(id));
            int arg = *reinterpret_cast<int*>(0x004C6D4C);
            reinterpret_cast<void(__cdecl*)(int)>(0x0046B8D0)(arg);
            *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
            return;
        }
    }
}

static int   g_lastGroupRecallIdx  = -1;
static DWORD g_lastGroupRecallTime = 0;

// Returns true if handled (unit group), false if empty (let vanilla handle camera bookmarks)
static bool RecallControlGroup(int digit) {
    if (digit < 0 || digit > 9) return false;
    const uint16_t* group = reinterpret_cast<const uint16_t*>(0x004C3020u + static_cast<uintptr_t>(digit) * 36u);
    if (group[0] == 0) {
        g_lastGroupRecallIdx = -1;
        return false; // empty unit group -> fall through for native camera bookmarks
    }

    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    bool anyAlive = false;
    for (int i = 0; i < 18 && group[i] != 0; ++i) {
        if (IsSelectableOwnUnit(group[i], myClan)) {
            anyAlive = true;
            break;
        }
    }
    if (!anyAlive) {
        g_lastGroupRecallIdx = -1;
        return true;
    }

    ClearUnitSelection();
    int count = 0;
    for (int i = 0; i < 18 && group[i] != 0 && count < 16; ++i) {
        uint32_t id = group[i];
        if (IsSelectableOwnUnit(id, myClan)) {
            reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
            ++count;
        }
    }

    uint32_t head = *reinterpret_cast<uint32_t*>(0x004C5E58);
    DWORD now = GetTickCount();
    if (head >= 1 && head <= 2048 && digit == g_lastGroupRecallIdx && (now - g_lastGroupRecallTime) <= 400u) {
        reinterpret_cast<CenterCamOnUnitFn>(0x00479110)(static_cast<int>(head));
        int arg = *reinterpret_cast<int*>(0x004C6D4C);
        reinterpret_cast<void(__cdecl*)(int)>(0x0046B8D0)(arg);
        g_lastGroupRecallIdx = -1;
    } else {
        g_lastGroupRecallIdx  = digit;
        g_lastGroupRecallTime = now;
    }
    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
    return true;
}

static void AppendToControlGroup(int digit) {
    if (digit < 0 || digit > 9) return;
    uint16_t* group = reinterpret_cast<uint16_t*>(0x004C3020u + static_cast<uintptr_t>(digit) * 36u);
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);

    // Compact existing alive own units in the group
    uint16_t merged[18] = {};
    int count = 0;
    for (int i = 0; i < 16 && group[i] != 0; ++i) {
        if (IsSelectableOwnUnit(group[i], myClan)) {
            merged[count++] = group[i];
        }
    }
    // Append currently selected own units (deduplicated, up to 16)
    uint32_t cur = *reinterpret_cast<uint32_t*>(0x004C5E58);
    for (int guard = 0; cur >= 1 && cur <= 2048 && guard < 32 && count < 16; ++guard) {
        if (IsSelectableOwnUnit(cur, myClan)) {
            bool exists = false;
            for (int j = 0; j < count; ++j) {
                if (merged[j] == static_cast<uint16_t>(cur)) { exists = true; break; }
            }
            if (!exists) merged[count++] = static_cast<uint16_t>(cur);
        }
        cur = UnitSelNextRef(cur);
    }
    for (int i = 0; i < 18; ++i) group[i] = (i < count) ? merged[i] : 0;
}

static void SelectAllCombatUnits() {
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    int camX = *reinterpret_cast<int*>(0x00743314);
    int camY = *reinterpret_cast<int*>(0x00743318);
    bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
    int visW = g_config.widescreen ? (hudOn ? 29 : 35) : (hudOn ? 20 : 26);
    int visH = 18;

    std::vector<uint32_t> visible;
    std::vector<uint32_t> offscreen;
    for (uint32_t id = 1; id <= 2048; ++id) {
        if (!IsSelectableOwnUnit(id, myClan)) continue;
        if (IsWorkerUnitType(UnitType(id))) continue;
        int tx = UnitTileX(id);
        int ty = UnitTileY(id);
        if (tx >= camX && tx < camX + visW && ty >= camY && ty < camY + visH) {
            visible.push_back(id);
        } else {
            offscreen.push_back(id);
        }
    }
    if (visible.empty() && offscreen.empty()) return;

    ClearUnitSelection();
    int added = 0;
    for (uint32_t id : visible) {
        if (added >= 16) break;
        reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
        ++added;
    }
    for (uint32_t id : offscreen) {
        if (added >= 16) break;
        reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
        ++added;
    }
    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
}

static uint32_t g_lastBuildingId = 0;

static void CycleOwnBuilding() {
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    for (uint32_t step = 0; step < 2048; ++step) {
        uint32_t id = ((g_lastBuildingId + step) % 2048u) + 1u;
        if (UnitCategory(id) == 3 &&
            UnitOwner(id) == myClan &&
            (UnitFlags(id) & 0x20u) == 0 &&
            (UnitFlags2(id) & 0x40200u) == 0 &&
            UnitActionState(id) != 6 && UnitActionState(id) != 7) {
            g_lastBuildingId = id;
            ClearUnitSelection();
            reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
            reinterpret_cast<CenterCamOnUnitFn>(0x00479110)(static_cast<int>(id));
            int arg = *reinterpret_cast<int*>(0x004C6D4C);
            reinterpret_cast<void(__cdecl*)(int)>(0x0046B8D0)(arg);
            *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
            return;
        }
    }
}

// Singleplayer Game Speed steps (index 1 = 1.0x vanilla 62ms)
static constexpr uint32_t kSpeedTickMs[5] = { 124, 62, 41, 31, 21 };
static constexpr const char* kSpeedLabels[5] = { "0.5X", "1.0X", "1.5X", "2.0X", "3.0X" };
static int g_gameSpeedIdx = 1;

// ============================================================================
// Feature 1: Configurable Hotkeys, WASD Scrolling, Idle Worker & Control Groups
// ============================================================================

using InGameKeyDownFn = int(__cdecl*)(uint32_t vk);
static InGameKeyDownFn g_trampolineInGameKeyDown = nullptr;

static int __cdecl Hook_InGameKeyDown(uint32_t vk) {
    // Only remap hotkeys when chat/cheat text input (0x4dc878) is NOT active
    uint8_t chatActive = *reinterpret_cast<uint8_t*>(0x004DC878);
    if (chatActive == 0) {
        bool ctrlHeld  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shiftHeld = (GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0;
        bool altHeld   = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;

        if (g_config.tacticalPause && g_config.keyPause != 0 && vk == g_config.keyPause && !ctrlHeld && !altHeld) {
            if (IsInGamePlayable()) {
                g_tacticalPaused = !g_tacticalPaused;
                if (g_tacticalPaused) {
                    // Stop all active DirectSound SFX channels (0x449730); music continues playing!
                    reinterpret_cast<void(__cdecl*)()>(0x00449730)();
                }
                *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
                Log("[PAUSE] TacticalPause %s", g_tacticalPaused ? "ON" : "OFF");
                return 1;
            }
        }

        if (g_config.idleWorkerHotkey && g_config.keyIdleWorker != 0 && vk == g_config.keyIdleWorker && !ctrlHeld && !altHeld) {
            if (IsInGamePlayable()) {
                CycleIdleWorker();
                return 1;
            }
        }

        if (g_config.keySelectArmy != 0 && vk == g_config.keySelectArmy && !ctrlHeld && !altHeld) {
            if (IsInGamePlayable()) {
                SelectAllCombatUnits();
                return 1;
            }
        }

        if (g_config.keyCycleBuilding != 0 && vk == g_config.keyCycleBuilding && !ctrlHeld && !altHeld) {
            if (IsInGamePlayable()) {
                CycleOwnBuilding();
                return 1;
            }
        }

        if (g_config.gameSpeedHotkeys && !ctrlHeld && !altHeld && IsInGamePlayable() &&
            *reinterpret_cast<int*>(0x004B3038) != 1) { // singleplayer only (never desync MP!)
            if (vk == VK_ADD || vk == VK_OEM_PLUS) {
                if (g_gameSpeedIdx < 4) {
                    ++g_gameSpeedIdx;
                    Log("[SPEED] Game speed -> %s (%ums/tick)", kSpeedLabels[g_gameSpeedIdx], kSpeedTickMs[g_gameSpeedIdx]);
                    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
                }
                return 1;
            }
            if (vk == VK_SUBTRACT || vk == VK_OEM_MINUS) {
                if (g_gameSpeedIdx > 0) {
                    --g_gameSpeedIdx;
                    Log("[SPEED] Game speed -> %s (%ums/tick)", kSpeedLabels[g_gameSpeedIdx], kSpeedTickMs[g_gameSpeedIdx]);
                    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
                }
                return 1;
            }
        }

        if (g_config.controlGroups && vk >= '0' && vk <= '9' && !altHeld && IsInGamePlayable()) {
            int digit = static_cast<int>(vk - '0');
            if (ctrlHeld) {
                reinterpret_cast<SaveControlGroupFn>(0x004471D0)(digit);
                g_lastGroupRecallIdx = -1;
                return 1;
            }
            if (shiftHeld) {
                AppendToControlGroup(digit);
                g_lastGroupRecallIdx = -1;
                return 1;
            }
            if (RecallControlGroup(digit)) {
                return 1;
            }
        }

        bool isScrollUp    = (g_config.keyScrollUp    != 0 && vk == g_config.keyScrollUp);
        bool isScrollLeft  = (g_config.keyScrollLeft  != 0 && vk == g_config.keyScrollLeft);
        bool isScrollDown  = (g_config.keyScrollDown  != 0 && vk == g_config.keyScrollDown);
        bool isScrollRight = (g_config.keyScrollRight != 0 && vk == g_config.keyScrollRight);
        bool isWasd = (isScrollUp || isScrollLeft || isScrollDown || isScrollRight) && !ctrlHeld && !altHeld;
        bool isArrow = (vk == VK_UP || vk == VK_LEFT || vk == VK_DOWN || vk == VK_RIGHT);

        // When SmoothCamera is active, consume scroll keys here so our continuous
        // 1-tile diagonal camera loop handles them without 500ms key-repeat stutter.
        if (g_config.smoothCamera && (isArrow || (g_config.wasdScrolling && isWasd))) {
            return 1;
        }

        if (g_config.wasdScrolling && isWasd) {
            if (isScrollUp)         vk = VK_UP;
            else if (isScrollLeft)  vk = VK_LEFT;
            else if (isScrollDown)  vk = VK_DOWN;
            else if (isScrollRight) vk = VK_RIGHT;
        }
    }
    return g_trampolineInGameKeyDown(vk);
}

static void ApplyWasdPatch() {
    if (!g_config.wasdScrolling && !g_config.smoothCamera && !g_config.tacticalPause &&
        !g_config.idleWorkerHotkey && !g_config.controlGroups && !g_config.gameSpeedHotkeys &&
        g_config.keySelectArmy == 0 && g_config.keyCycleBuilding == 0) return;

    // 1. Hook real in-game WM_KEYDOWN handler at 0x00474920
    // Original prologue (6 bytes, no relative offsets):
    //   474920: 53                push ebx
    //   474921: a1 64 5e 4c 00    mov eax, ds:0x4c5e64
    //   474926: ... (resume here)
    static const uint8_t kOrigKeyDown[6] = { 0x53, 0xA1, 0x64, 0x5E, 0x4C, 0x00 };
    if (memcmp(reinterpret_cast<void*>(0x00474920), kOrigKeyDown, 6) == 0) {
        auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (stub) {
            memcpy(stub, kOrigKeyDown, 6);
            stub[6] = 0xE9; // jmp 0x00474926
            int32_t relBack = static_cast<int32_t>(0x00474926 - (reinterpret_cast<uintptr_t>(stub + 6) + 5));
            memcpy(stub + 7, &relBack, 4);
            FlushInstructionCache(GetCurrentProcess(), stub, 16);

            g_trampolineInGameKeyDown = reinterpret_cast<InGameKeyDownFn>(stub);

            uint8_t detour[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
            int32_t relHook = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&Hook_InGameKeyDown) - (0x00474920 + 5));
            memcpy(detour + 1, &relHook, 4);
            PatchBytes(0x00474920, kOrigKeyDown, detour, 6, "WASD: detour InGameKeyDown (0x474920)");
        }
    } else {
        Log("[WARN] WASD: signature mismatch at 0x00474920");
    }

    // 2. Also patch secondary/editor key jump table at 0x004A4AF4 when WASDScrolling is enabled
    if (g_config.wasdScrolling) {
        struct KeyEntry { uint8_t vk; uint8_t origIdx; uint8_t newIdx; const char* name; };
        static const KeyEntry kKeys[] = {
            { 0x57, 0x13, 0x03, "WASD(ed): W -> UP"    },
            { 0x41, 0x18, 0x02, "WASD(ed): A -> LEFT"  },
            { 0x53, 0x0F, 0x05, "WASD(ed): S -> DOWN"  },
            { 0x44, 0x09, 0x04, "WASD(ed): D -> RIGHT" },
        };
        for (const auto& k : kKeys) {
            uintptr_t addr = 0x004A4AF4 + (k.vk - 0x10);
            PatchBytes(addr, &k.origIdx, &k.newIdx, 1, k.name);
        }
    }
}

// ============================================================================
// Feature 2: Optional Auto-Cheats (!On A Mission From Gawd, !The Sun Also Rises)
// ============================================================================

static void ApplyAutoCheatPatches() {
    if (!g_config.autoCheatFastBuild && !g_config.autoCheatRevealMap) return;

    // ResetCheats at 0x00479770 (32 bytes incl. 4 int3 padding bytes)
    static const uint8_t kOrigReset[32] = {
        0x33, 0xC0,                         // xor eax, eax
        0xA2, 0xA4, 0x5F, 0x4C, 0x00,       // mov [0x4c5fa4], al (RevealMap)
        0xA2, 0xA8, 0x5F, 0x4C, 0x00,       // mov [0x4c5fa8], al (FastBuild)
        0xA2, 0xC0, 0x5F, 0x4C, 0x00,       // mov [0x4c5fc0], al
        0xA2, 0xAC, 0x5F, 0x4C, 0x00,       // mov [0x4c5fac], al
        0xA2, 0x40, 0x60, 0x4C, 0x00,       // mov [0x4c6040], al
        0xC3,                               // ret
        0xCC, 0xCC, 0xCC, 0xCC
    };

    uint8_t newReset[32];
    size_t pos = 0;
    auto emit = [&](std::initializer_list<uint8_t> bytes) {
        for (uint8_t b : bytes) newReset[pos++] = b;
    };

    // Set 0x4c5fa4 (RevealMap)
    emit({ 0xB0, static_cast<uint8_t>(g_config.autoCheatRevealMap ? 1 : 0) });
    emit({ 0xA2, 0xA4, 0x5F, 0x4C, 0x00 });
    // Set 0x4c5fa8 (FastBuild)
    if (g_config.autoCheatFastBuild != g_config.autoCheatRevealMap) {
        emit({ 0xB0, static_cast<uint8_t>(g_config.autoCheatFastBuild ? 1 : 0) });
    }
    emit({ 0xA2, 0xA8, 0x5F, 0x4C, 0x00 });
    // Clear remaining cheat flags
    emit({ 0x33, 0xC0 });
    emit({ 0xA2, 0xC0, 0x5F, 0x4C, 0x00 });
    emit({ 0xA2, 0xAC, 0x5F, 0x4C, 0x00 });
    emit({ 0xA2, 0x40, 0x60, 0x4C, 0x00 });
    emit({ 0xC3 });
    while (pos < sizeof(newReset)) newReset[pos++] = 0xCC;

    PatchBytes(0x00479770, kOrigReset, newReset, sizeof(newReset), "AutoCheats: ResetCheats");

    if (g_config.autoCheatRevealMap) {
        uint8_t z = 0, one = 1;
        PatchBytes(0x004C5FA4, &z, &one, 1, "AutoCheats: initial RevealMap=1");
        static const uint8_t kClearFog[6] = { 0x88, 0x1D, 0xA4, 0x5F, 0x4C, 0x00 };
        static const uint8_t kNops[6]     = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        PatchBytes(0x0047532D, kClearFog, kNops, 6, "AutoCheats: keep RevealMap site 1");
        PatchBytes(0x004758F4, kClearFog, kNops, 6, "AutoCheats: keep RevealMap site 2");
        PatchBytes(0x00475D5D, kClearFog, kNops, 6, "AutoCheats: keep RevealMap site 3");
    }

    if (g_config.autoCheatFastBuild) {
        uint8_t z = 0, one = 1;
        PatchBytes(0x004C5FA8, &z, &one, 1, "AutoCheats: initial FastBuild=1");
    }
}

// ============================================================================
// Feature 3 (Milestone 1): Native Hardware Mouse Cursor (0 ms lag)
// ============================================================================

using SetCursorFn = HCURSOR(WINAPI*)(HCURSOR);
static SetCursorFn g_origSetCursor = nullptr;

using SetGameCursorFn = void(__cdecl*)(uint32_t resId, int startFrame, int endFrame, int loopCount, int animMode);
static SetGameCursorFn g_trampolineSetGameCursor = nullptr;

static HCURSOR g_curArrow  = nullptr;
HCURSOR g_curActive = nullptr;

static std::unordered_set<uint32_t> g_loggedCursorIds;
static std::unordered_map<uint64_t, HCURSOR> g_nativeCursorCache;
static void*   g_curScratchSurf = nullptr;
static uint8_t g_curScratchDdsd[128] = {};

struct CurDDSD {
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

static uint32_t HashPaletteEntries(const PALETTEENTRY* pal) {
    uint32_t h = 2166136261u;
    const auto* bytes = reinterpret_cast<const uint8_t*>(pal);
    for (int i = 0; i < 256 * 4; ++i) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h;
}

static HCURSOR BuildNativeGameCursor(uint32_t resId, int frame) {
    if (resId == 0) return g_curArrow;

    // Wait until DirectDraw (ds:0x8cd474) is initialized before creating scratch surface
    if (*reinterpret_cast<void**>(0x008CD474) == nullptr) {
        return g_curArrow;
    }

    const PALETTEENTRY* pal = reinterpret_cast<const PALETTEENTRY*>(0x008CD480);
    int16_t hsX = *reinterpret_cast<int16_t*>(0x004DC0E5);
    int16_t hsY = *reinterpret_cast<int16_t*>(0x004DC0E7);
    if (hsX < 0) hsX = 0;
    if (hsY < 0) hsY = 0;

    // Include palette hash + hotspot in cache key so menu vs in-game palettes never collide
    uint32_t palHash = HashPaletteEntries(pal);
    uint64_t key = (static_cast<uint64_t>(resId) << 32) ^
                   (static_cast<uint64_t>(frame & 0xFFFF) << 16) ^
                   static_cast<uint64_t>(palHash) ^
                   (static_cast<uint64_t>(static_cast<uint16_t>(hsX)) << 8) ^
                   static_cast<uint64_t>(static_cast<uint16_t>(hsY));
    auto it = g_nativeCursorCache.find(key);
    if (it != g_nativeCursorCache.end()) {
        return it->second;
    }

    // Lazily create a 64x64 8-bit offscreen scratch surface via the game's own CreateSurface (0x44a5b0)
    if (!g_curScratchSurf) {
        using CreateSurfFn = int(__cdecl*)(int h, int w, void** outSurf, void* outDdsd, int flags);
        reinterpret_cast<CreateSurfFn>(0x0044A5B0)(64, 64, &g_curScratchSurf, g_curScratchDdsd, 0);
        if (!g_curScratchSurf) return g_curArrow;
    }

    void** vtbl = *reinterpret_cast<void***>(g_curScratchSurf);
    if (!vtbl) return g_curArrow;
    using LockFn   = HRESULT(WINAPI*)(void*, LPRECT, CurDDSD*, DWORD, HANDLE);
    using UnlockFn = HRESULT(WINAPI*)(void*, void*);
    auto lockFn   = reinterpret_cast<LockFn>(vtbl[25]);
    auto unlockFn = reinterpret_cast<UnlockFn>(vtbl[32]);

    // 1. Clear scratch surface to palette index 0 (transparent)
    CurDDSD ddsd{};
    ddsd.dwSize = sizeof(CurDDSD);
    if (FAILED(lockFn(g_curScratchSurf, nullptr, &ddsd, 1, nullptr)) || !ddsd.lpSurface) {
        return g_curArrow;
    }
    for (int y = 0; y < 64; ++y) {
        memset(static_cast<uint8_t*>(ddsd.lpSurface) + y * ddsd.lPitch, 0, 64);
    }
    unlockFn(g_curScratchSurf, nullptr);

    // 2. Render exact original cursor sprite centered at (32, 32) into 64x64 scratch surface
    //    so sprites with centered hotspots (e.g. attack crosshair) are never clipped at (0,0)!
    //    Guard with g_inCursorDraw so widescreen/sub-tile hooks NEVER shift scratch coordinates!
    //    NOTE: SetClipRect takes (top, bottom, left, right) while outOld is RECT {left, top, right, bottom}!
    using SetClipFn = void(__cdecl*)(int top, int bottom, int left, int right, void* outOld);
    using DrawExFn  = int(__cdecl*)(uint32_t resId, int frame, int x, int y, int flags, void* surf, void* outRect, int extra);
    RECT oldClip{};
    RECT outRect{};
    bool prevInCursor = g_inCursorDraw;
    g_inCursorDraw = true;
    reinterpret_cast<SetClipFn>(0x0044D570)(0, 64, 0, 64, &oldClip);
    reinterpret_cast<DrawExFn>(0x0044BA30)(resId, frame, 32, 32, 0, g_curScratchSurf, &outRect, 0);
    if (oldClip.right > oldClip.left && oldClip.bottom > oldClip.top) {
        reinterpret_cast<SetClipFn>(0x0044D570)(oldClip.top, oldClip.bottom, oldClip.left, oldClip.right, nullptr);
    } else {
        reinterpret_cast<SetClipFn>(0x0044D570)(0, 480, 0, g_config.widescreen ? 848 : 640, nullptr);
    }
    g_inCursorDraw = prevInCursor;

    // 3. Read 64x64 8-bit pixels + live PALETTEENTRY[256] at 0x008CD480
    memset(&ddsd, 0, sizeof(ddsd));
    ddsd.dwSize = sizeof(CurDDSD);
    if (FAILED(lockFn(g_curScratchSurf, nullptr, &ddsd, 1, nullptr)) || !ddsd.lpSurface) {
        return g_curArrow;
    }

    uint8_t idxBuf[64 * 64];
    int minX = 64, minY = 64, maxX = -1, maxY = -1;
    for (int y = 0; y < 64; ++y) {
        const uint8_t* src = static_cast<const uint8_t*>(ddsd.lpSurface) + y * ddsd.lPitch;
        memcpy(idxBuf + y * 64, src, 64);
        for (int x = 0; x < 64; ++x) {
            if (src[x] != 0) {
                if (x < minX) minX = x;
                if (y < minY) minY = y;
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
            }
        }
    }
    unlockFn(g_curScratchSurf, nullptr);

    if (maxX < minX || maxY < minY) {
        // Sprite not loaded or blank -> fallback without caching
        return g_curArrow;
    }

    int srcW = maxX - minX + 1;
    int srcH = maxY - minY + 1;
    int monH = GetSystemMetrics(SM_CYSCREEN);
    int scale = (monH >= 480) ? (monH / 480) : 1;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;

    // Keep cursor <= 64x64 so Windows 11 / GPU MPO keeps it in the true 240Hz
    // hardware cursor plane (cursors > 64x64 fall back to DWM software compositing
    // and flicker/clone over dgVoodoo2 D3D11 flip surfaces!).
    while (scale > 1 && (srcW * scale > 64 || srcH * scale > 64)) {
        --scale;
    }
    int dstW = srcW * scale;
    int dstH = srcH * scale;

    BITMAPV5HEADER bi{};
    bi.bV5Size        = sizeof(BITMAPV5HEADER);
    bi.bV5Width       = dstW;
    bi.bV5Height      = -dstH; // top-down DIB
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000;
    bi.bV5GreenMask   = 0x0000FF00;
    bi.bV5BlueMask    = 0x000000FF;
    bi.bV5AlphaMask   = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !bits) {
        if (hColor) DeleteObject(hColor);
        return g_curArrow;
    }

    // Build proper 1bpp AND-mask (WORD-aligned scanlines):
    //   bit = 1 -> transparent (preserves background, eliminates black box on Win11!)
    //   bit = 0 -> opaque (renders color pixel)
    int maskStride = ((dstW + 15) / 16) * 2;
    std::vector<uint8_t> maskBits(static_cast<size_t>(maskStride * dstH), 0xFF);

    auto* dst = static_cast<uint32_t*>(bits);
    for (int y = 0; y < dstH; ++y) {
        int sy = minY + (y / scale);
        uint8_t* maskRow = maskBits.data() + y * maskStride;
        for (int x = 0; x < dstW; ++x) {
            int sx = minX + (x / scale);
            uint8_t idx = idxBuf[sy * 64 + sx];
            if (idx == 0) {
                dst[y * dstW + x] = 0x00000000u;
                // mask bit stays 1 (transparent)
            } else {
                const PALETTEENTRY& pe = pal[idx];
                dst[y * dstW + x] = (0xFFu << 24) |
                                    (static_cast<uint32_t>(pe.peRed)   << 16) |
                                    (static_cast<uint32_t>(pe.peGreen) << 8)  |
                                    static_cast<uint32_t>(pe.peBlue);
                maskRow[x >> 3] &= static_cast<uint8_t>(~(0x80u >> (x & 7)));
            }
        }
    }

    HBITMAP hMask = CreateBitmap(dstW, dstH, 1, 1, maskBits.data());
    int localHsX = 32 - minX;
    int localHsY = 32 - minY;
    if (localHsX < 0) localHsX = 0;
    if (localHsY < 0) localHsY = 0;
    if (localHsX >= srcW) localHsX = srcW - 1;
    if (localHsY >= srcH) localHsY = srcH - 1;

    ICONINFO ii{};
    ii.fIcon    = FALSE; // cursor
    ii.xHotspot = static_cast<DWORD>(localHsX * scale);
    ii.yHotspot = static_cast<DWORD>(localHsY * scale);
    ii.hbmMask  = hMask;
    ii.hbmColor = hColor;

    HCURSOR hCur = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    if (hMask) DeleteObject(hMask);

    if (!hCur) return g_curArrow;
    g_nativeCursorCache[key] = hCur;
    return hCur;
}

static HCURSOR WINAPI Hook_SetCursor(HCURSOR hCursor) {
    // Replace the game's SetCursor(NULL) calls (which hid the Windows cursor)
    // with our active native 240-Hz hardware cursor (with original War Wind II art!),
    // EXCEPT when the engine explicitly hides the cursor (e.g. Smacker cutscenes: 0x4DC0E0 <= 0).
    if (hCursor == nullptr) {
        if (*reinterpret_cast<int8_t*>(0x004DC0E0) <= 0) {
            return g_origSetCursor(nullptr);
        }
        return g_origSetCursor(g_curActive ? g_curActive : g_curArrow);
    }
    return g_origSetCursor(hCursor);
}

static void __cdecl Hook_SetGameCursor(uint32_t resId, int startFrame, int endFrame, int loopCount, int animMode) {
    if (g_config.logCursorIds && g_loggedCursorIds.insert(resId).second) {
        Log("[CURSOR] SetGameCursor resId=0x%08X (frames %d..%d, loop=%d, mode=%d)",
            resId, startFrame, endFrame, loopCount, animMode);
    }
    // Call original first so the engine updates cursor hotspot (0x4dc0e5/0x4dc0e7) & frame bounds
    if (g_trampolineSetGameCursor) {
        g_trampolineSetGameCursor(resId, startFrame, endFrame, loopCount, animMode);
    }
    HCURSOR newCur = BuildNativeGameCursor(resId, startFrame);
    if (newCur != g_curActive) {
        g_curActive = newCur;
        if (g_origSetCursor) {
            g_origSetCursor(g_curActive);
        }
    }
}

static void ApplyHardwareCursorPatch() {
    if (!g_config.hardwareCursor) return;

    g_curArrow  = LoadCursorA(nullptr, IDC_ARROW);
    g_curActive = g_curArrow;

    // 1. Suppress software cursor erase (0x44c180) and draw (0x44c1d0)
    static const uint8_t kOrigErase[2] = { 0x53, 0x56 }; // push ebx; push esi
    static const uint8_t kOrigDraw[1]  = { 0x56 };       // push esi
    static const uint8_t kRet[1]       = { 0xC3 };       // ret
    if (!PatchBytes(0x0044C180, kOrigErase, kRet, 1, "HwCursor: disable EraseSoftwareCursor")) return;
    if (!PatchBytes(0x0044C1D0, kOrigDraw,  kRet, 1, "HwCursor: disable DrawSoftwareCursor"))  return;

    // 2. Hook IAT USER32!SetCursor (0x008F55F4) so SetCursor(NULL) shows hardware cursor
    PatchPointer(0x008F55F4, reinterpret_cast<void*>(&Hook_SetCursor),
                 reinterpret_cast<void**>(&g_origSetCursor), "HwCursor: USER32!SetCursor");

    // 3. Build 16-byte executable trampoline for SetGameCursor (0x0044C260)
    // Original prologue (7 bytes):
    //   44c260: 53                push ebx
    //   44c261: 56                push esi
    //   44c262: e8 19 01 00 00    call 0x0044c380
    //   44c267: ... (resume here)
    static const uint8_t kOrigSetGameCursor[7] = { 0x53, 0x56, 0xE8, 0x19, 0x01, 0x00, 0x00 };
    if (memcmp(reinterpret_cast<void*>(0x0044C260), kOrigSetGameCursor, 7) == 0) {
        auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (stub) {
            stub[0] = 0x53; // push ebx
            stub[1] = 0x56; // push esi
            // call 0x0044c380
            stub[2] = 0xE8;
            int32_t relCall = static_cast<int32_t>(0x0044C380 - (reinterpret_cast<uintptr_t>(stub + 2) + 5));
            memcpy(stub + 3, &relCall, 4);
            // jmp 0x0044c267
            stub[7] = 0xE9;
            int32_t relBack = static_cast<int32_t>(0x0044C267 - (reinterpret_cast<uintptr_t>(stub + 7) + 5));
            memcpy(stub + 8, &relBack, 4);
            FlushInstructionCache(GetCurrentProcess(), stub, 16);

            g_trampolineSetGameCursor = reinterpret_cast<SetGameCursorFn>(stub);

            // Patch 0x0044C260: jmp Hook_SetGameCursor; nop; nop
            uint8_t detour[7] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90 };
            int32_t relHook = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&Hook_SetGameCursor) - (0x0044C260 + 5));
            memcpy(detour + 1, &relHook, 4);
            PatchBytes(0x0044C260, kOrigSetGameCursor, detour, 7, "HwCursor: detour SetGameCursor");
        }
    }

    // Ensure Windows cursor is visible immediately
    if (g_origSetCursor) g_origSetCursor(g_curActive);
}

// ============================================================================
// Feature 4 (Milestone 2): Continuous Smooth Camera (1-tile + diagonal scroll)
// ============================================================================

using InGameTickFn      = void(__cdecl*)();
using GetMaxCamXFn      = int(__cdecl*)();
using RedrawMapViewFn   = void(__cdecl*)(int arg);

static LARGE_INTEGER g_qpcFreq = {};
static LARGE_INTEGER g_lastCamTime = {};
static double g_scrollAccumX = 0.0;
static double g_scrollAccumY = 0.0;
static bool g_wasScrolling = false;

int g_camSubPxX = 0;
int g_camSubPxY = 0;
uint32_t g_simTickCounter = 0;
double g_interpAlpha = 1.0;
bool g_inInterpRender = false;
bool g_tacticalPaused = false;

static bool g_renderOnlyPass = false;
static bool g_didInterpThisTick = false;
static LARGE_INTEGER g_lastSimQpc{};
static LARGE_INTEGER g_lastRenderQpc{};

static inline bool ShouldSkipSim() {
    return g_renderOnlyPass || g_tacticalPaused;
}

// ============================================================================
// Tactical Pause Banner ("PAUSED" in crisp 5x7 pixel font, palette-adaptive)
// ============================================================================

static uint8_t FindClosestPaletteColor(int targetR, int targetG, int targetB) {
    const PALETTEENTRY* pal = reinterpret_cast<const PALETTEENTRY*>(0x008CD480);
    uint8_t bestIdx = 1;
    int bestDist = 0x7FFFFFFF;
    for (int i = 1; i < 255; ++i) {
        int dr = static_cast<int>(pal[i].peRed)   - targetR;
        int dg = static_cast<int>(pal[i].peGreen) - targetG;
        int db = static_cast<int>(pal[i].peBlue)  - targetB;
        int dist = dr * dr + dg * dg + db * db;
        if (dist < bestDist) {
            bestDist = dist;
            bestIdx = static_cast<uint8_t>(i);
        }
    }
    return bestIdx;
}

void DrawTacticalPauseBanner() {
    bool showSpeedBadge = (!g_tacticalPaused && g_config.gameSpeedHotkeys && g_gameSpeedIdx != 1);
    if (!g_tacticalPaused && !showSpeedBadge) return;
    int gs   = *reinterpret_cast<int*>(0x004C6D3C);
    int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
    int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
    int pop1 = *reinterpret_cast<int*>(0x004C5F98);
    int pop2 = *reinterpret_cast<int*>(0x004C5F9C);
    uint16_t escFlag = *reinterpret_cast<uint16_t*>(0x004C60F4);
    if (gs != 5 || dlg1 != 0 || dlg2 != 0 || pop1 != 0 || pop2 != 0 || escFlag != 0) return;

    using FillRectFn = void(__cdecl*)(int x, int y, int w, int h, uint32_t color);
    using DrawRectFn = void(__cdecl*)(int x1, int y1, int x2, int y2, int thick, int color);
    auto fillRect = reinterpret_cast<FillRectFn>(0x0044D100);
    auto drawRect = reinterpret_cast<DrawRectFn>(0x0044D3B0);

    bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
    int viewW = g_config.widescreen ? (hudOn ? 688 : 832) : (hudOn ? 480 : 624);

    if (showSpeedBadge) {
        // Compact 5x7 glyphs for '0','1','2','3','5','.','X'
        auto getGlyph = [](char ch, uint8_t out[7]) {
            static const uint8_t k0[7] = { 0x0E,0x11,0x13,0x15,0x19,0x11,0x0E };
            static const uint8_t k1[7] = { 0x04,0x0C,0x04,0x04,0x04,0x04,0x0E };
            static const uint8_t k2[7] = { 0x0E,0x11,0x01,0x06,0x08,0x10,0x1F };
            static const uint8_t k3[7] = { 0x0E,0x11,0x01,0x06,0x01,0x11,0x0E };
            static const uint8_t k5[7] = { 0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E };
            static const uint8_t kD[7] = { 0x00,0x00,0x00,0x00,0x00,0x0C,0x0C };
            static const uint8_t kX[7] = { 0x11,0x11,0x0A,0x04,0x0A,0x11,0x11 };
            const uint8_t* src = k0;
            if (ch == '1') src = k1; else if (ch == '2') src = k2; else if (ch == '3') src = k3;
            else if (ch == '5') src = k5; else if (ch == '.') src = kD; else if (ch == 'X') src = kX;
            memcpy(out, src, 7);
        };
        const char* lbl = kSpeedLabels[g_gameSpeedIdx]; // 4 chars e.g. "2.0X"
        int boxW = 36, boxH = 13;
        int bx = 8 + viewW - boxW - 6;
        int by = 30;
        uint8_t bgCol     = FindClosestPaletteColor(16, 14, 18);
        uint8_t borderCol = FindClosestPaletteColor(120, 210, 255);
        uint8_t textCol   = FindClosestPaletteColor(220, 245, 255);
        fillRect(bx, by, boxW, boxH, bgCol);
        drawRect(bx, by, bx + boxW - 1, by + boxH - 1, 1, borderCol);
        for (int c = 0; c < 4; ++c) {
            uint8_t g[7];
            getGlyph(lbl[c], g);
            int cx = bx + 6 + c * 6;
            for (int r = 0; r < 7; ++r)
                for (int col = 0; col < 5; ++col)
                    if (g[r] & (0x10 >> col)) fillRect(cx + col, by + 3 + r, 1, 1, textCol);
        }
        return;
    }

    // 5x7 bitmap glyphs for P, A, U, S, E, D (MSB = bit 4 .. LSB = bit 0)
    static const uint8_t kGlyphs[6][7] = {
        { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, // P
        { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, // A
        { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, // U
        { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, // S
        { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, // E
        { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E }, // D
    };

    int boxW = 94;
    int boxH = 22;
    int bx = 8 + (viewW - boxW) / 2;
    int by = 32;

    uint8_t bgCol     = FindClosestPaletteColor(16, 14, 18);
    uint8_t borderCol = FindClosestPaletteColor(235, 195, 75);
    uint8_t textCol   = FindClosestPaletteColor(255, 235, 140);

    // Draw live selection brackets on selected units while paused so switching units /
    // pressing Idle Worker / recalling Control Groups gives instant visual feedback!
    uint32_t selHead = *reinterpret_cast<uint32_t*>(0x004C5E58);
    if (selHead >= 1 && selHead <= 2048) {
        int camX = *reinterpret_cast<int*>(0x00743314);
        int camY = *reinterpret_cast<int*>(0x00743318);
        int maxX = 8 + viewW;
        uint8_t selCol  = FindClosestPaletteColor(70, 240, 90);
        uint8_t heroCol = FindClosestPaletteColor(255, 215, 65);
        uint32_t cur = selHead;
        for (int guard = 0; cur >= 1 && cur <= 2048 && guard < 32; ++guard) {
            int sx = 8  + (static_cast<int>(UnitTileX(cur)) - camX) * 24 - g_camSubPxX;
            int sy = 25 + (static_cast<int>(UnitTileY(cur)) - camY) * 24 - g_camSubPxY;
            if (sx >= 8 && sx + 23 < maxX && sy >= 25 && sy + 23 < 456) {
                uint8_t col = (UnitCategory(cur) == 2) ? heroCol : selCol;
                drawRect(sx, sy, sx + 23, sy + 23, 1, col);
            }
            cur = UnitSelNextRef(cur);
        }
    }

    fillRect(bx, by, boxW, boxH, bgCol);
    drawRect(bx, by, bx + boxW - 1, by + boxH - 1, 1, borderCol);

    // Draw "PAUSED" at 2x pixel scale (each char 10x14, +2px spacing = 70px total)
    int startX = bx + (boxW - 70) / 2;
    int startY = by + 4;
    for (int c = 0; c < 6; ++c) {
        int cx = startX + c * 12;
        for (int row = 0; row < 7; ++row) {
            uint8_t bits = kGlyphs[c][row];
            for (int col = 0; col < 5; ++col) {
                if (bits & (0x10 >> col)) {
                    fillRect(cx + col * 2, startY + row * 2, 2, 2, textCol);
                }
            }
        }
    }
}

static bool IsOurWindowFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static bool g_mmbPanning = false;
static int16_t g_mmbLastX = 0;
static int16_t g_mmbLastY = 0;

static void UpdateSmoothCamera() {
    if (!IsOurWindowFocused()) {
        g_wasScrolling = false;
        g_mmbPanning = false;
        g_scrollAccumX = g_scrollAccumY = 0.0;
        g_camSubPxX = g_camSubPxY = 0;
        return;
    }

    // Do not scroll while chat input or modal dialogs are active
    uint8_t chatActive = *reinterpret_cast<uint8_t*>(0x004DC878);
    int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
    int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
    if (chatActive != 0 || dlg1 != 0 || dlg2 != 0) {
        g_wasScrolling = false;
        g_mmbPanning = false;
        g_scrollAccumX = g_scrollAccumY = 0.0;
        g_camSubPxX = g_camSubPxY = 0;
        return;
    }

    // Middle-Mouse-Button Camera Drag (Panning)
    if (g_config.middleMousePan && (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0) {
        int16_t curX = *reinterpret_cast<int16_t*>(0x004DC0E1);
        int16_t curY = *reinterpret_cast<int16_t*>(0x004DC0E3);
        if (!g_mmbPanning) {
            g_mmbPanning = true;
            g_mmbLastX = curX;
            g_mmbLastY = curY;
        } else {
            int movePxX = static_cast<int>(g_mmbLastX - curX);
            int movePxY = static_cast<int>(g_mmbLastY - curY);
            g_mmbLastX = curX;
            g_mmbLastY = curY;
            if (movePxX != 0 || movePxY != 0) {
                g_scrollAccumX += static_cast<double>(movePxX) / 24.0;
                g_scrollAccumY += static_cast<double>(movePxY) / 24.0;
                auto* camX = reinterpret_cast<int*>(0x00743314);
                auto* camY = reinterpret_cast<int*>(0x00743318);
                int oldX = *camX, oldY = *camY;
                int maxX = reinterpret_cast<GetMaxCamXFn>(0x0046DC00)();
                int mapH = *reinterpret_cast<int*>(0x004C61AC);
                int maxY = (mapH > 18) ? (mapH - 18) : 0;
                int stepX = 0, stepY = 0;
                while (g_scrollAccumX >= 1.0) { g_scrollAccumX -= 1.0; ++stepX; }
                while (g_scrollAccumX <  0.0) { g_scrollAccumX += 1.0; --stepX; }
                while (g_scrollAccumY >= 1.0) { g_scrollAccumY -= 1.0; ++stepY; }
                while (g_scrollAccumY <  0.0) { g_scrollAccumY += 1.0; --stepY; }
                int nx = oldX + stepX;
                int ny = oldY + stepY;
                if (nx < 0)     { nx = 0;    g_scrollAccumX = 0.0; }
                if (nx >= maxX) { nx = maxX; g_scrollAccumX = 0.0; }
                if (ny < 0)     { ny = 0;    g_scrollAccumY = 0.0; }
                if (ny >= maxY) { ny = maxY; g_scrollAccumY = 0.0; }
                *camX = nx;
                *camY = ny;
                if (g_config.subTileCamera) {
                    g_camSubPxX = static_cast<int>(g_scrollAccumX * 24.0);
                    g_camSubPxY = static_cast<int>(g_scrollAccumY * 24.0);
                    if (g_camSubPxX < 0)  g_camSubPxX = 0;
                    if (g_camSubPxX > 23) g_camSubPxX = 23;
                    if (g_camSubPxY < 0)  g_camSubPxY = 0;
                    if (g_camSubPxY > 23) g_camSubPxY = 23;
                }
                if (nx != oldX || ny != oldY) {
                    int arg = *reinterpret_cast<int*>(0x004C6D4C);
                    reinterpret_cast<RedrawMapViewFn>(0x0046B8D0)(arg);
                    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
                }
            }
        }
        QueryPerformanceCounter(&g_lastCamTime);
        return;
    } else {
        g_mmbPanning = false;
    }

    int dx = 0, dy = 0;
    bool left  = (GetAsyncKeyState(VK_LEFT)  & 0x8000) != 0 || (g_config.wasdScrolling && g_config.keyScrollLeft  != 0 && (GetAsyncKeyState(static_cast<int>(g_config.keyScrollLeft))  & 0x8000) != 0);
    bool right = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0 || (g_config.wasdScrolling && g_config.keyScrollRight != 0 && (GetAsyncKeyState(static_cast<int>(g_config.keyScrollRight)) & 0x8000) != 0);
    bool up    = (GetAsyncKeyState(VK_UP)    & 0x8000) != 0 || (g_config.wasdScrolling && g_config.keyScrollUp    != 0 && (GetAsyncKeyState(static_cast<int>(g_config.keyScrollUp))    & 0x8000) != 0);
    bool down  = (GetAsyncKeyState(VK_DOWN)  & 0x8000) != 0 || (g_config.wasdScrolling && g_config.keyScrollDown  != 0 && (GetAsyncKeyState(static_cast<int>(g_config.keyScrollDown))  & 0x8000) != 0);

    if (left)  dx -= 1;
    if (right) dx += 1;
    if (up)    dy -= 1;
    if (down)  dy += 1;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    double dt = 0.0;
    if (g_lastCamTime.QuadPart != 0 && g_qpcFreq.QuadPart != 0) {
        dt = static_cast<double>(now.QuadPart - g_lastCamTime.QuadPart) / static_cast<double>(g_qpcFreq.QuadPart);
        if (dt > 0.1) dt = 0.1; // clamp after pauses/stutters
    }
    g_lastCamTime = now;

    if (dx == 0 && dy == 0) {
        g_wasScrolling = false;
        // Smoothly ease any residual sub-tile pixel offset back to 0 so tile clicking is 1:1
        if (g_config.subTileCamera && (g_camSubPxX != 0 || g_camSubPxY != 0)) {
            double ease = 18.0 * dt; // ~40ms settle
            if (g_scrollAccumX > 0.0) {
                g_scrollAccumX -= ease;
                if (g_scrollAccumX < 0.0) g_scrollAccumX = 0.0;
            }
            if (g_scrollAccumY > 0.0) {
                g_scrollAccumY -= ease;
                if (g_scrollAccumY < 0.0) g_scrollAccumY = 0.0;
            }
            g_camSubPxX = static_cast<int>(g_scrollAccumX * 24.0);
            g_camSubPxY = static_cast<int>(g_scrollAccumY * 24.0);
            if (g_camSubPxX < 0)  g_camSubPxX = 0;
            if (g_camSubPxX > 23) g_camSubPxX = 23;
            if (g_camSubPxY < 0)  g_camSubPxY = 0;
            if (g_camSubPxY > 23) g_camSubPxY = 23;
        } else {
            g_scrollAccumX = g_scrollAccumY = 0.0;
            g_camSubPxX = g_camSubPxY = 0;
        }
        return;
    }

    auto* camX = reinterpret_cast<int*>(0x00743314);
    auto* camY = reinterpret_cast<int*>(0x00743318);
    int oldX = *camX;
    int oldY = *camY;

    int maxX = reinterpret_cast<GetMaxCamXFn>(0x0046DC00)();
    int mapH = *reinterpret_cast<int*>(0x004C61AC);
    int maxY = (mapH > 18) ? (mapH - 18) : 0;

    int stepX = 0;
    int stepY = 0;

    if (g_config.subTileCamera) {
        // Continuous sub-tile pixel scrolling: g_scrollAccumX/Y live in [0.0, 1.0) tiles (= 0..23px)
        double speed = static_cast<double>(g_config.cameraScrollSpeed);
        if (!g_wasScrolling) {
            // Immediate responsive nudge (6px = 0.25 tile) on initial press
            g_scrollAccumX += static_cast<double>(dx) * 0.25;
            g_scrollAccumY += static_cast<double>(dy) * 0.25;
            g_wasScrolling = true;
        } else {
            g_scrollAccumX += static_cast<double>(dx) * speed * dt;
            g_scrollAccumY += static_cast<double>(dy) * speed * dt;
        }

        while (g_scrollAccumX >= 1.0) { g_scrollAccumX -= 1.0; ++stepX; }
        while (g_scrollAccumX <  0.0) { g_scrollAccumX += 1.0; --stepX; }
        while (g_scrollAccumY >= 1.0) { g_scrollAccumY -= 1.0; ++stepY; }
        while (g_scrollAccumY <  0.0) { g_scrollAccumY += 1.0; --stepY; }
    } else {
        if (!g_wasScrolling) {
            g_scrollAccumX = static_cast<double>(dx);
            g_scrollAccumY = static_cast<double>(dy);
            g_wasScrolling = true;
        } else {
            double speed = static_cast<double>(g_config.cameraScrollSpeed);
            g_scrollAccumX += static_cast<double>(dx) * speed * dt;
            g_scrollAccumY += static_cast<double>(dy) * speed * dt;
        }
        stepX = static_cast<int>(g_scrollAccumX);
        stepY = static_cast<int>(g_scrollAccumY);
        g_scrollAccumX -= static_cast<double>(stepX);
        g_scrollAccumY -= static_cast<double>(stepY);
        g_camSubPxX = g_camSubPxY = 0;
    }

    int newX = oldX + stepX;
    int newY = oldY + stepY;
    if (newX < 0)    { newX = 0;    if (g_config.subTileCamera) g_scrollAccumX = 0.0; }
    if (newX > maxX) { newX = maxX; if (g_config.subTileCamera) g_scrollAccumX = 0.0; }
    if (newY < 0)    { newY = 0;    if (g_config.subTileCamera) g_scrollAccumY = 0.0; }
    if (newY > maxY) { newY = maxY; if (g_config.subTileCamera) g_scrollAccumY = 0.0; }

    if (g_config.subTileCamera) {
        if (newX >= maxX) g_scrollAccumX = 0.0;
        if (newY >= maxY) g_scrollAccumY = 0.0;
        g_camSubPxX = static_cast<int>(g_scrollAccumX * 24.0);
        g_camSubPxY = static_cast<int>(g_scrollAccumY * 24.0);
        if (g_camSubPxX < 0)  g_camSubPxX = 0;
        if (g_camSubPxX > 23) g_camSubPxX = 23;
        if (g_camSubPxY < 0)  g_camSubPxY = 0;
        if (g_camSubPxY > 23) g_camSubPxY = 23;
    }

    if (newX != oldX || newY != oldY) {
        *camX = newX;
        *camY = newY;
        *reinterpret_cast<int*>(0x0072B184) = newX / 4;
        *reinterpret_cast<int*>(0x0072B180) = newY / 4;
        if (*reinterpret_cast<uint16_t*>(0x004C94B8) == 2) {
            *reinterpret_cast<uint32_t*>(0x004C5E7C) = 0xFF;
        }
        int arg = *reinterpret_cast<int*>(0x004C6D4C);
        reinterpret_cast<RedrawMapViewFn>(0x0046B8D0)(arg);
    }
}

// ============================================================================
// Feature 4b & 4c: Tactical Pause (Spacebar) & True 60-FPS (0x46CCD0 Split)
// ============================================================================

using VoidFn      = void(__cdecl*)();
using IntArgFn    = void(__cdecl*)(int);

// InGameTick (0x46fc10) singleplayer simulation hooks
static void __cdecl Hook_TickAudio() {
    if (g_tacticalPaused) return;
    reinterpret_cast<VoidFn>(0x00422730)();
}

static void __cdecl Hook_Call46CCD0() {
    auto* pTick = reinterpret_cast<uint32_t*>(0x005C44BC);
    uint32_t savedTick = *pTick;
    g_interpAlpha = 1.0;
    reinterpret_cast<VoidFn>(0x0046CCD0)();
    if (g_tacticalPaused) {
        *pTick = savedTick;
    }
    DrawTacticalPauseBanner();
}

static void __cdecl Hook_TickClanUnits(int clanId) {
    if (g_tacticalPaused) return;
    reinterpret_cast<IntArgFn>(0x0047BB40)(clanId);
}

static void __cdecl Hook_TickBuildings() {
    if (!g_tacticalPaused) {
        reinterpret_cast<VoidFn>(0x0049E650)();
        ++g_simTickCounter;
        QueryPerformanceCounter(&g_lastSimQpc);
        g_didInterpThisTick = false;
    }
}

// 0x46CCD0 simulation & queue sub-call wrappers:
// Both 60-FPS intermediate frames (g_renderOnlyPass) AND Tactical Pause (g_tacticalPaused)
// freeze ALL simulation (including 0x40CCA0 which advances unit movement & animations!)
// while keeping the existing entity/minimap queues (0x743390 / 0x5C44D0) intact so 100% of
// units, buildings, trees & projectiles remain visible and camera-locked!
using ResetQueueFn = void(__cdecl*)(int a, int b, void* queue);
static void __cdecl Hook_ResetQueue(int a, int b, void* queue) {
    if (ShouldSkipSim()) return;
    reinterpret_cast<ResetQueueFn>(0x0047D9F0)(a, b, queue);
}
static void __cdecl Hook_PopulateMapObjs() {
    if (ShouldSkipSim()) return;
    reinterpret_cast<VoidFn>(0x0049DC00)();
}
static void __cdecl Hook_SimFog1()     { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x00483070)(); }
static void __cdecl Hook_SimFog2()     { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x00483660)(); }
static void __cdecl Hook_SimEcon(int a){ if (!ShouldSkipSim()) reinterpret_cast<IntArgFn>(0x00489EE0)(a); }
static void __cdecl Hook_SimEff1()     { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x0040CB50)(); }
static void __cdecl Hook_PopulateEntities() {
    if (ShouldSkipSim()) return;
    reinterpret_cast<VoidFn>(0x0040CCA0)();
}
static void __cdecl Hook_SimAI1()      { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x0046CAF0)(); }
static void __cdecl Hook_SimAI2()      { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x0046CB80)(); }
static void __cdecl Hook_SimAI3()      { if (!ShouldSkipSim()) reinterpret_cast<VoidFn>(0x0046CC10)(); }

static void __cdecl Hook_SimProjectiles() {
    if (ShouldSkipSim()) return; // projectiles stay frozen in 0x743390 queue!
    reinterpret_cast<VoidFn>(0x0047AA60)();
}

// Render a full native frame via the REAL 0x46CCD0 with simulation gated off!
// Preserves 100% of native overlays (Esc menu, red move-target sprites, boat-unload
// popups, drag-selection box, tooltips, HUD, minimap) while running at 60 FPS!
static void RenderNativeFrameOnly(double alpha, bool doPresent) {
    auto* pTick    = reinterpret_cast<uint32_t*>(0x005C44BC);
    auto* pFlash   = reinterpret_cast<int*>(0x004C5E94);
    auto* pPing    = reinterpret_cast<int*>(0x004C6754);
    auto* pPulse   = reinterpret_cast<uint8_t*>(0x004DC8EC);
    auto* pHelpTmr = reinterpret_cast<int*>(0x004C6128);

    uint32_t savedTick    = *pTick;
    int      savedFlash   = *pFlash;
    int      savedPing    = *pPing;
    uint8_t  savedPulse   = *pPulse;
    int      savedHelpTmr = *pHelpTmr;

    // Force full HUD redraw on both flip-chain buffers so there is zero HUD flicker
    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;

    g_renderOnlyPass = true;
    g_inInterpRender = true;
    g_interpAlpha    = g_tacticalPaused ? 1.0 : alpha;

    reinterpret_cast<VoidFn>(0x0046CCD0)();
    DrawTacticalPauseBanner();

    g_inInterpRender = false;
    g_renderOnlyPass = false;

    *pTick  = savedTick;
    *pFlash = savedFlash;
    *pPing  = savedPing;
    *pPulse = savedPulse;
    // Preserve timed status-bar help messages (positive countdown) across 60-FPS interp frames
    // so they don't expire 4x too fast, while still allowing hover tooltips (-1) to update live!
    if (savedHelpTmr > 0 && *pHelpTmr >= 0 && *pHelpTmr < savedHelpTmr) {
        *pHelpTmr = savedHelpTmr;
    }

    if (doPresent) {
        reinterpret_cast<VoidFn>(0x0044CEF0)();
    }
}

static void __cdecl Hook_TickPresent() {
    if (g_config.interpolate60Fps && g_didInterpThisTick) {
        int gs   = *reinterpret_cast<int*>(0x004C6D3C);
        int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
        int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
        int pop1 = *reinterpret_cast<int*>(0x004C5F98);
        int pop2 = *reinterpret_cast<int*>(0x004C5F9C);
        uint16_t escFlag = *reinterpret_cast<uint16_t*>(0x004C60F4);
        if (gs == 5 && dlg1 == 0 && dlg2 == 0 && pop1 == 0 && pop2 == 0 && escFlag == 0) {
            RenderNativeFrameOnly(1.0, false);
        }
        QueryPerformanceCounter(&g_lastRenderQpc);
        g_didInterpThisTick = false;
    } else if (g_config.interpolate60Fps) {
        QueryPerformanceCounter(&g_lastRenderQpc);
    }
    reinterpret_cast<VoidFn>(0x0044CEF0)();
}

static void __cdecl Hook_InGameTick() {
    // Auto-reset tactical pause & speed when leaving a mission
    int gsCheck = *reinterpret_cast<int*>(0x004C6D3C);
    if (gsCheck != 5 && gsCheck != 6 && gsCheck != 7 && gsCheck != 10) {
        g_tacticalPaused = false;
        g_gameSpeedIdx   = 1;
    }

    uint32_t prevPacer = *reinterpret_cast<uint32_t*>(0x004C6154);
    reinterpret_cast<InGameTickFn>(0x0046FC10)();
    uint32_t newPacer  = *reinterpret_cast<uint32_t*>(0x004C6154);

    // Apply singleplayer game speed multiplier (adjusts the +62ms pacer cleanly)
    if (g_config.gameSpeedHotkeys && g_gameSpeedIdx != 1 &&
        *reinterpret_cast<int*>(0x004B3038) != 1 && newPacer != prevPacer) {
        *reinterpret_cast<uint32_t*>(0x004C6154) = newPacer - 62u + kSpeedTickMs[g_gameSpeedIdx];
    }

    UpdateSmoothCamera();

    // Decoupled 60-FPS native rendering between simulation ticks!
    if (g_config.interpolate60Fps && g_qpcFreq.QuadPart != 0) {
        int gameState = *reinterpret_cast<int*>(0x004C6D3C);
        int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
        int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
        int pop1 = *reinterpret_cast<int*>(0x004C5F98);
        int pop2 = *reinterpret_cast<int*>(0x004C5F9C);
        uint8_t paused   = *reinterpret_cast<uint8_t*>(0x004C6040);
        uint16_t escFlag = *reinterpret_cast<uint16_t*>(0x004C60F4);
        uint8_t queueReady = *reinterpret_cast<uint8_t*>(0x007433A4);
        if (gameState == 5 && dlg1 == 0 && dlg2 == 0 && pop1 == 0 && pop2 == 0 &&
            paused == 0 && escFlag == 0 && queueReady != 0) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double stepSec = static_cast<double>(kSpeedTickMs[g_gameSpeedIdx]) / 1000.0;
            double sinceSim = (g_lastSimQpc.QuadPart != 0)
                ? static_cast<double>(now.QuadPart - g_lastSimQpc.QuadPart) / static_cast<double>(g_qpcFreq.QuadPart)
                : 0.0;
            if (!g_tacticalPaused && sinceSim > (stepSec + 0.030)) {
                // Simulation paused externally (Esc menu, Save/Load, Options, Objectives) -> never overwrite!
                return;
            }
            double dtRender = static_cast<double>(now.QuadPart - g_lastRenderQpc.QuadPart) / static_cast<double>(g_qpcFreq.QuadPart);
            if (dtRender >= 0.0160) { // rock-solid 60 FPS
                g_lastRenderQpc = now;
                double a = g_tacticalPaused ? 1.0 : (sinceSim / stepSec);
                if (a < 0.0) a = 0.0;
                if (a > 1.0) a = 1.0;
                g_didInterpThisTick = true;
                RenderNativeFrameOnly(a, true);
            }
        }
    }
}

static void PatchRelCall(uintptr_t site, const uint8_t* orig5, void* fn, const char* label) {
    uint8_t p[5] = { 0xE8, 0, 0, 0, 0 };
    int32_t r = static_cast<int32_t>(reinterpret_cast<uintptr_t>(fn) - (site + 5));
    memcpy(p + 1, &r, 4);
    PatchBytes(site, orig5, p, 5, label);
}

static void __cdecl Hook_EdgeScroll() {
    if (g_mmbPanning) return; // prevent native screen-edge scrolling from fighting middle-mouse drag!
    reinterpret_cast<VoidFn>(0x0046DCA0)();
}

static void ApplySmoothCameraPatch() {
    if (!g_config.smoothCamera && !g_config.interpolate60Fps && !g_config.tacticalPause &&
        !g_config.gameSpeedHotkeys && !g_config.middleMousePan) return;

    QueryPerformanceFrequency(&g_qpcFreq);
    QueryPerformanceCounter(&g_lastCamTime);
    g_lastSimQpc = g_lastCamTime;
    g_lastRenderQpc = g_lastCamTime;

    // Request 1ms Windows timer precision for stable 60 FPS pacing
    if (HMODULE hWinmm = LoadLibraryA("winmm.dll")) {
        using TimeBeginFn = UINT(WINAPI*)(UINT);
        if (auto fn = reinterpret_cast<TimeBeginFn>(GetProcAddress(hWinmm, "timeBeginPeriod"))) {
            fn(1);
        }
    }

    // 477125: e8 e6 8a ff ff   call 0x0046fc10 (InGameTick)
    static const uint8_t kOrigCall[5] = { 0xE8, 0xE6, 0x8A, 0xFF, 0xFF };
    PatchRelCall(0x00477125, kOrigCall, reinterpret_cast<void*>(&Hook_InGameTick),
                  "SmoothCamera/Pause/60FPS: hook InGameTick (0x477125)");

    if (g_config.middleMousePan) {
        // 46ff1f: e8 7c dd ff ff   call 0x0046dca0 (native screen-edge camera scroll)
        static const uint8_t kOrigEdge[5] = { 0xE8, 0x7C, 0xDD, 0xFF, 0xFF };
        PatchRelCall(0x0046FF1F, kOrigEdge, reinterpret_cast<void*>(&Hook_EdgeScroll),
                     "Camera: suppress edge-scroll during MMB pan (0x46ff1f)");
    }

    if (g_config.interpolate60Fps || g_config.tacticalPause) {
        // Wrap InGameTick singleplayer simulation & render calls
        static const uint8_t kOrigAudio[5]  = { 0xE8, 0x57, 0x29, 0xFB, 0xFF };
        static const uint8_t kOrigFrame[5]  = { 0xE8, 0xF2, 0xCE, 0xFF, 0xFF };
        static const uint8_t kOrigUnits[5]  = { 0xE8, 0x54, 0xBD, 0x00, 0x00 };
        static const uint8_t kOrigBldgs[5]  = { 0xE8, 0x54, 0xE8, 0x02, 0x00 };
        static const uint8_t kOrigPres[5]   = { 0xE8, 0xC7, 0xCF, 0xFD, 0xFF };
        PatchRelCall(0x0046FDD4, kOrigAudio, reinterpret_cast<void*>(&Hook_TickAudio),     "Pause/60FPS: wrap TickAudio (0x46fdd4)");
        PatchRelCall(0x0046FDD9, kOrigFrame, reinterpret_cast<void*>(&Hook_Call46CCD0),    "Pause/60FPS: wrap 0x46CCD0 (0x46fdd9)");
        PatchRelCall(0x0046FDE7, kOrigUnits, reinterpret_cast<void*>(&Hook_TickClanUnits), "Pause/60FPS: wrap TickClanUnits (0x46fde7)");
        PatchRelCall(0x0046FDF7, kOrigBldgs, reinterpret_cast<void*>(&Hook_TickBuildings), "Pause/60FPS: wrap TickBuildings (0x46fdf7)");
        PatchRelCall(0x0046FF24, kOrigPres,  reinterpret_cast<void*>(&Hook_TickPresent),   "Pause/60FPS: wrap TickPresent (0x46ff24)");

        // Gate queue resets & simulation sub-calls inside the real 0x46CCD0 (100% native rendering preserved!)
        static const uint8_t kOrigRstQ1[5] = { 0xE8, 0x7C, 0x07, 0x01, 0x00 };
        static const uint8_t kOrigRstQ2[5] = { 0xE8, 0x68, 0x07, 0x01, 0x00 };
        static const uint8_t kOrigFog1[5]  = { 0xE8, 0xA2, 0x5D, 0x01, 0x00 };
        static const uint8_t kOrigFog2[5]  = { 0xE8, 0x8D, 0x63, 0x01, 0x00 };
        static const uint8_t kOrigEcon[5]  = { 0xE8, 0xE9, 0xCB, 0x01, 0x00 };
        static const uint8_t kOrigEff1[5]  = { 0xE8, 0x51, 0xF8, 0xF9, 0xFF };
        static const uint8_t kOrigEnts[5]  = { 0xE8, 0x97, 0xF9, 0xF9, 0xFF };
        static const uint8_t kOrigProj[5]  = { 0xE8, 0x52, 0xD7, 0x00, 0x00 };
        static const uint8_t kOrigAI1[5]   = { 0xE8, 0xCD, 0xF7, 0xFF, 0xFF };
        static const uint8_t kOrigAI2[5]   = { 0xE8, 0x48, 0xF8, 0xFF, 0xFF };
        static const uint8_t kOrigAI3[5]   = { 0xE8, 0xC0, 0xF8, 0xFF, 0xFF };
        static const uint8_t kOrigMapO[5]  = { 0xE8, 0x8C, 0x08, 0x03, 0x00 };
        PatchRelCall(0x0046D26F, kOrigRstQ1, reinterpret_cast<void*>(&Hook_ResetQueue),      "Pause/60FPS: gate ResetQueue1 (0x46d26f)");
        PatchRelCall(0x0046D283, kOrigRstQ2, reinterpret_cast<void*>(&Hook_ResetQueue),      "Pause/60FPS: gate ResetQueue2 (0x46d283)");
        PatchRelCall(0x0046D2C9, kOrigFog1,  reinterpret_cast<void*>(&Hook_SimFog1),         "Pause/60FPS: gate Fog1 (0x46d2c9)");
        PatchRelCall(0x0046D2CE, kOrigFog2,  reinterpret_cast<void*>(&Hook_SimFog2),         "Pause/60FPS: gate Fog2 (0x46d2ce)");
        PatchRelCall(0x0046D2F2, kOrigEcon,  reinterpret_cast<void*>(&Hook_SimEcon),         "Pause/60FPS: gate Economy (0x46d2f2)");
        PatchRelCall(0x0046D2FA, kOrigEff1,  reinterpret_cast<void*>(&Hook_SimEff1),         "Pause/60FPS: gate UnitSim (0x46d2fa)");
        PatchRelCall(0x0046D304, kOrigEnts,  reinterpret_cast<void*>(&Hook_PopulateEntities),"Pause/60FPS: gate PopulateEntities (0x46d304)");
        PatchRelCall(0x0046D309, kOrigProj,  reinterpret_cast<void*>(&Hook_SimProjectiles),  "Pause/60FPS: gate Projectiles (0x46d309)");
        PatchRelCall(0x0046D31E, kOrigAI1,   reinterpret_cast<void*>(&Hook_SimAI1),          "Pause/60FPS: gate AI1 (0x46d31e)");
        PatchRelCall(0x0046D333, kOrigAI2,   reinterpret_cast<void*>(&Hook_SimAI2),          "Pause/60FPS: gate AI2 (0x46d333)");
        PatchRelCall(0x0046D34B, kOrigAI3,   reinterpret_cast<void*>(&Hook_SimAI3),          "Pause/60FPS: gate AI3 (0x46d34b)");
        PatchRelCall(0x0046D36F, kOrigMapO,  reinterpret_cast<void*>(&Hook_PopulateMapObjs), "Pause/60FPS: gate PopulateMapObjs (0x46d36f)");
    }
}

using GetUnitMaxHpFn     = int32_t(__cdecl*)(uint32_t unitId);
using EnqueueHealthbarFn = void(__cdecl*)(int x, int y, int h, int fillW, int color, int maxW, int border, int zLayer, void* queue);

static uint32_t g_hbLastUnitId = 0;
static int32_t  g_hbLastMaxHp  = 0;

static int32_t __cdecl Hook_GetMaxHpForHealthbar(uint32_t unitId) {
    int32_t maxHp = reinterpret_cast<GetUnitMaxHpFn>(0x00425CB0)(unitId);
    g_hbLastUnitId = unitId;
    g_hbLastMaxHp  = maxHp;
    return maxHp;
}

static void __cdecl Hook_EnqueueHealthbar(int x, int y, int h, int fillW, int color, int maxW, int border, int zLayer, void* queue) {
    if (g_hbLastUnitId >= 1 && g_hbLastUnitId <= 2048) {
        // Exact currentHP < maxHP check for unit healthbars (never hide 99/100 or 1/100 HP due to rounding!)
        int32_t curHp = *reinterpret_cast<int32_t*>(UnitBase(g_hbLastUnitId) + 0xCA);
        int32_t maxHp = g_hbLastMaxHp;
        g_hbLastUnitId = 0;
        if (maxHp <= 0 || curHp <= 0 || curHp >= maxHp) return;
        if (fillW < 1) fillW = 1;
        if (maxW > 1 && fillW >= maxW) fillW = maxW - 1;
    } else {
        // Construction / training progress bars (non-unit-HP path)
        g_hbLastUnitId = 0;
        if (fillW <= 0 || fillW >= maxW) return;
    }
    reinterpret_cast<EnqueueHealthbarFn>(0x0047DC00)(x, y, h, fillW, color, maxW, border, zLayer, queue);
}

static void ApplySkipIntroPatch() {
    if (g_config.alwaysShowHealthbars) {
        // 477ad6: 0f 85 51 01 00 00   jne 0x477c2d (hides healthbar outside combat / idle)
        // 477ae2: 0f 85 45 01 00 00   jne 0x477c2d (hides healthbar while unit is moving, [edi+0x56] & 0x02)
        // 477b3d: 0f 85 ea 00 00 00   jne 0x477c2d (hides healthbar when standing on a layer-3 tile object like road/prop/tree)
        // Capture exact unitId/maxHP at 0x477b86 (1x1) & 0x477be7 (2x2) and gate 0x477c25 on 0 < currentHP < maxHP!
        static const uint8_t kOrigCombatHide[6] = { 0x0F, 0x85, 0x51, 0x01, 0x00, 0x00 };
        static const uint8_t kOrigMoveHide[6]   = { 0x0F, 0x85, 0x45, 0x01, 0x00, 0x00 };
        static const uint8_t kOrigLayer3Hide[6] = { 0x0F, 0x85, 0xEA, 0x00, 0x00, 0x00 };
        static const uint8_t kNop6[6]           = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        PatchBytes(0x00477AD6, kOrigCombatHide, kNop6, 6, "Polish: ShowHealthbarsOutsideCombat (0x477ad6)");
        PatchBytes(0x00477AE2, kOrigMoveHide,   kNop6, 6, "Polish: ShowHealthbarsWhileMoving (0x477ae2)");
        PatchBytes(0x00477B3D, kOrigLayer3Hide, kNop6, 6, "Polish: ShowHealthbarsOnLayer3Tiles (0x477b3d)");

        static const uint8_t kOrigMaxHp1x1[5] = { 0xE8, 0x25, 0xE1, 0xFA, 0xFF };
        static const uint8_t kOrigMaxHp2x2[5] = { 0xE8, 0xC4, 0xE0, 0xFA, 0xFF };
        PatchRelCall(0x00477B86, kOrigMaxHp1x1, reinterpret_cast<void*>(&Hook_GetMaxHpForHealthbar),
                     "Polish: CaptureHealthbarUnit1x1 (0x477b86)");
        PatchRelCall(0x00477BE7, kOrigMaxHp2x2, reinterpret_cast<void*>(&Hook_GetMaxHpForHealthbar),
                     "Polish: CaptureHealthbarUnit2x2 (0x477be7)");

        static const uint8_t kOrigEnqHb[5] = { 0xE8, 0xD6, 0x5F, 0x00, 0x00 };
        PatchRelCall(0x00477C25, kOrigEnqHb, reinterpret_cast<void*>(&Hook_EnqueueHealthbar),
                     "Polish: ExactDamagedHealthbars (0x477c25)");
    }
    if (!g_config.skipIntro) return;
    // 47c4dc: e8 bf e4 fc ff   call 0x44a9a0 (PlaySmackerVideo("VIDS\\CINE\\WW2OPEN.SMK"))
    static const uint8_t kOrigIntro[5] = { 0xE8, 0xBF, 0xE4, 0xFC, 0xFF };
    static const uint8_t kNop5[5]      = { 0x90, 0x90, 0x90, 0x90, 0x90 };
    PatchBytes(0x0047C4DC, kOrigIntro, kNop5, 5, "General: SkipIntro (WW2OPEN.SMK)");
}

// ============================================================================
// Feature 7: Modern RTS Controls (ModernRightClick=1)
//   - Left-click battlefield: select unit / drag box / click ground to deselect
//   - Right-click battlefield (with units selected): move / attack / gather
//   - HUD clicks, build placement & spell targeting keep classic Left/Right behavior
// ============================================================================

using MouseDownFn = int(__cdecl*)(uint32_t lParam);
using MouseUpFn   = int(__cdecl*)(uint32_t wParam, uint32_t lParam);

static int16_t  g_lDownX = 0;
static int16_t  g_lDownY = 0;
static bool     g_rOrderActive = false;
static uint16_t g_lastClickUnit = 0;
static DWORD    g_lastClickTime = 0;
static int16_t  g_lastClickX    = 0;
static int16_t  g_lastClickY    = 0;

static bool IsBattlefieldPoint(uint32_t lParam) {
    int16_t x = static_cast<int16_t>(lParam & 0xFFFF);
    int16_t y = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
    bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
    int maxX = g_config.widescreen ? (hudOn ? 696 : 840) : (hudOn ? 488 : 632);
    return (x >= 8 && x < maxX && y >= 25 && y < 456);
}

static bool IsNormalCommandMode() {
    int dlg1 = *reinterpret_cast<int*>(0x004C5E64);
    int dlg2 = *reinterpret_cast<int*>(0x004C5E68);
    int sp1  = *reinterpret_cast<int*>(0x004C6158);
    int sp2  = *reinterpret_cast<int*>(0x004C615C);
    uint16_t mode = *reinterpret_cast<uint16_t*>(0x004C94B8);
    // mode == 0 is normal battlefield mode; mode > 0 is special command / build / spell / HUD mode!
    return (dlg1 == 0 && dlg2 == 0 && sp1 == 0 && sp2 == 0 && mode == 0);
}

static int __cdecl Hook_ModernLDown(uint32_t lParam) {
    g_lDownX = static_cast<int16_t>(lParam & 0xFFFF);
    g_lDownY = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
    return reinterpret_cast<MouseDownFn>(0x004740C0)(lParam);
}

static bool HasUnitsSelected() {
    return (*reinterpret_cast<int*>(0x004C5E58) != 0) || (*reinterpret_cast<int*>(0x004C6160) != 0);
}

static bool HasOwnCommandableSelection() {
    uint32_t head = *reinterpret_cast<uint32_t*>(0x004C5E58);
    if (head < 1 || head > 2048) return false;
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    int32_t cat = UnitCategory(head);
    return (UnitOwner(head) == myClan && (cat == 1 || cat == 2));
}

using PickUnitFn = uint16_t(__cdecl*)(int x, int y, int flags);

static void SelectAllVisibleOfSameType(uint16_t seedUnit) {
    uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
    int32_t targetType = UnitType(seedUnit);
    int camX = *reinterpret_cast<int*>(0x00743314);
    int camY = *reinterpret_cast<int*>(0x00743318);
    bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
    int visW = g_config.widescreen ? (hudOn ? 29 : 35) : (hudOn ? 20 : 26);
    int visH = 18;

    *reinterpret_cast<int16_t*>(0x004C67C8) = -1;
    *reinterpret_cast<int16_t*>(0x004C67CA) = -1;
    ClearUnitSelection();
    reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(seedUnit), 0, 0, 1, static_cast<int>(myClan), 0);

    int count = 1;
    for (uint32_t id = 1; id <= 2048 && count < 16; ++id) {
        if (id == seedUnit) continue;
        if (IsSelectableOwnUnit(id, myClan) && UnitType(id) == targetType) {
            int tx = static_cast<int>(UnitTileX(id));
            int ty = static_cast<int>(UnitTileY(id));
            if (tx >= camX && tx < camX + visW && ty >= camY && ty < camY + visH) {
                reinterpret_cast<AddToSelectionFn>(0x00470870)(static_cast<int>(id), 0, 0, 1, static_cast<int>(myClan), 0);
                ++count;
            }
        }
    }
    *reinterpret_cast<uint32_t*>(0x004C5E7C) |= 0xFFu;
}

static int __cdecl Hook_ModernLUp(uint32_t wParam, uint32_t lParam) {
    if (IsNormalCommandMode() && IsBattlefieldPoint(lParam)) {
        int16_t ux = static_cast<int16_t>(lParam & 0xFFFF);
        int16_t uy = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
        int dx = ux - g_lDownX; if (dx < 0) dx = -dx;
        int dy = uy - g_lDownY; if (dy < 0) dy = -dy;
        // Native 0x472E60 treats any release within 16px (0x10) of LDown as a click, NOT a drag-box!
        bool isTightClick  = (dx <= 6 && dy <= 6);
        bool isNativeClick = (dx <= 16 && dy <= 16);
        bool shiftHeld = (wParam & MK_SHIFT) != 0 || (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

        if (g_config.doubleClickSelect && isTightClick && !shiftHeld) {
            uint16_t hitUnit = reinterpret_cast<PickUnitFn>(0x00479820)(ux, uy, 0);
            uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
            DWORD now = GetTickCount();
            if (hitUnit != 0 && IsSelectableOwnUnit(hitUnit, myClan)) {
                int cdx = ux - g_lastClickX; if (cdx < 0) cdx = -cdx;
                int cdy = uy - g_lastClickY; if (cdy < 0) cdy = -cdy;
                if (hitUnit == g_lastClickUnit && (now - g_lastClickTime) <= 350u && cdx <= 6 && cdy <= 6) {
                    g_lastClickUnit = 0;
                    g_lastClickTime = 0;
                    SelectAllVisibleOfSameType(hitUnit);
                    return 1;
                }
                g_lastClickUnit = hitUnit;
                g_lastClickTime = now;
                g_lastClickX    = ux;
                g_lastClickY    = uy;
            } else {
                g_lastClickUnit = 0;
            }
        } else {
            g_lastClickUnit = 0;
        }

        if (g_config.modernRightClick && isNativeClick) {
            uint16_t hitUnit = reinterpret_cast<PickUnitFn>(0x00479820)(ux, uy, 0);
            if (hitUnit == 0) {
                // Clicked empty ground / resource -> deselect (unless Shift held), NEVER issue move/harvest!
                *reinterpret_cast<int16_t*>(0x004C67C8) = -1;
                *reinterpret_cast<int16_t*>(0x004C67CA) = -1;
                if (!shiftHeld && HasUnitsSelected()) {
                    ClearUnitSelection();
                }
                return 1;
            }
            if (!shiftHeld && HasUnitsSelected()) {
                uint32_t myClan = *reinterpret_cast<uint32_t*>(0x004B7A70);
                uint32_t selHead = *reinterpret_cast<uint32_t*>(0x004C5E58);
                bool isSoleOwnSelected = (selHead == hitUnit &&
                                          UnitSelNextRef(hitUnit) == 0 &&
                                          UnitOwner(hitUnit) == myClan);
                // Always deselect before selecting a different unit/building/enemy so left-click
                // NEVER issues follow/enter/repair/attack orders! Keep sole-selected own unit/boat
                // intact so clicking an already-selected transport opens its native Unload popup.
                if (!isSoleOwnSelected) {
                    *reinterpret_cast<int16_t*>(0x004C67C8) = -1;
                    *reinterpret_cast<int16_t*>(0x004C67CA) = -1;
                    ClearUnitSelection();
                }
            }
        }
    }
    return reinterpret_cast<MouseUpFn>(0x00472E60)(wParam, lParam);
}

static int __cdecl Hook_ModernRDown(uint32_t lParam) {
    g_rOrderActive = false;
    if (g_config.modernRightClick && IsNormalCommandMode() && HasOwnCommandableSelection()) {
        if (IsBattlefieldPoint(lParam)) {
            // Issue move/attack/harvest/enter order immediately on right-mouse-down (standard modern RTS)
            g_rOrderActive = true;
            *reinterpret_cast<int16_t*>(0x004C67C8) = -1;
            *reinterpret_cast<int16_t*>(0x004C67CA) = -1;
            *reinterpret_cast<int*>(0x004C67C4)     = 0;
            return reinterpret_cast<MouseUpFn>(0x00472E60)(0, lParam);
        }
        // Minimap Right-Click Move Order: dispatch directly to the clicked map tile without moving the camera!
        bool hudOn = (*reinterpret_cast<uint8_t*>(0x004C5FA0) != 0);
        if (hudOn) {
            int16_t mx = static_cast<int16_t>(lParam & 0xFFFF);
            int16_t my = static_cast<int16_t>((lParam >> 16) & 0xFFFF);
            int mmLeft = g_config.widescreen ? 708 : 500;
            if (mx >= mmLeft && mx <= mmLeft + 128 && my >= 325 && my <= 453) {
                int mapW = *reinterpret_cast<int*>(0x004C61A8);
                int mapH = *reinterpret_cast<int*>(0x004C61AC);
                if (mapW > 0 && mapH > 0) {
                    int tx = (static_cast<int>(mx - mmLeft) * mapW) / 128;
                    int ty = (static_cast<int>(my - 325)    * mapH) / 128;
                    if (tx < 0) tx = 0; else if (tx >= mapW) tx = mapW - 1;
                    if (ty < 0) ty = 0; else if (ty >= mapH) ty = mapH - 1;
                    auto* pCamX = reinterpret_cast<int*>(0x00743314);
                    auto* pCamY = reinterpret_cast<int*>(0x00743318);
                    int oldCamX = *pCamX, oldCamY = *pCamY;
                    *pCamX = tx;
                    *pCamY = ty;
                    g_rOrderActive = true;
                    *reinterpret_cast<int16_t*>(0x004C67C8) = -1;
                    *reinterpret_cast<int16_t*>(0x004C67CA) = -1;
                    *reinterpret_cast<int*>(0x004C67C4)     = 0;
                    uint32_t synthLParam = static_cast<uint32_t>((25 + 12) << 16) | static_cast<uint32_t>(8 + 12);
                    int res = reinterpret_cast<MouseUpFn>(0x00472E60)(0, synthLParam);
                    *pCamX = oldCamX;
                    *pCamY = oldCamY;
                    return res;
                }
            }
        }
    }
    return reinterpret_cast<MouseDownFn>(0x00476A80)(lParam);
}

static int __cdecl Hook_ModernRUp(uint32_t wParam, uint32_t lParam) {
    if (g_rOrderActive) {
        g_rOrderActive = false;
        return 1; // Order already issued on RDown; consume RUp so native RButtonUp doesn't deselect!
    }
    return reinterpret_cast<MouseUpFn>(0x004741E0)(wParam, lParam);
}

static void ApplyModernControlsPatch() {
    auto patchCall = [](uintptr_t site, const uint8_t* orig5, void* fn, const char* label) {
        uint8_t p[5] = { 0xE8, 0, 0, 0, 0 };
        int32_t r = static_cast<int32_t>(reinterpret_cast<uintptr_t>(fn) - (site + 5));
        memcpy(p + 1, &r, 4);
        PatchBytes(site, orig5, p, 5, label);
    };

    if (g_config.heroPriority) {
        // 470972: e8 f9 f9 ff ff   call 0x470370 (InsertIntoSelectionList inside AddToSelection)
        static const uint8_t kOrigInsSel[5] = { 0xE8, 0xF9, 0xF9, 0xFF, 0xFF };
        patchCall(0x00470972, kOrigInsSel, reinterpret_cast<void*>(&Hook_InsertIntoSelectionList),
                  "Controls: HeroPriority (0x470972)");
    }

    if (g_config.modernRightClick || g_config.doubleClickSelect) {
        static const uint8_t kOrigLD[5] = { 0xE8, 0x1A, 0xD0, 0xFF, 0xFF };
        static const uint8_t kOrigLU[5] = { 0xE8, 0x96, 0xBD, 0xFF, 0xFF };
        patchCall(0x004770A1, kOrigLD, reinterpret_cast<void*>(&Hook_ModernLDown), "Controls: LDown (DoubleClick/ModernRC)");
        patchCall(0x004770C5, kOrigLU, reinterpret_cast<void*>(&Hook_ModernLUp),   "Controls: LUp (DoubleClick/ModernRC)");
    }
    if (g_config.modernRightClick) {
        static const uint8_t kOrigRD[5] = { 0xE8, 0x97, 0xF9, 0xFF, 0xFF };
        static const uint8_t kOrigRU[5] = { 0xE8, 0xD3, 0xD0, 0xFF, 0xFF };
        patchCall(0x004770E4, kOrigRD, reinterpret_cast<void*>(&Hook_ModernRDown), "Controls: ModernRightClick RDown");
        patchCall(0x00477108, kOrigRU, reinterpret_cast<void*>(&Hook_ModernRUp),   "Controls: ModernRightClick RUp");
    }
}

// ============================================================================
// Feature 6: Full Portability Layer (zero Registry, zero paths outside GameDir)
//   All Registry access in WARWIND2.EXE goes through exactly 4 __cdecl wrappers:
//     0x00448B90: void     __cdecl RegWriteStr  (const char* name, const char* val)
//     0x00448C20: char*    __cdecl RegReadStr   (const char* name, char* outBuf, uint32_t bufSize, const char* defVal)
//     0x00448CB0: void     __cdecl RegWriteDword(const char* name, uint32_t val)
//     0x00448D40: uint32_t __cdecl RegReadDword (const char* name, uint32_t defVal)
//   When PortableMode=1 (default), all 4 wrappers are redirected to
//   <GameDir>\ww2_settings.ini and hardcoded C:\ paths (screenshots, debug.inf)
//   are redirected to the game folder. When PortableMode=0, falls back to the
//   legacy HKLM->HKCU redirect.
// ============================================================================

static char g_portableIniPath[MAX_PATH] = {};

static void __cdecl Hook_RegWriteStr(const char* valueName, const char* strValue) {
    if (!valueName || !valueName[0]) return;
    WritePrivateProfileStringA("Settings", valueName, strValue ? strValue : "", g_portableIniPath);
}

static char* __cdecl Hook_RegReadStr(const char* valueName, char* outBuf, uint32_t bufSize, const char* defaultStr) {
    if (!outBuf || bufSize == 0) return outBuf;
    const char* def = defaultStr ? defaultStr : "";
    if (!valueName || !valueName[0]) {
        strncpy(outBuf, def, bufSize - 1);
        outBuf[bufSize - 1] = '\0';
        return outBuf;
    }
    GetPrivateProfileStringA("Settings", valueName, def, outBuf, bufSize, g_portableIniPath);
    return outBuf;
}

static void __cdecl Hook_RegWriteDword(const char* valueName, uint32_t val) {
    if (!valueName || !valueName[0]) return;
    char buf[32];
    snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(val));
    WritePrivateProfileStringA("Settings", valueName, buf, g_portableIniPath);
}

static uint32_t __cdecl Hook_RegReadDword(const char* valueName, uint32_t defaultVal) {
    if (!valueName || !valueName[0]) return defaultVal;
    char buf[64] = {};
    DWORD n = GetPrivateProfileStringA("Settings", valueName, "", buf, sizeof(buf), g_portableIniPath);
    if (n == 0) return defaultVal;
    char* endPtr = nullptr;
    unsigned long parsed = strtoul(buf, &endPtr, 10);
    if (endPtr == buf) return defaultVal;
    return static_cast<uint32_t>(parsed);
}

static void PatchFunctionJump(uintptr_t addr, const uint8_t* expected, size_t len, void* targetFn, const char* label) {
    uint8_t patch[16] = {};
    if (len < 5 || len > sizeof(patch)) return;
    patch[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(targetFn) - (addr + 5));
    memcpy(patch + 1, &rel, 4);
    for (size_t i = 5; i < len; ++i) patch[i] = 0x90;
    PatchBytes(addr, expected, patch, len, label);
}

static void MigrateRegistryToPortableIniOnce() {
    if (GetFileAttributesA(g_portableIniPath) != INVALID_FILE_ATTRIBUTES) {
        return; // ww2_settings.ini already exists -> never touch Windows Registry at all!
    }
    static const char* kRegSubKey = "Software\\Strategic Simulations Inc.\\War Wind 2\\1.0";
    HKEY roots[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    int migrated = 0;
    for (HKEY root : roots) {
        HKEY hSrc = nullptr;
        if (RegOpenKeyExA(root, kRegSubKey, 0, KEY_READ, &hSrc) != ERROR_SUCCESS) continue;
        char valName[256];
        BYTE valData[1024];
        for (DWORD idx = 0; ; ++idx) {
            DWORD nameLen = sizeof(valName);
            DWORD dataLen = sizeof(valData);
            DWORD type = 0;
            if (RegEnumValueA(hSrc, idx, valName, &nameLen, nullptr, &type, valData, &dataLen) != ERROR_SUCCESS) break;
            // Don't overwrite a value already imported from HKCU with an older HKLM value
            char existing[8] = {};
            if (GetPrivateProfileStringA("Settings", valName, "", existing, sizeof(existing), g_portableIniPath) > 0) {
                continue;
            }
            if (type == REG_DWORD && dataLen >= 4) {
                uint32_t v = 0;
                memcpy(&v, valData, 4);
                Hook_RegWriteDword(valName, v);
                ++migrated;
            } else if (type == REG_SZ && dataLen > 0) {
                valData[dataLen < sizeof(valData) ? dataLen : sizeof(valData) - 1] = '\0';
                Hook_RegWriteStr(valName, reinterpret_cast<const char*>(valData));
                ++migrated;
            }
        }
        RegCloseKey(hSrc);
    }
    if (migrated > 0) {
        Log("[OK]   PortableMode: migrated %d existing Registry values (read-only) into %s", migrated, g_portableIniPath);
    }
}

static void ApplyPortableModePatch() {
    snprintf(g_portableIniPath, sizeof(g_portableIniPath), "%s\\ww2_settings.ini", g_gameDir);
    MigrateRegistryToPortableIniOnce();

    // 1. Redirect all 4 Registry wrappers to <GameDir>\ww2_settings.ini (zero Registry access)
    static const uint8_t kOrigRegWriteStr[7]   = { 0x83, 0xEC, 0x08, 0x8D, 0x44, 0x24, 0x04 };
    static const uint8_t kOrigRegReadStr[9]    = { 0x83, 0xEC, 0x08, 0x8B, 0x0D, 0x08, 0x61, 0x4C, 0x00 };
    static const uint8_t kOrigRegWriteDword[7] = { 0x83, 0xEC, 0x08, 0x8D, 0x44, 0x24, 0x04 };
    static const uint8_t kOrigRegReadDword[9]  = { 0x83, 0xEC, 0x10, 0x8B, 0x0D, 0x08, 0x61, 0x4C, 0x00 };

    PatchFunctionJump(0x00448B90, kOrigRegWriteStr,   sizeof(kOrigRegWriteStr),
                      reinterpret_cast<void*>(&Hook_RegWriteStr),   "Portable: RegWriteStr -> INI");
    PatchFunctionJump(0x00448C20, kOrigRegReadStr,    sizeof(kOrigRegReadStr),
                      reinterpret_cast<void*>(&Hook_RegReadStr),    "Portable: RegReadStr -> INI");
    PatchFunctionJump(0x00448CB0, kOrigRegWriteDword, sizeof(kOrigRegWriteDword),
                      reinterpret_cast<void*>(&Hook_RegWriteDword), "Portable: RegWriteDword -> INI");
    PatchFunctionJump(0x00448D40, kOrigRegReadDword,  sizeof(kOrigRegReadDword),
                      reinterpret_cast<void*>(&Hook_RegReadDword),  "Portable: RegReadDword -> INI");

    // 2. Redirect hardcoded C:\ paths in .data into the game folder (.\...)
    static const uint8_t kOrigShot[14]   = { 'c',':','\\','W','W','%','0','6','d','.','l','b','m','\0' };
    static const uint8_t kNewShot[14]    = { '.','\\','W','W','%','0','6','d','.','l','b','m','\0','\0' };
    static const uint8_t kOrigDebugA[14] = { 'c',':','\\','d','e','b','u','g','a','.','i','n','f','\0' };
    static const uint8_t kNewDebugA[14]  = { '.','\\','d','e','b','u','g','a','.','i','n','f','\0','\0' };
    static const uint8_t kOrigDebug[13]  = { 'c',':','\\','d','e','b','u','g','.','i','n','f','\0' };
    static const uint8_t kNewDebug[13]   = { '.','\\','d','e','b','u','g','.','i','n','f','\0','\0' };

    PatchBytes(0x004CBD20, kOrigShot,   kNewShot,   sizeof(kOrigShot),   "Portable: screenshot path c:\\ -> .\\");
    PatchBytes(0x004C28DC, kOrigDebugA, kNewDebugA, sizeof(kOrigDebugA), "Portable: c:\\debuga.inf -> .\\debuga.inf");
    PatchBytes(0x004C28EC, kOrigDebug,  kNewDebug,  sizeof(kOrigDebug),  "Portable: c:\\debug.inf -> .\\debug.inf");

    Log("[OK]   PortableMode active: settings -> %s (zero Registry, zero external paths)", g_portableIniPath);
}

static void ApplyRegistryHkcuPatch() {
    static const char* kRegSubKey = "Software\\Strategic Simulations Inc.\\War Wind 2\\1.0";

    // Migrate existing HKLM values (e.g. Steam/GOG install path) into HKCU once if HKCU key is missing
    HKEY hCheck = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kRegSubKey, 0, KEY_READ, &hCheck) == ERROR_SUCCESS) {
        RegCloseKey(hCheck);
    } else {
        HKEY hSrc = nullptr;
        HKEY hDst = nullptr;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, kRegSubKey, 0, KEY_READ, &hSrc) == ERROR_SUCCESS) {
            if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegSubKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hDst, nullptr) == ERROR_SUCCESS) {
                char valName[256];
                BYTE valData[1024];
                for (DWORD idx = 0; ; ++idx) {
                    DWORD nameLen = sizeof(valName);
                    DWORD dataLen = sizeof(valData);
                    DWORD type = 0;
                    LONG rc = RegEnumValueA(hSrc, idx, valName, &nameLen, nullptr, &type, valData, &dataLen);
                    if (rc != ERROR_SUCCESS) break;
                    RegSetValueExA(hDst, valName, 0, type, valData, dataLen);
                }
                RegCloseKey(hDst);
                Log("[OK]   Migrated HKLM War Wind 2 registry values to HKCU.");
            }
            RegCloseKey(hSrc);
        }
    }

    // Patch all 4 push 0x80000002 (HKEY_LOCAL_MACHINE) -> push 0x80000001 (HKEY_CURRENT_USER)
    static const uint8_t kOrigHklm[5] = { 0x68, 0x02, 0x00, 0x00, 0x80 };
    static const uint8_t kNewHkcu[5]  = { 0x68, 0x01, 0x00, 0x00, 0x80 };
    PatchBytes(0x00448BB6, kOrigHklm, kNewHkcu, 5, "Registry: RegWriteStr HKLM->HKCU");
    PatchBytes(0x00448C38, kOrigHklm, kNewHkcu, 5, "Registry: RegReadStr  HKLM->HKCU");
    PatchBytes(0x00448CDD, kOrigHklm, kNewHkcu, 5, "Registry: RegWriteBin HKLM->HKCU");
    PatchBytes(0x00448D57, kOrigHklm, kNewHkcu, 5, "Registry: RegReadBin  HKLM->HKCU");
}

// ============================================================================
// Stability Fix: Eliminate cross-thread DirectDraw race condition (0x449215)
//   War Wind II's background timer thread (0x4490e0, Sleep(20)) advances
//   animated cursor frames (0x44bfe0) and then calls 0x44c100 to BltFast the
//   software cursor directly onto lpDDSPrimary WITHOUT synchronizing against
//   the main thread's DirectDraw rendering. On modern Windows / dgVoodoo2
//   (especially at 60 FPS), this causes DDERR_SURFACEBUSY (0x887601AE) ->
//   NULL pointer crash (0xC0000005) in ddraw.dll after a few minutes of play.
//   NOPing 0x449215 keeps 0x44bfe0 frame advancement intact while ensuring
//   all DirectDraw cursor drawing happens exclusively on the main thread.
// ============================================================================

using PeekMessageAFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
static PeekMessageAFn g_origPeekMessageA = nullptr;
static bool  g_wasAppFocused     = false;
static DWORD g_lastClipCheckTick = 0;

static void ApplyWindowClipCursor(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    POINT tl{ rc.left, rc.top };
    POINT br{ rc.right, rc.bottom };
    if (ClientToScreen(hwnd, &tl) && ClientToScreen(hwnd, &br)) {
        RECT screenRc{ tl.x, tl.y, br.x, br.y };
        ClipCursor(&screenRc);
    }
}

static void ResetStuckInputState() {
    *reinterpret_cast<int*>(0x004C67C0) = 0;       // LButtonHeld
    *reinterpret_cast<int*>(0x004C67C4) = 0;       // RButtonHeld
    *reinterpret_cast<int16_t*>(0x004C67C8) = -1;  // drag-selection start X
    *reinterpret_cast<int16_t*>(0x004C67CA) = -1;  // drag-selection start Y
    g_rOrderActive  = false;
    g_mmbPanning    = false;
    g_lastClickUnit = 0;
    g_wasScrolling  = false;
    g_scrollAccumX  = 0.0;
    g_scrollAccumY  = 0.0;
    g_camSubPxX     = 0;
    g_camSubPxY     = 0;
}

static BOOL WINAPI Hook_PeekMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    BOOL res = g_origPeekMessageA(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    bool focused = (fg != nullptr && fgPid == GetCurrentProcessId() && !IsIconic(fg));
    if (res && lpMsg && lpMsg->message == WM_ACTIVATEAPP && lpMsg->wParam == FALSE) {
        focused = false;
    }

    if (g_wasAppFocused && !focused) {
        g_wasAppFocused = false;
        if (g_config.clipCursor) {
            ClipCursor(nullptr);
        }
        if (g_config.focusInputReset) {
            ResetStuckInputState();
        }
    } else if (focused) {
        bool gainedFocus = !g_wasAppFocused;
        g_wasAppFocused = true;
        if (g_config.clipCursor) {
            DWORD now = GetTickCount();
            if (gainedFocus || (now - g_lastClipCheckTick) >= 250u) {
                g_lastClipCheckTick = now;
                ApplyWindowClipCursor(fg);
            }
        }
    }

    if (!res && g_config.cpuIdleYield) {
        Sleep(focused ? 1 : 10);
    }
    return res;
}

static void ApplyStabilityPatches() {
    // 449215: e8 e6 2e 00 00   call 0x0044c100 (bg-thread primary-surface cursor redraw)
    static const uint8_t kOrigBgCursorRedraw[5] = { 0xE8, 0xE6, 0x2E, 0x00, 0x00 };
    static const uint8_t kNop5[5]               = { 0x90, 0x90, 0x90, 0x90, 0x90 };
    PatchBytes(0x00449215, kOrigBgCursorRedraw, kNop5, 5,
               "Stability: disable bg-thread DirectDraw cursor redraw (0x449215)");

    if (g_config.singleCoreAffinity) {
        if (SetProcessAffinityMask(GetCurrentProcess(), 1)) {
            Log("[OK]   Stability: pinned process affinity to CPU 0");
        } else {
            Log("[WARN] Stability: SetProcessAffinityMask failed (err=%lu)", GetLastError());
        }
    }

    if (g_config.cpuIdleYield) {
        if (HMODULE hWinmm = LoadLibraryA("winmm.dll")) {
            using TimeBeginFn = UINT(WINAPI*)(UINT);
            if (auto fn = reinterpret_cast<TimeBeginFn>(GetProcAddress(hWinmm, "timeBeginPeriod"))) {
                fn(1);
            }
        }
    }

    if (g_config.cpuIdleYield || g_config.focusInputReset || g_config.clipCursor) {
        PatchPointer(0x008F5668, reinterpret_cast<void*>(&Hook_PeekMessageA),
                     reinterpret_cast<void**>(&g_origPeekMessageA), "Stability: USER32!PeekMessageA");
    }
}

// ============================================================================
// Entry point called from DllMain
// ============================================================================

bool ApplyAllPatches() {
    if (!VerifySupportedExe()) {
        return false;
    }
    if (g_config.portableMode) {
        ApplyPortableModePatch();
    } else {
        ApplyRegistryHkcuPatch();
    }
    ApplyStabilityPatches();
    ApplySkipIntroPatch();
    ApplyWasdPatch();
    ApplyModernControlsPatch();
    ApplyAutoCheatPatches();
    ApplyHardwareCursorPatch();
    ApplySmoothCameraPatch();
    ApplyWidescreenPatches();
    return true;
}

} // namespace ww2
