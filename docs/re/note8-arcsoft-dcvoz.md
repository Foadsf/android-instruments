# Note8 dual camera: ArcSoft optical-zoom interface and the sync type (static RE, 2026-11-30)

Goal: get the wide and telephoto images of Samsung's HAL1 dual mode `"20"` out to an app as one synchronized pair. Dual mode feeds both sensors' frames to ArcSoft's optical-zoom library once per preview frame; an interposer of that library sees both. Used by `android/dcvoz_shim` and the bridge's stereo mode (`docs/units/camera-bridge.md`, "Stereo mode").

All binaries are 32-bit ARM. Addresses are file virtual addresses. Method: `llvm-objdump` disassembly, with PLT, Thumb-to-ARM veneer and literal-pool resolution by scratch annotators. Device checks are marked **(device)**.

| File | Where | SHA-256 |
|---|---|---|
| `libdualcam_optical_zoom.so` (ArcSoft) | stock firmware, pushed to `stocklib` | `c7196103fa0bb23ff47f35eac64b050df1dc613223f5ecb93293753931d12c99` |
| `libdualpreview_interface.so` (`CADCPluginPreview`) | same | `d81b9de9b825e24cea750b1fb113d7e557a84b6a634f0fe8205f93e70d02a333` |
| `libdualcapture_interface.so` | same | `21f951a10805ac3eec9d9fd01c00ae33478859fe0ca63d167ae2ef1ac9d352c6` |
| `libexynoscamera.so` | `/system/lib` (LineageOS 20) | `2bb3a0be0803f8d758be8b2d3d974827ed7711855e74b28f4228ee3768a60cbf` |
| `libuniplugin.so` | `/system/lib` | `2c7ef58532aa803772c8be5e62b16d0b7398b29a4c3802477690518cc68d0f29` |

None of these files is in the repository.

## Call path

`ExynosCameraFusionPreviewWrapper::execute` (0xf8b48) → `FusionWrapper::m_execute` (0xf82cc) → `uni_plugin_set` / `uni_plugin_process` (libuniplugin) → `CADCPluginPreview::process_plugin` → `ARC_DCVOZ_Process` (plugin call site 0x165c).

`execute` receives an array of two `camera2_shot_ext` (stride 0x8ae0): [0] is the wide camera, [1] is the tele. `m_execute` loops over both and calls `uni_plugin_set(index 0, record)` for each, **but only when the sync type at `[this+0x2bc]` is 2**. Under sync type 1 (wide only) or 3 (tele only), one record is refreshed and the other is stale or empty. **(device)** Under sync type 1, the tele record's type word stays 0.

## Exports of `libdualcam_optical_zoom.so`

The library exports 23 functions. `SONAME` is `libdualcam_optical_zoom.so`. NEEDED: libOpenCL, liblog, libdl, libc, libm. The preview plugin imports 11 `ARC_DCVOZ_*` functions and the capture plugin imports 8 `ARC_DCIOZ_*` functions, so a replacement must export all 23. The library calls its own `ARC_DCVOZ_Uninit` and `ARC_DCIOZ_Uninit` through its PLT (JUMP_SLOTs 0x138e20 and 0x138e18), so the original keeps working when loaded `RTLD_LOCAL` behind an interposer.

| Group | Function @ address |
|---|---|
| DCIOZ (capture) | GetInputCropROI 0x411c, GetMetaData 0x430c, GetVersion 0x40cc, GetZoomVal 0x431c, Init 0x3f78, Process 0x41b4, SetImageSize 0x40e0, SetZoomList 0x4318, Uninit 0x407c |
| DCOZ | DownScaleFloat 0x4938 |
| DCVOZ (preview) | GetResultRectBaseOnTele 0x4898, GetResultRectBaseOnWide 0x4814, GetSwitchModePassParam 0x491c, GetTeleRectBaseOnResult 0x471c, GetVersion 0x4594, GetWideRectBaseOnResult 0x4798, GetZoomVal 0x46fc, Init 0x4378, Process 0x45a8, SetPreviewSize 0x44f0, SetSwitchModePassParam 0x492a, SetZoomList 0x46f8, Uninit 0x44a0 |

Plugin version string: "1.0.12021.134", tag "ArcSoft_DualCamera_Opticalzoom_Preview".

## Signatures

`ASVLOFFSCREEN`, 32-bit, 0x2c bytes: `u32 format; i32 width, height; u8 *plane[4]; i32 pitch[4]`. Format 0x802 is NV21.

```c
MRESULT ARC_DCVOZ_Process(MHandle h,
    ASVLOFFSCREEN *wide,      /* r1 */
    ASVLOFFSCREEN *tele,      /* r2 */
    void *ratio,              /* r3: plugin obj+0x130, 4 floats: wide zoom/view, tele zoom/view */
    void *camparam,           /* [sp]: obj+0x168, in/out; reads 0x00-0x6c, writes +0x38, +0x78-0x98 */
    ASVLOFFSCREEN *dst,       /* [sp+4] */
    int32_t wide_fd[3], int32_t tele_fd[3], int32_t dst_fd[3]);   /* ION fds */
MRESULT ARC_DCVOZ_Init(MHandle *out, void *calib);   /* calib: obj+0x12c; +8 non-NULL, +0xc in {0xc8, 0x800, 0x200} */
MRESULT ARC_DCVOZ_SetPreviewSize(MHandle h, int32_t sizes[10], int mode);   /* mode 8 or 0xa */
```

- Every image is NV21 with pitch equal to width on both planes. **(device)** At 1440x1080: wide and tele are 1440x1080, pitch 1440. SetPreviewSize logged `4032 3024 4032 3024 1440 1080 1440 1080 1440 1080`, mode 8.
- `Init` allocates 0x258 bytes plus a 0x3200000-byte work buffer. The plugin calls it at 0x1396.
- `dst` is the tele output (obj+0xd8 size, planes obj+0xa4/0xa8), or the wide output (obj+0x50, obj+0x1c) when bit 2 of obj+0x1a0 is set (set_plugin index 28).

## `CADCPluginPreview` object (reached from Process as `camparam - 0x168`)

`set_plugin(index 0, record)` stores a 0x88-byte UniPlugin buffer record. Its word 0 is the camera type: type 2 (wide) is copied to obj+0x08 and type 3 (tele) to obj+0x90.

Record offsets:

| Offset | Field |
|---|---|
| +0 | type |
| +8/+0xc | input Y/UV |
| +0x14/+0x18 | output Y/UV |
| +0x20 | input fd triple |
| +0x2c | output fd triple |
| +0x38 | color format |
| +0x40 | input w/h |
| +0x48 | output w/h |
| +0x60 | 64-bit sensor timestamp (from `shot_ext + 0x2a28`) |

Just before Process, `process_plugin` copies the wide +0x60 value (obj+0x68) to **obj+0x1d0** and the tele value (obj+0xf0) to **obj+0x1d8**.

| obj offset | Meaning | Interposer use |
|---|---|---|
| 0x08 / 0x90 | wide / tele camera type (2 / 3) | layout check |
| 0x10 / 0x98 | wide / tele input Y pointer | must equal `wide->plane[0]` / `tele->plane[0]` |
| 0x1d0 / 0x1d8 | wide / tele sensor timestamp, ns | pair timestamps |

**(device)** The timestamps are `CLOCK_BOOTTIME`. Process ran 58 ms after the wide timestamp by `CLOCK_BOOTTIME`. The fused frame's HAL1 window timestamp equals the wide timestamp exactly (6 of 6 logged frames).

`set_plugin` jump table (index → handler):

| Index | Handler |
|---|---|
| 5 | 0x1806, AF state per type |
| 8 | 0x186c, 16 bytes to obj+0x118 |
| 11 | 0x187a, camera parameters per type into obj+0x168.. (from `shot_ext` 0x5048, 0x504c, 0x4f5c, 0x28b0) |
| 17 | flag 0x80000 |
| 26 | ratios, obj+0x130..0x144 |
| 27 | calibration (dumped to `/sdcard/DCIM/dualcam_optical_zoom_calibration_input.bin` when a config flag is set) |
| 28 | flag 0x4, selects the output camera |
| 29 | flag 0x8 |
| 30 | SetPreviewSize |
| 31 | obj+0x160 |
| 32 | SetZoomList |
| 33 | flag 0x80 |
| 35 | flag 0x100 |

## Sync type: how to keep both sensors streaming

`updateDualCameraSyncType(level)` (`libexynoscamera.so` 0x9f318) takes the zoom **level** (`getZoomLevel`, vtable 0xf0), not the ratio:

| Condition | Preview sync type | Reprocessing |
|---|---|---|
| `getFlagForceSwitchingOnly` (vt 0x148) | 1 if level ≤ 300, else 3 | same |
| level > 600 | 3 | 3 |
| level ≤ 175 | 1, or 2 if `getDelayedZoomMode` (vt 0x104) | 1 |
| 175 < level ≤ 600 | 2 | 2, or 3 if level > 300 |

The HAL1 `max-zoom` is 100, so an ordinary `zoom=` value always gives sync type 1 and only the wide sensor feeds ArcSoft. **(device)** zoom=200 is rejected with -22. The bypass is the delayed-zoom path that Samsung's zoom button uses:

1. `send_command(0x734, 1, 0)`: in `ExynosCamera::sendCommand`, the jump table at 0xbeea6 (`subw r0, r7, #0x731`, case 3 → 0xbf732) calls `setDelayedZoomCmd(id, true)`.
2. `zoom=301`: `checkZoomLevel` → `checkDelayedZoomMode(301)` (0x9ef28) sets delayed-zoom mode. **(device)** Log: `setDelayedZoom False -> True`, `standby mode(4) syncType(2)` for camera 3.
3. About 1 s later, `m_handlePreviewFrame` (`checkDelayedZoomCond`, 0xc051c) applies `setZoomLevel(301)` and clears delayed mode. Level 301 falls in the 175–600 band, so preview stays at sync type 2. **(device)** Frames continued through 8 s with both timestamps advancing on every call.

The first ~5 Process calls after `start_preview` still have tele type 0 (the tele is starting). The interposer rejects them by its layout check.

## Stereo after the first session: the provider-wide fallback flag (2026-11-30)

Symptom: stereo worked only in the first camera-2 session after a provider restart. Every later session logged `zoom=301 -22`, then `layout check failed (types 2/0)` on every Process call and `copied 0`. Restarting the provider fixed it until the next failure.

**(device)** Probe sessions (one `start_preview` each) never triggered it: four in a row all delivered pairs. A HoloScan scan did. In one camera session the bridge started preview twice, because the app's `abortCaptures` made the bridge stop and restart HAL1 preview. The scan itself still delivered (174 frames), but the next session got -22. The HAL's `checkZoomLevel` logged `Invalid value (Min: 0, Max: 100, Value: 301)`, and there was no `setDelayedZoom False -> True` after `USE_ZOOM_BTN`.

Static path (`libexynoscamera.so`, offsets as in the table above; the first PT_LOAD is at vaddr 0x4000, so runtime address = `dl_iterate_phdr` bias + offset):

1. `checkDelayedZoomMode(301)` (0x9ef28) arms delayed zoom only if all of these hold: `getDelayedZoomMode()` (vt 0x104) is false, `getFallback()` (vt 0x11c) is false, `getDualCameraMode()` (vt 0x1c4) is true, and the command byte that `USE_ZOOM_BTN` sets is set. Otherwise `checkZoomLevel` (0x9ed20) range-checks 301 against max-zoom 100 and returns -22.
2. `getFallback()` reads byte +0x228 of `ExynosCamera1DualParameters`. That object is one function-local static per provider process, at 0x162a38 (guard 0x16b778; getter at 0x99dc4, literal 0xc8c5e at 0x99e20). `ExynosCamera1Parameters` holds a pointer to it at +0x923c. Closing the camera does not reset it.
3. `ExynosCamera1DualParameters::clearDualCameraInformation(int)` (0x98be4) runs on every `startPreview` (log `clearAllCameraInformation`). It sets fallback = 1 when the selected camera (+0x24c) is 2 and the stored zoom (+0x194) is greater than 300. It never clears fallback.
4. The stored zoom is written by `setZoomLevel` (0x9f038). The arm path in `checkZoomLevel` calls `setZoomLevel(0)`, so the first `startPreview` after an arm sees zoom 0. About 1 s later, the delayed zoom stores 301. A second `startPreview` in the same session has no arm in between, sees 301, and sets fallback.
5. `setFallback(int, bool)` (0x97f48) is the only setter that clears the flag (with log `[Fallback] fallback(1->0)`). It does nothing while byte +0x1a4 is set, and it will not clear while (byte +0x8d3b and stored zoom > 300) or while fallback is disabled (+0x248 == 0). Its only internal callers are the lux/distance logic in `setMasterFallbackCond` (after 30 non-fallback frames), which does not run while the HAL is stuck in sync type 1.

So a single restart of preview inside one stereo session poisons every later session. Samsung's lux and distance fallback can set the same flag (`setMasterFallbackCond`, 3 frames in a row), so a dark scene could do the same.

Fix (`android/camshim/bridge_dual_state.c`, logic in `core/exynos_dual`, host-tested against a model of steps 1–5): the bridge resolves the singleton from the HAL's exported `ExynosCamera1DualParameters::{get,set}{Zoom,Fallback}`. The bias comes from `dl_iterate_phdr`, and the instance offset is accepted only if `getFallback` sits at bias + 0x98002, the getter's literal is 0xc8c5e and the guard is set. The bridge then calls the HAL's own setters: stored zoom to 0 if it is above 300, then `setFallback(false)`. This runs before the zoom arm at open and before every `start_preview`. After a restart, the bridge puts the stored zoom back once preview runs. **(device)** With the fix, nine sessions ran on one provider process (PID 11653) with no restart. One session was deliberately poisoned with the test hook `debug.instruments.stereo.keep_restart_zoom=1`, and at the next open the HAL logged `fallback(1->0)`. Every armed session delivered pairs (results in `docs/units/camera-bridge.md`).

## Device measurements (stereo trial, 2026-11-30, `results/sm-n950f/stereo_20261130_134714.json`)

| Measurement | Value |
|---|---|
| Delivered frames | 224 in 8 s (28.0 fps) |
| Pairs that missed (all within the first 0.3 s) | 12 |
| Tele/wide scale | 1.88 by NCC (0.97) |
| tele − wide sensor offset | starts at −2.2 ms, within 1 ms after 1.0 s; ≤ 70 µs thereafter (9 samples) |

In two earlier runs the offset started at +4.3 ms and at +7.9 ms. It moved towards 0 at about 2.5 ms/s and locked near −40 µs after 3 s. This looks like a frame-sync servo pulling the follower sensor onto the master, but that is inferred from the timestamps alone.
