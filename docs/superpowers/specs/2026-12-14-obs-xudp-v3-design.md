# OBS xUDP Plugin v3.0 — Design Specification

**Date:** 2026-12-14  
**Workspace:** `d:\Cheat-valo\OBS-xUDP-Plugin-main\OBS-xUDP-Plugin-main\`  
**Target Environment:** Personal offline 2-PC setup — PC1 (Windows x64, OBS Studio 30–33+, currently 33.0.3) streaming over LAN UDP to PC2 (`MousebotCppv1.5.1.exe`).

---

## 1. Intent & Why

Replace the closed-source v2.1 `obs-color-correction.dll` (26 KB) with a clean-room, locally-owned C/HLSL v3.0 plugin and fix all confirmed installer/documentation bugs:

- **Eliminate OBS render-thread stalls & latency:** v2.1 performs synchronous single-surface GPU→CPU readback (`gs_stage_texture` + immediate `gs_stagesurface_map`), CPU crop/HSV/dilation/resize, per-frame heap `tjCompress2`/`tjFree`, and blocking `sendto()` all inside OBS's `video_render()`, even executing full work when `udp_enabled == false` or `enable_color_boost == false`.
- **Never lose source code again:** Keep the complete C/HLSL source code and a 1-command local Windows MSVC/CMake build pipeline directly inside this local workspace so the user can rebuild and test locally on PC1 without relying on GitHub.
- **100% compatibility with `MousebotCppv1.5.1.exe` and existing OBS scenes**, with a clean personal UI (removing the third-party `VeloNet - by Lizzie` and `Status: Active! Expires: Permanent` banners) and removing unused features (dead UDP `:4455` Beep thread).

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
1. **Zero render-thread stalls:** Execute crop, zoom, HSV color boost, dilation, shadow reject, contrast crush, and resize on the GPU via an embedded OBS `.effect` (HLSL) shader down to `output_resolution` (e.g., `320×320`). Use a 2-slot async `gs_stagesurface_t` ring to read back only `output_resolution` BGRA (~400 KB) without stalling the GPU, and offload `TJPF_BGRX` TurboJPEG encoding (`TJFLAG_FASTDCT | TJFLAG_NOREALLOC`) + non-blocking UDP `sendto()` to a dedicated worker thread with a 1-slot latest-frame mailbox.
2. **100% `MousebotCppv1.5.1.exe` wire compatibility:** Preserve exact single-datagram raw JPEG (`<= 65,000 B`, `FF D8 ... FF D9`) fast path and 8-byte `<IHH` chunked framing (`> 65,000 B`, `total_chunks <= 1000`), upgrading large-frame chunking to MTU-friendly `1464 B` payload (`1472 B` UDP datagram).
3. **100% existing OBS scene compatibility:** Keep internal filter ID `"color_correction_filter"` and all 23 existing property keys/ranges, while renaming the UI display name to `"OBS xUDP"` (fixing duplicate `"Color Correction"` display collision with stock `obs-filters.dll`; note stock `obs-filters.dll` uses internal ID `"color_filter"`, verified in OBS 33.0.3 logs, so `"color_correction_filter"` has zero ID collision) and removing `header_banner` & `status_banner`.
4. **Eliminate all v2.1 bugs & dead code:** Fix `udp_enabled == false` early-out, fix `udp_max_fps >= 240` limiter bypass, remove global static buffers, synchronize `update()`/`video_render()`/`destroy()`, remove `SetDllDirectoryW` from `DllMain`, remove the unused `:4455` Beep feedback thread, and dynamically load `turbojpeg.dll` via `LoadLibraryW`/`GetProcAddress`.
5. **Local reproducible PC1 build & automated tests:** Provide `CMakeLists.txt`, `scripts/setup-build-env.ps1`, `build.ps1`/`build.bat`, and a standalone C test executable (`test_udp_protocol.exe`) verifying wire framing, TurboJPEG `BGRX` encode/decode round-trip, FPS pacing, and HSV math.
6. **Fix all confirmed installer & README bugs:** Fix `-Uninstall` removal when no `.orig.bak` exists, fix rollback/validation ordering, fix `install.bat` UAC argument quoting/`-Wait`/`-NoPause`, fix portable/Steam OBS detection and FPS parser (`24 NTSC`, missing `FPSType`), avoid downgrading OBS's `turbojpeg.dll`, and sync `README.md` with `MousebotCppv1.5.1.exe` HSV presets.

### Non-Goals
- Modifying `MousebotCppv1.5.1.exe` or introducing non-JPEG raw pixel transport (receiver requires JPEG `FF D8` SOI on all paths).
- Upgrading `turbojpeg.dll` (bundled/OBS 3.1.3 already uses AVX2; newer 3.1.4/3.2.1 gives negligible x64 speedup at 320×320).
- Modifying OBS scene preview/recording output (filter always calls `obs_source_skip_video_filter`, matching v2.1).
- Supporting 32-bit Windows, macOS, or Linux.

### Anti-Goals
- Never stall OBS's graphics thread on GPU sync, JPEG encoding, heap allocation, or network sends.
- Never execute GPU staging or worker encoding when `udp_enabled == false`.
- Never mutate process-wide DLL search paths (`SetDllDirectoryW`) or leave orphaned DLLs on `-Uninstall`.
- Never depend on cloud CI to build the DLL.

---

## 3. Approaches Considered

| Approach | Summary | Tradeoff | Status |
| --- | --- | --- | --- |
| **A — Clean-room C + Embedded HLSL GPU Shader + Async Staging + Worker Thread + Local PC1 Build** | GPU handles crop/zoom/HSV/dilate/resize down to `output_resolution`; 2-slot async staging ring; dedicated worker thread with `TJPF_BGRX` + `TJFLAG_NOREALLOC` + non-blocking UDP; local MSVC/CMake build; installer & README fixes. | Maximum FPS & lowest latency (~0 ms OBS render thread blocking); requires one-time local VS Build Tools + CMake setup on PC1 (`C:` has 234 GB free). | **Selected** |
| **B — Clean-room C (Async Staging + CPU Worker, no GPU shader)** | Async staging + CPU worker thread without GPU shader. | Simpler code, but reads back full crop region (e.g. `800×800` = 2.5 MB vs `320×320` = 400 KB) over PCIe every frame and still burns CPU on HSV/resize. | Rejected |
| **C — Installer & README fixes only** | Keep existing v2.1 DLL untouched; fix only scripts/docs. | Zero build tooling needed, but leaves all GPU stalls, render-thread JPEG lag, race conditions, and third-party banners intact. | Rejected |

*(Also rejected before selection: upgrading `turbojpeg.dll` 3.1.3 → 3.2.1 for zero measurable gain; binary hex-patching v2.1 DLL because it cannot add async staging or a worker thread.)*

---

## 4. Technical Design

### 4.1 Constraints & Environment Facts
- **OS / OBS:** Windows 64-bit, `OBS Studio 33.0.3` installed at `C:\Program Files\obs-studio\` (`obs.dll` exports all required `obs_*`, `gs_*`, `os_*`, `b*` symbols; `bin\64bit\turbojpeg.dll` is libjpeg-turbo 3.1.3 AVX2).
- **ABI target:** Export `obs_module_ver()` returning `LIBOBS_API_VER` targeting OBS 30.0.0 (`0x1e000000`) or matching OBS 30–33+ headers so the DLL loads cleanly across OBS 30–33+ via `obs_register_source_s`.
- **Local toolchain bootstrap:** Machine has no `winget`/`choco`/`git`/`MSVC`/`CMake`, but has `curl.exe` (8.22), `tar.exe` (bsdtar 3.8.9), PowerShell TLS 1.2 HTTPS, and `233.95 GB` free on `C:`.
- **No git repository:** Workspace is a plain folder; no git commit operations are assumed.

### 4.2 Plugin Architecture (`src/`)

#### File Layout (inside `d:\Cheat-valo\OBS-xUDP-Plugin-main\OBS-xUDP-Plugin-main\`)
- `src/plugin.c` — OBS module exports, filter registration (`id = "color_correction_filter"`, `get_name = "OBS xUDP"` — zero ID collision because stock `obs-filters.dll` registers `"color_filter"`), properties/defaults, synchronized settings snapshot, GPU pass pipeline, 2-slot async staging ring.
- `src/shader.h` — Embedded OBS `.effect` (HLSL) string compiled once per filter via `gs_effect_create(effect_str, "obs_xudp_effect", &err)` (keeps the plugin a single drop-in DLL with zero external `.effect` data files).
- `src/tj_dyn.h` — Minimal C ABI declarations (`TJPF_BGRX`, `TJSAMP_422`, `TJSAMP_420`, `TJFLAG_FASTDCT`, `TJFLAG_NOREALLOC`) + dynamic loader (`LoadLibraryW`/`GetProcAddress`) for `tjInitCompress`, `tjCompress2`, `tjDestroy`, `tjBufSize`, `tjAlloc`, `tjFree`.
- `src/udp_worker.h` / `src/udp_worker.c` — Latest-frame 1-slot mailbox (`SRWLOCK`/`CRITICAL_SECTION` + `CONDITION_VARIABLE`), `THREAD_PRIORITY_ABOVE_NORMAL` worker thread, preallocated JPEG output buffer, non-blocking Winsock2 UDP sender with exact PC2 wire framing, refcounted `WSAStartup`/`WSACleanup`.
- `tests/test_udp_protocol.c` — Standalone unit + loopback integration test executable.
- `CMakeLists.txt` — Builds `obs-color-correction.dll` (Release `/O2`) and `test_udp_protocol.exe`.
- `scripts/setup-build-env.ps1` — Automated one-time PC1 build prerequisite installer/fetcher (VS 2022 Build Tools `VCTools` + Windows SDK, portable CMake in `tools/cmake`, OBS `libobs` headers in `deps/obs-sdk/include`, and `deps/obs-sdk/lib/obs.lib` generated via `dumpbin /EXPORTS` + `lib /DEF` from local `C:\Program Files\obs-studio\bin\64bit\obs.dll`).
- `build.ps1` & `build.bat` — One-command local Release build, test execution, copy to `obs-plugins\64bit\obs-color-correction.dll`, and SHA-256 verification.

#### Exact Properties & Defaults (Saved-Scene Compatible)
Remove `header_banner` and `status_banner`. Preserve all 23 existing property keys/types/ranges:
- `udp_enabled` (bool, default `false`, `"Network Output"`)
- `output_resolution` (int list `0..8`, default `0` = `320x320`, same 9 presets `320x320`, `512x288`, `416x234`, `384x216`, `320x180`, `416x416`, `512x512`, `640x640`, `640x480`)
- `udp_target_ip` (text, default `"127.0.0.1"`)
- `udp_target_port` (int `1..65535`, default `5000`)
- `udp_jpeg_quality` (int slider `1..100`, default `80` — optimal 75–85 range for new filters; existing OBS configs keep their saved value) + `tip_quality`
- `udp_chroma_subsampling` *(new, optional)*: int list (`0 = 4:2:2 (Sharp Outlines)`, `1 = 4:2:0 (Smaller / Faster)`), default `0` (`TJSAMP_422`)
- `udp_max_fps` (int slider `1..360`, default `240`)
- `udp_fov` (int slider `128..1920`, step `8`, default `800`)
- `enable_digital_zoom` (bool, default `false`), `zoom_level` (float slider `1.0..8.0`, step `0.05`, default `1.5`)
- `enable_color_boost` (bool, default `false`), `boost_strength` (float slider `0.0..5.0`, step `0.05`, default `0.0`) + `tip_boost`
- `reduce_bg_colors` (bool, default `true`), `adaptive_boost` (bool, default `false`)
- `label_target_colors`, `boost_yellow` (bool `false`), `boost_purple` (bool `true`), `boost_red` (bool `false`)
- `label_advanced`, `shadow_reject` (float `0.0..1.0`, step `0.01`, default `0.0` — off by default for new filters since `MousebotCppv1.5.1.exe` already enforces `V >= 70` Purple / `V >= 100` Yellow; kept in UI for saved-scene compatibility and Red/low-crush users), `contrast_crush` (float `0.0..1.0`, step `0.01`, default `1.0`), `outline_dilate` (bool `true`)

#### GPU Shader & Render Pipeline (`video_render`)
1. **Thread-safe config snapshot:** Read atomic/locked config snapshot (`SRWLOCK` shared).
2. **Immediate early-out:** If `!cfg.udp_enabled`, call `obs_source_skip_video_filter(filter->context)` and return immediately (0 GPU work, 0 staging, 0 CPU work).
3. **Accurate FPS pacing (fixes v2.1 `>= 240` bug):** Active for all `1 <= cfg.udp_max_fps <= 360`. Interval `period_ns = 1000000000ULL / cfg.udp_max_fps`. Use jitter-tolerant pacing (`if (now_ns < next_capture_ns) skip capture; else next_capture_ns = max(now_ns + period_ns - period_ns/16, ...)` — i.e., small ~6% jitter margin so a 240 Hz OBS render loop with ±0.2 ms frame jitter never halves to 120 FPS, while strictly capping average rate).
4. **Capture source texture:** Render `obs_filter_get_target` into `src_texrender` (`GS_BGRA`, `src_w × src_h`). Compute center-50% crop rect matching v2.1:
   - `eff_zoom = (enable_digital_zoom && zoom_level > 1.0f) ? zoom_level : 1.0f`
   - `base_fov = (udp_fov > 0 && udp_fov <= min(src_w, src_h)) ? udp_fov : min(src_w, src_h)`
   - `crop_side = max(16, (int)(base_fov / eff_zoom))`
   - `crop_w = min(crop_side, src_w)`, `crop_h = min(crop_side, src_h)`
   - UV transform: `uv_offset = ((src_w - crop_w) * 0.5f / src_w, (src_h - crop_h) * 0.5f / src_h)`, `uv_scale = (crop_w / src_w, crop_h / src_h)`.
5. **Optional Adaptive Boost (`adaptive_boost && enable_color_boost`):**
   - Render a tiny `16×16` `sat_texrender` sampling raw `src_texrender` with crop UV → stage into a 2-slot `16×16` staging surface (`1 KB`) → compute mean OpenCV `S` (`0..255`) from the previous frame's 256 pixels (`< 2 µs`, zero feedback loop): `< 50.0` → `eff_strength *= 1.35f`, `> 150.0` → `eff_strength *= 0.85f`. Skipped completely when `adaptive_boost == false`.
6. **GPU Color/Resize Passes (`out_w × out_h`, e.g. `320×320`):**
   - **Master Gate (`enable_color_boost`) *(Design call)*:** `reduce_bg_colors`, `adaptive_boost`, `outline_dilate`, `shadow_reject`, and `contrast_crush` are all gated on `enable_color_boost == true`. *(Prevents default `contrast_crush = 1.0` from turning the entire frame black when `enable_color_boost == false`.)*
   - **Exact Target Boost & Background Reduction Math (Pass 1):**
     - Effective strength: `eff_strength = boost_strength` (`0.0..5.0`); if `adaptive_boost`: `eff_strength *= 1.35` when `mean_s < 50.0`, or `*= 0.85` when `mean_s > 150.0`.
     - Target masks on OpenCV HSV (`H ∈ [0, 180]`, `S ∈ [0, 255]`, `V ∈ [0, 255]`):
       - Yellow (`boost_yellow`): `20 <= H <= 30 && S >= 100 && V >= 100`
       - Purple (`boost_purple`): `135 <= H <= 154 && S >= 75 && V >= 85`
       - Red (`boost_red`): `(H <= 10 || H >= 160) && S >= 100 && V >= 20`
     - If `is_target`: `mask = 1.0`, `s_new = S * eff_strength` (direct multiplier). If `boost_purple`: `S = clamp(s_new, 200.0, 255.0)` and `V = max(V, 120.0)`; else (Yellow/Red only): `S = min(s_new, 255.0)` and `V` unchanged.
     - Else (`!is_target`): `mask = 0.0`; if `reduce_bg_colors`: `S = S * (50.0 / 256.0)`.
   - **Fast Path (`!enable_color_boost`):** 1 pass (`DrawPassthroughCrop`) bilinearly samples `src_texrender` via crop/zoom UV directly into `out_tex_a` (`GS_BGRA`).
   - **Color Path without dilation (`enable_color_boost && !outline_dilate`):** 1 pass (`DrawColorSingle`) samples `src_texrender` with crop/zoom UV, converts RGB→OpenCV HSV, applies Target Boost / Background Reduction above, then applies `shadow_reject` (`if shadow_reject > 0.001 && V < shadow_reject * 255.0 -> V = 0.0`) and `contrast_crush` (`if contrast_crush > 0.001 && mask <= 0.5 -> V *= (1.0 - contrast_crush)`), converts HSV→RGB, outputs `GS_BGRA` to `out_tex_a`.
   - **Color Path with dilation (`enable_color_boost && outline_dilate`):**
     - Pass 1 (`DrawHsvMask` → `out_tex_a`, `GS_RGBA`): runs RGB→OpenCV HSV + Target Boost / Background Reduction above and writes `(H/180.0, S/255.0, V/255.0, mask)`. Neither `shadow_reject` nor `contrast_crush` runs in Pass 1.
     - Pass 2 (`DrawDilateH` → `out_tex_b`, `GS_RGBA`): 5-tap horizontal max (`dx = -2..+2`) on `.a` (mask), preserving `.rgb`. *(Mathematically equivalent to 2 passes of 3×3 horizontal dilation; runs at `out_w × out_h` — deliberate improvement so thin outlines at high crop FOV aren't washed out by downscaling.)*
     - Pass 3 (`DrawDilateVFinish` → `out_tex_a`, `GS_BGRA`): 5-tap vertical max (`dy = -2..+2`) on `.a`. Strictly in order: (a) if dilated `mask > 0.5`: sets `H = target_hue` (`25.0` if only `boost_yellow`, `5.0` if only `boost_red`, else `145.0`), multiplies Pass 1's `(S, V)` by `340.0/256.0` and `290.0/256.0` and clamps `S ∈ [200.0, 250.0]`, `V ∈ [120.0, 235.0]` (lifting dilated border pixels to bright `V >= 120`, matching v2.1); (b) `shadow_reject` (`if shadow_reject > 0.001 && V < shadow_reject * 255.0 -> V = 0.0`); (c) `contrast_crush` (`if contrast_crush > 0.001 && mask <= 0.5 -> V *= (1.0 - contrast_crush)`); (d) HSV→RGB → `GS_BGRA`.
7. **2-Slot Async Staging Ring (`RING_SIZE = 2`, `GS_BGRA`, `out_w × out_h`):**
   - Chosen over 3-slot to halve pipeline latency (~1 frame = 4.17 ms @ 240 FPS vs ~8.3 ms) while still avoiding same-frame GPU flush stalls.
   - On each captured frame:
     - Read back `prev_idx = cur_idx ^ 1` if `ring[prev_idx].staged`: `gs_stagesurface_map` → copy tightly-packed `out_w * 4` bytes/row (respecting `linesize`) into worker's free BGRA slot → `gs_stagesurface_unmap` → submit & wake worker.
     - Stage current `final_tex` into `ring[cur_idx].surface`, set `ring[cur_idx].staged = true`, flip `cur_idx ^= 1`.
   - On resolution change, recreate texrenders and both staging surfaces cleanly (`staged = false`).
8. **Always call `obs_source_skip_video_filter(filter->context)`** at the end so OBS scene rendering stays unmodified.

#### Worker Thread, Dynamic TurboJPEG & UDP Wire Protocol (`src/udp_worker.c`)
- **Dynamic `turbojpeg.dll` resolution (no `SetDllDirectoryW`):**
  1. `GetModuleHandleW(L"turbojpeg.dll")` (already loaded by OBS `bin\64bit\`).
  2. `LoadLibraryW(L"turbojpeg.dll")` (OBS `bin\64bit\` on process exe dir).
  3. Fallback: `<plugin_dir>\turbojpeg.dll`, then `C:\libjpeg-turbo64\bin\turbojpeg.dll`.
  Logs resolved path via `blog(LOG_INFO, ...)` once on load; fails gracefully with `LOG_ERROR` without crashing OBS if absent.
- **Zero-alloc per-frame encoding:**
  - Preallocate `jpeg_buf` via `tjAlloc(tjBufSize(w, h, subsamp))` (only reallocate on `w/h/subsamp` change).
  - Call `tjCompress2(tj, bgra_buf, w, w * 4, h, TJPF_BGRX, &jpeg_buf, &jpeg_size, subsamp, quality, TJFLAG_FASTDCT | TJFLAG_NOREALLOC)`.
- **Non-blocking UDP Socket & Wire Framing (100% `MousebotCppv1.5.1.exe` compatible):**
  - Socket created/reconfigured exclusively inside the worker thread when `target_ip`/`target_port` generation counter changes (eliminates `update()` vs `video_render()` socket races completely!).
  - Options: `FIONBIO = 1` (non-blocking), `SO_SNDBUF = 4 * 1024 * 1024`.
  - Framing:
    - If `jpeg_size <= 65000`: 1 `sendto()` of raw JPEG bytes (`FF D8 ... FF D9`).
    - If `jpeg_size > 65000`: 8-byte little-endian header `struct { uint32_t total_size; uint16_t chunk_idx; uint16_t total_chunks; }` (`<IHH`), payload size `chunk_payload = max(1464, (jpeg_size + 999) / 1000)` (MTU-safe `1472 B` UDP datagram up to `1.46 MB`, and strictly `total_chunks <= 1000` for larger frames).
  - `WSAStartup`/`WSACleanup` protected by atomic init refcount (`InterlockedIncrement`/`InterlockedDecrement`).

### 4.3 Local PC1 Build Pipeline
- **`scripts/setup-build-env.ps1`:**
  1. Checks for MSVC `cl.exe` / `lib.exe` / `dumpbin.exe` via `vswhere.exe` or standard VS 2022 Build Tools paths; if missing, downloads official `vs_buildtools.exe` via `curl.exe` and installs `Microsoft.VisualStudio.Workload.VCTools` + `Microsoft.VisualStudio.Component.Windows11SDK.*` (`--includeRecommended --passive --norestart`).
  2. Checks for `cmake.exe`; if missing, downloads official portable CMake x64 `.zip` into `tools\cmake\`.
  3. Downloads official `obsproject/obs-studio` tag `30.0.0` (or `33.0.3`, matching local `obs.dll`) source archive via `curl.exe` + `tar.exe` and extracts `libobs\` headers into `deps\obs-sdk\include\` (generating minimal `obsconfig.h` with `LIBOBS_API_VER`).
  4. Generates `deps\obs-sdk\lib\obs.lib` directly from local `C:\Program Files\obs-studio\bin\64bit\obs.dll` using `dumpbin /EXPORTS` → `obs.def` → `lib /DEF:obs.def /OUT:obs.lib /MACHINE:X64`.
- **`build.ps1` & `build.bat`:**
  - Locates MSVC environment (`vcvars64.bat` / `VsDevCmd.bat -arch=amd64`) and `tools\cmake\bin\cmake.exe`.
  - Configures & builds Release x64 (`cmake -B build ... && cmake --build build --config Release`).
  - Runs `build\Release\test_udp_protocol.exe` and fails the build if any test fails.
  - Copies `build\Release\obs-color-correction.dll` → `obs-plugins\64bit\obs-color-correction.dll` and prints SHA-256.

### 4.4 Installer & Documentation Fixes
- **`install.ps1`:**
  1. Validate source DLL exists *before* calling `Stop-ObsProcessSafe`.
  2. Broaden `Find-ObsStudioDir`: check running `obs64` executable path first (handles portable/custom automatically), Registry, Steam (`Steam App 1905180` + `steamapps\common\OBS Studio`), and standard paths; verify `bin\64bit\obs64.exe` exists.
  3. Fix `-Uninstall`: if `$dstPlugin.orig.bak` exists, restore it; **otherwise if `$dstPlugin` exists, remove `$dstPlugin`** (stock OBS 28–33+ never ships `obs-color-correction.dll`).
  4. Avoid blindly overwriting OBS's `bin\64bit\turbojpeg.dll`: only copy bundled `turbojpeg.dll` if OBS does not have one or its version is older than `3.1.3` (keep `obs-plugins\64bit\turbojpeg.dll` optional fallback).
  5. Move `Test-ObsVideoFpsConfig` *outside* `try/catch` (after `.tmp` cleanup & `[SUCCESS]`). Fix `Restore-Rollback` to check `Wait-FileUnlocked` and clean up newly created `.orig.bak` on failed install.
  6. Fix `Test-ObsVideoFpsConfig`: scan both `%APPDATA%\obs-studio\basic\profiles` and `<ObsDir>\config\obs-studio\basic\profiles` (portable mode); parse leading numeric FPS from `FPSCommon` (`"24 NTSC"` → `24`); warn when `FPSType` is missing (OBS defaults to 30 FPS).
- **`install.bat`:**
  - Fix UAC elevation argument forwarding so quotes and `&` in paths cannot break `cmd` (`powershell.exe` reads args safely without `set "VELONET_ARGS=%*"` quote breakage), add `-Wait -PassThru` to `Start-Process` and exit with `$p.ExitCode`, and skip `pause` when invoked with CLI arguments (or `-NoPause`).
- **`README.md`:**
  - Update to v3.0: document `"OBS xUDP"` filter name, exact UI properties (no banners), local `build.bat` / `scripts/setup-build-env.ps1` instructions, `-Uninstall` behavior, OBS Safe Mode note if force-closed, and verified `MousebotCppv1.5.1.exe` HSV presets (`Purple (120, 95, 70) -> (160, 255, 255)`, `Yellow (20, 100, 100) -> (30, 255, 255)`, `Red (0, 100, 20)-(10, 255, 255) U (160, 100, 20)-(180, 255, 255)`).

---

## 5. Verification Strategy
1. **Automated C test suite (`test_udp_protocol.exe`):**
   - Wire protocol tests: raw JPEG `<= 65,000 B` (starts `FF D8`, ends `FF D9`, 1 datagram), chunked `> 65,000 B` (`<IHH` header validation matching `MousebotCppv1.5.1.exe`'s exact bounds `65001..10M`, `2..1000` chunks, `1464 B` payload), loopback UDP send/receive test on localhost port.
   - Dynamic `turbojpeg.dll` encode/decode round-trip test using `TJPF_BGRX` + `TJFLAG_FASTDCT | TJFLAG_NOREALLOC` (both `4:2:2` and `4:2:0`), asserting valid JPEG markers, dimensions, and latency `< 1 ms` for `320×320`.
   - FPS pacing unit test verifying `60`, `144`, `240`, `360` FPS limits (confirming `240` is NOT bypassed).
   - Reference HSV boost/dilation math test matching extracted v2.1 thresholds.
2. **OBS 33.0.3 Load Verification (PC1):**
   - Install via updated `install.ps1` and verify `obs-color-correction.dll` loads cleanly in OBS 33.0.3 logs (`Loaded Modules: obs-color-correction.dll`), `"OBS xUDP"` appears under Effect Filters without colliding with `"Color Correction"`, no banners appear, and `-Uninstall` removes it cleanly.
3. **Installer Pester / PowerShell smoke checks:** Verify `-Uninstall`, rollback, portable profile FPS parsing (`24 NTSC`, missing `FPSType`), and `install.bat` quoting with `&` in path.

---

## 6. Left to the Builder
- Exact CMake target layout, compiler warning flags (`/W4`), and `.gitignore` entries for `build/`, `tools/`, `deps/`.
- Exact HLSL helper decomposition inside `src/shader.h` (as long as the OpenCV HSV math, target ranges, 5-tap separable dilation, shadow reject, and contrast crush match Section 4.2).
- Whether `scripts/setup-build-env.ps1` pins a specific CMake 3.30+ patch version or queries latest stable release URL.
