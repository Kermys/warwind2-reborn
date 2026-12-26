# War Wind II: Reborn — 16:9 Widescreen Architecture (`848×480`)

## Resolution Strategy
Original War Wind II renders at `640×480`:
- Battlefield viewport: `480×432` (`20×18` tiles at `24×24 px` each)
- Right HUD sidebar: `160×480` (`x = 480..640`)
- Bottom bar: `480×48` (`y = 432..480`)

By targeting **`848×480`** (standard VESA 16:9, divisible by 16):
- Vertical height stays `480 px` → menus, fonts, portraits, and HUD buttons remain crisp 1:1.
- Horizontal battlefield expands by `+208 px` (`480 → 688 px`, ~29 tiles wide, +45% wider FOV).

## Phase 3a (Implemented — opt-in via `Widescreen=1`)
Verified addresses in `WARWIND2.EXE` v1.2 (Steam/GOG):
- `0x0047BEA2`: `InitDirectDraw(640, 480, 8)` → `848, 480, 8` (`ds:0x4DC72C = 848`, `ds:0x4DC730 = 480`)
- `0x0046B8EF`: Map clip rect (HUD on): `480` (`0x1E0`) → `688` (`0x2B0`)
- `0x0046B8F6`: Map clip rect (HUD off): `624` (`0x270`) → `832` (`0x340`)
- `0x0046B937`: 4×4-tile chunk loop horizontal count: `+7` → `+10`
- `0x0046DC17`: `GetMaxCamX()`: `mapW - 20` → `mapW - 28`
- `0x0040D299`, `0x0040D36B`, `0x0049DC38`, `0x0049DC8B`, `0x004A6FAD`: horizontal entity culling `+24/+28` → `+34` tiles

## Phase 3b (Next — HUD Relocation & Menu Centering)
- Relocate right sidebar (`0x00469340` `DrawRightSidebar`, `0x00466460`, `0x00466D20`) by `+208 px` (`480..640` → `688..848`).
- Translate mouse input for `x >= 688` by `-208 px` back to `480..640` so all original sidebar & minimap hitboxes work unchanged.
- Center 640×480 menu & briefing screens horizontally (`+104 px` offset) with black pillarboxes.
