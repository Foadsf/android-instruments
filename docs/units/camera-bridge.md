# Unit: HAL1-to-HAL3 camera bridge (Note8 telephoto)

- **Stage:** 1 (device capability), prerequisite for any telephoto use on the Note8
- **Paths:** `android/hal1probe` (proof), `android/camshim` (the bridge will live here), `core/camera_params`, `core/camera_idmap`; stereo mode: `android/dcvoz_shim`, `core/stereo_pair`, `core/exynos_dual`, `tools/camshim/stereo_check.py`, `tools/camshim/stereo_trial.py`

## Why

On the Note8 (LineageOS 20) the HAL3 library cannot stream the telephoto (see `docs/re/note8-telephoto-dual-mode.md`). Samsung's HAL1 library can: on 2026-11-14 `hal1probe` (root, camera provider stopped) opened the telephoto with `open_legacy("3", HAL1)` and received **89 NV21 1920x1080 preview frames in 3 s (about 30 fps)**, a real image of the same scene as the wide camera at about 1.7x, kernel log `sensor ID(33)`, `REAR_2ND(Tele)`. Camera 0 through HAL1: 79 frames in 3 s. No preview window was needed. Neither run crashed.

Dual mode (`open_legacy("20")`, main 0 + tele 3) opens both cameras but `start_preview` fails with -19 at `[Fusion] DUAL_PREVEIW m_initDualSolution() failed!!`, because Samsung's fusion plugins `libdualpreview_interface.so` and `libdualcapture_interface.so` are not on this ROM (only `libuniplugin.so` is).

## HAL1 facts the bridge relies on (static analysis, confirmed on the phone where noted)

- `open_legacy(id, any non-zero version)` gives a HAL1 `camera_device_t`; IDs `"0"`, `"1"`, `"3"` (`"50"` = 3, `"90"` = 2) open single cameras, `"20"` opens dual. Confirmed for 0 and 3.
- Module `set_callbacks` must be called before opening: the HAL reports torch status during open (NULL callbacks crashed at offset 4). Confirmed.
- With no preview window the HAL allocates internal preview buffers and delivers frames by `data_cb(CAMERA_MSG_PREVIEW_FRAME)` with memory obtained through the client's `get_memory(ion_fd, size, 1, user)`, released right after the callback. Confirmed.
- `set_preview_window(preview_stream_ops*)` makes the HAL render into client-provided gralloc buffers (buffer-manager type 2). Not yet exercised.

## Design

The shim keeps exposing framework camera 2. Instead of forwarding camera 2 to the vendor HAL3 device (which cannot stream it), the shim implements a HAL3 `camera3_device_t` itself for that ID and drives the vendor HAL1 device `"3"` underneath:

| HAL3 call | Bridge action |
|---|---|
| `get_camera_info(2)` | vendor HAL3 `get_camera_info(3)` (static metadata already correct: 4.2 mm, 3.2 x 2.4 mm) |
| `open` | vendor `open_legacy("3")`, `set_callbacks` |
| `configure_streams` | accept one YUV/implementation-defined stream; set HAL1 `preview-size` to its size (from HAL1 `preview-size-values`), `preview-format` to match |
| `process_capture_request` | queue the request's output buffer; a `preview_stream_ops` implementation hands queued gralloc buffers to HAL1 on `dequeue_buffer` and, on `enqueue_buffer`, returns them in `process_capture_result` with shutter timestamp and minimal result metadata (zero copy) |
| controls | map AF/AE/manual focus to HAL1 parameters (`focus-mode`, `focus-distance` equivalents) |
| `flush`, `close` | `stop_preview`, `release`, `close` |

Fallback if the `preview_stream_ops` path misbehaves: copy from the data callback into the HAL3 buffer (needs gralloc lock in the provider process).

## Milestones, each with its own device test

1. `hal1probe --window`: a `preview_stream_ops` backed by test buffers, to prove HAL1 renders through a window. Pass: frames enqueued at >= 20 fps.
2. Bridge skeleton: camera 2 opens, configures one 1920x1080 YUV stream, the probe app's `CONTROL` trial on camera 2 WORKS (>= 10 frames in 2 s).
3. Size and format coverage: every YUV size in camera 2's stream map either works or is removed from the advertised map.
4. Focus control mapped; verified by the reported lens position.
5. Dual (wide + tele): needs Samsung's fusion plugin or a stub that satisfies `m_initDualSolution`; separate decision.

## Milestone 1 result (2026-11-14): window path runs, buffers stay empty

`hal1probe ... 3 3 --window` with AHardwareBuffer-backed buffers: the HAL asked for format `0x11e` (Samsung private, two-plane NV21), usage `0x20933`, 9 buffers. `0x11e` cannot be allocated through the NDK, so the window fell back to `0x23` (YCbCr_420_888). The HAL dequeued and enqueued 85 buffers in 3 s, but every saved frame was all zeros (frames 1 and 30; also with the stride set to 1920). Log: `MCSC_PREVIEW ... exynos_v4l2_qbuf(...) fail (-1)`, `putBuffer() fail ... ret(-22)`. The ISP's preview output node rejects buffers that are not in its configured format, and the HAL hands them back unfilled. **Zero copy with framework-allocated standard YUV buffers does not work on this ROM.**

Way forward, found on the phone: the ROM ships the legacy gralloc module `gralloc.exynos5.so` behind `android.hardware.graphics.allocator@2.0-impl` / `mapper@2.0-impl` (passthrough). Through the gralloc0 interface (`hw_get_module("gralloc")`, alloc device `"gpu0"`, `lock`/`lock_ycbcr`):

- **1b.** Allocate the window buffers in the HAL's own format `0x11e` and verify the saved frame holds an image (zero copy inside the bridge's private buffers).
- **Copy path for the bridge.** Lock the framework's output buffer with the gralloc0 module inside the camera provider and copy each HAL1 frame into it (NV21 to the buffer's real plane layout).

## Dual mode with the stock fusion plugins (2026-11-14)

Source: Foad's own stock firmware backup `N950FXXUGDZEB` (Android 9) from his Drive, system image extracted with `tools/re/samsung_system_image.py`. LineageOS's `libexynoscamera.so` differs from stock only in build ID, build-date string and the compressed debug section (7 runs, same size); `libuniplugin.so` is identical. The three missing libraries (32-bit) were pushed to `/data/local/tmp/instruments/stocklib` and given to `hal1probe` alone through `LD_LIBRARY_PATH` (nothing on `/system` changed):

| File | SHA-256 |
|---|---|
| `libdualpreview_interface.so` | `d81b9de9b825e24cea750b1fb113d7e557a84b6a634f0fe8205f93e70d02a333` |
| `libdualcapture_interface.so` | `21f951a10805ac3eec9d9fd01c00ae33478859fe0ca63d167ae2ef1ac9d352c6` |
| `libdualcam_optical_zoom.so` (needs only `libOpenCL.so`) | `c7196103fa0bb23ff47f35eac64b050df1dc613223f5ecb93293753931d12c99` |

Results:

- Both plugins load (`dlopen(17:DualPreviewPlugin) is succeeded`).
- Without a window, dual `start_preview` crashes the process (not the phone) in `ExynosCameraGrallocAllocator::setBufferCount` (NULL allocator): dual mode needs a preview window.
- **With the window, dual mode runs: `start_preview` 0, 81 frames in 3 s, 24 fps by the HAL's own timestamps, and the frames hold a real image in the standard `0x23` buffers** (the fusion stage writes them, unlike the single-camera ISP path). Both cameras run: `CAM_ID(3)` starts, sensor 33 / `REAR_2ND(Tele)`, `DualPreviewSelector` pairs frames.
- **At `zoom=30` (2.0x) the output is still the wide camera, digitally cropped.** Log: wide `cropRect(1014, 570, 2006, 1128)`, tele zoom 1.0, sync type stays 1. Geometry agrees: the wall mark lands where a 2x crop of the wide frame predicts (about 1094, 468 vs observed 1060, 470) and not where the telephoto frame has it (1150, 710). Inference: Samsung's fallback (`setMasterLuxFBCond`, `setMasterDistanceFBCond`) kept the wide camera as master because the scene was dim and close; not yet tested in daylight at a distance.

### Daylight at a distance (2026-11-14, same session)

Same scene, phone held still, three back-to-back runs: dual `zoom=30 --window` for 8 s (241 frames, 29 fps by HAL timestamps, frame 150 saved), then the telephoto alone (`"3"`) and the wide camera alone (`"0"`). Similarity transforms by ORB + RANSAC (`scale_match.py`, scratch tool):

| Pair | Scale | Telephoto hypothesis | Wide 2.009x crop hypothesis |
|---|---|---|---|
| telephoto vs wide | 1.902 | (measured lens ratio on these streams) | |
| dual 2x vs telephoto | **1.008** (601/805 inliers, 0.2 deg) | 1.000 | 1.056 |
| dual 2x vs wide | **1.909** | 1.902 | 2.009 |

**In daylight at a distance, Samsung's dual mode at 2x outputs the telephoto, at 29 fps, into standard YUV buffers.** Indoors (dim, close) the same mode kept the wide camera, cropped, which matches Samsung's lux and distance fallback. Consequence for the bridge: dual mode gives zero-copy telephoto frames only when Samsung's fallback allows (bright, distant scenes); the single-camera HAL1 telephoto (`"3"`, data callbacks) is unconditional but needs the copy path. For microscope work (close range) the copy path is the one that matters.

## Dual-mode bridge as a HAL3 device (2026-11-14)

`android/camshim/bridge.c` (+ `bridge_meta.c`, `bridge_hal1.c`, `core/camera_bridge_queue`): framework camera 2 opens HAL1 `open_legacy("20")` with `zoom=30`, and the framework's output buffers become the HAL1 preview window. Plugins are preloaded from `persist.instruments.camera.plugin_dir` before the vendor module loads (its plugin thread looks for them at start-up; preloading at open time was too late: `DUAL_PREVIEW plugin load failed`). `persist.instruments.camera.bridge=0` falls back to the vendor's own HAL3 device.

Probe CONTROL trial on camera 2 (1440x1080 YUV), in order of fixes:

1. `configure` failed in the framework: `Camera HAL requested max_buffer count: 0`. A raw dump of `camera3_stream_t` showed **`usage` is 64-bit in this provider** (words 4-5 usage, 6 max_buffers, 8 data_space `0x08C20000` JFIF); `legacy_camera3.h` had `uint32_t` and every later field was shifted.
2. `start_preview` blocked 5 s and failed: HAL1 dequeues its whole set (9 buffers) inside `start_preview`, and the request thread was the one waiting. Now a starter thread runs it.
3. Configured, `start_preview` 0, **9 frames delivered, then nothing** (`results/sm-n950f/probe_20261114_*`, verdict PARTIAL_FRAMES). Window trace: the first 9 framework buffers are dequeued and filled; the 10th (a handle HAL1 never registered) is cancelled immediately, again and again (`Gralloc buffer collector has no Buffer`). **Samsung's HAL1 only fills the 9 buffers it registered at start; the framework circulates more than 9 (HAL max_buffers + the consumer's).** Zero copy into framework buffers therefore does not work for a general consumer.

### Copy path (2026-11-14): camera 2 WORKS

HAL1 now fills a private pool (`bridge_pool.c`: 9 `AHardwareBuffer` `0x23`, usage camera write + CPU read + the HAL's `0x20933`). On each filled frame the bridge takes the oldest pending request, waits its acquire fence, and copies the frame into the framework buffer with `core/yuv_copy` (host-tested: NV12, NV21, I420, padded rows; negative control). A frame with no pending request is dropped and the pool buffer goes straight back to HAL1. A failed copy fails that one request (`bq_fail`).

- `AHardwareBuffer_createFromHandle` (clone) refused every framework buffer with -22, for any stride or usage tried. The provider has already imported these buffers, so the bridge locks them as they are through the device's gralloc1 module (`bridge_gralloc1.c`; Mali `gralloc.exynos5.so`, module API 1.0, `lock_flex`/`unlock`). The function numbers were taken from AOSP `gralloc1.h` and cross-checked on the phone: `GET_DIMENSIONS` returns 1440x1080 and `GET_FORMAT` `0x11` (NV21) with 3 flex planes for the framework buffer.
- Probe CONTROL trial on camera 2, 1440x1080 YUV: **verdict WORKS, 49 and 46 frames in 2 s** (two runs; `results/sm-n950f/probe_20261114_104558-5518.json`, `probe_20261114_104741-6931.json`), 0 capture failures; the bridge logged copied 49/46, dropped 0, copy failed 0.
- Content: with `persist.instruments.camera.bridge_dump` set, frame 31 was read back from the framework buffer after the copy (NV21 SHA-256 `3AB67D21...B36434B8`, kept outside the repo because it shows the room): a real image of the close indoor wall, mean luma 168.4.
- Not determined for this run: which sensor the fusion stage chose. The scene was close and indoor, where the earlier test saw Samsung fall back to a wide-camera crop; the later daylight run is under "Which sensor at 2x" below.

Cost: one CPU copy per frame, about 2.3 MB at 1440x1080.

### Stall after ~50 frames, fixed by a copier thread (2026-11-14)

Longer trials (new `stream_ms` probe extra, `run_probe.py --stream-ms`) showed the stream stopping after 52 and 75 frames in two 8 s runs: HAL1's buffer manager reported `Failed to get available gralloc buffer from buffer collector` every frame, while the pool trace showed the last dequeue had succeeded and HAL1 simply stopped calling the window. The 2 s runs above ended before this showed. Separating check at the same scene: Samsung's dual mode through hal1probe's window (no copy, no framework calls) ran 8 s at 24.6 fps with no stall. The difference was the bridge doing the copy and the framework result callback on HAL1's enqueue thread. `bridge_window.c` now queues the filled buffer and returns at once; a copier thread copies and delivers. After the change: four 8 s runs, 201/202/201/201 frames (25 fps), no collector errors, 0 failed copies (`results/sm-n950f/probe_20261114_1130*`, `_113220-8d04`).

Gap in the oracle: the trial verdict is WORKS at >= 10 frames regardless of length, so the stalled runs (52 and 75 frames in 8 s) also read WORKS. A rate-based threshold would catch a stall; not changed here.

### Which sensor at 2x: the telephoto, when the scene allows it (2026-11-14)

The second "daylight" attempt (11:2x) had the phone facing the same close indoor wall: the telephoto-only frame was the blurred wall, and ORB found too few features to measure scale between any pair.

Third attempt (14:18-14:19), phone pointed up at the ceiling and a daylit skylight (a few metres away): an 8 s camera 2 trial through the bridge (238 frames copied, 0 dropped, 0 failed; `results/sm-n950f/probe_20261114_141832-4435.json`), copied frame 150 read back from the framework buffer, then hal1probe frames of the telephoto alone (`"3"`) and the wide camera alone (`"0"`) at 1440x1080. Images kept outside the repo (`note8_camera_stack/bridge/day3_*`).

| Pair | Scale | Telephoto hypothesis | Wide 2x crop hypothesis |
|---|---|---|---|
| telephoto vs wide | 1.867 (136/406 inliers) | (lens ratio on these streams) | |
| bridge frame 150 vs telephoto | **1.000** (280/451 inliers) | 1.000 | about 1.07 |
| bridge frame 150 vs wide | **1.885** (68/168 inliers) | 1.867 | about 2.0 |

**Camera 2 through the bridge delivered the telephoto image to an app at 2x.** The phone moved between captures (shift about 470 px), which changes position but not scale. Limits: one frame of one run was checked, so a switch to the wide crop mid-stream (Samsung's lux and distance fallback, as seen in the dim close scene) is still possible and is not flagged by the bridge. For close-range work the fallback is expected to pick the wide crop.

## Telephoto-only mode, now the default (2026-11-14)

Dual mode hands the output to Samsung's fusion stage, which picks a wide-camera crop for dim or close scenes: the wrong choice for microscope work. Camera 2 now opens HAL1 `"3"` (the telephoto alone) by default; `persist.instruments.camera.bridge_mode=dual` restores dual mode. `"3"` rejects standard window buffers (milestone 1), so the bridge sets no window and enables `CAMERA_MSG_PREVIEW_FRAME`: each NV21 callback frame is copied into one of 4 CPU slots on HAL1's thread (the callback memory is freed when it returns) and the existing copier thread copies the slot into the framework buffer (`bridge_tele.c`; packed NV21 is described for `yuv420_copy` by the new host-tested `yuv_describe_nv21`). Shutter timestamps are `CLOCK_BOOTTIME`, matching camera 3's `timestampSource` REALTIME. Cost: two CPU copies per frame.

Device results, phone close to a wall:

- 8 s camera 2 trial: WORKS, 231 frames copied, 5 dropped (no free slot), 0 failed (`results/sm-n950f/probe_20261114_143141-8f3d.json`).
- Which sensor runs, from the kernel log (cleared before the run): in telephoto-only mode only sensor position 2 opens (`REAR_2ND(Tele)`), and position 0 (wide) never starts (`probe_20261114_143451-a71d`). The same check in dual mode opened positions 0 and 2.
- Image: copied frame 150 against hal1probe frames of `"3"` and `"0"` taken right after. ORB found too few features on the blurred wall, so scale was found by normalised cross-correlation (scratch `ncc_scale.py`, checked on the daylight set: 1.87, the same as ORB). Bridge vs telephoto: best scale 0.99 (NCC 0.983); bridge vs wide: 1.89; telephoto vs wide: 1.92.
- Not shown: that dual mode would have cropped the wide camera at this scene. Its frame also measured 0.99 against the telephoto (`probe_20261114_143401-5075`), so this scene does not separate the modes by image. The kernel log does: telephoto-only mode never starts the wide sensor, so its output cannot be a wide crop.

## Surviving reboots (2026-11-14)

`tools/camshim/note8_telephoto.py persist` installs one init script, `/system/etc/init/instruments_camshim.rc`, that bind-mounts `/data/local/tmp/instruments/camera.universal8895.so` over the camera HAL `on post-fs-data`. The camera provider is `class hal`, started `on boot`, so the mount is in place first. `/` is plain ext4 on this build (`/dev/block/sda15`, no dm-verity device), so the one-time remount turns off no verification. `unpersist` deletes the script. A ROM update replaces `/system` and removes it.

Verified: after `adb reboot` (boot completed in about 32 s), with adb back to non-root, `/proc/mounts` showed the bind mount, the camera service listed 3 devices, and the probe app's camera 2 trial was WORKS with 232 frames in 8 s through `open_legacy("3")` (`probe_20261114_143841-bc75`).

## Wide (HAL3) and telephoto (HAL1 bridge) at the same time: the ISP refuses (2026-11-30)

Question from HoloScan Core (metric stereo from the two rear cameras): telephoto-only mode starts only the tele sensor, so can the framework run camera 0 (vendor HAL3) and camera 2 (bridge, HAL1 `"3"`) together?

- The shim reports camera 2 with resource cost 100 and a conflict with camera 0, so the camera service rejects the second open ("Too many cameras already open"). `persist.instruments.camera.concurrent=1` (default off; without it the shim is unchanged) reports cost 49 and no conflict. The camera service caps the open total at 100 and camera 0 costs 51, so a cost of 50 is still rejected.
- With the property set, both cameras open and configure (1280x720 YUV each), but neither delivers a frame (0 fps for 6 s). Kernel log: `fimc_is_hardware_open ... chain create fail`, `fimc_is_ischain_init ... open fail`, and the vendor HAL3 `MCSC setupPipe fail, ret(-38)` for camera 0. The ISP firmware will not build a second independent chain; only the HAL1 dual path sets up the master/follower pair.
- Opening the telephoto first fails with camera error 4. After the attempt every camera streamed 0 fps on its own until a reboot. After `adb reboot`, camera 0 ran at 30.0 fps and camera 2 at 30.3 fps again. No kernel panic.

Conclusion: on this ROM, no framework-level setting gives two independent streams. The remaining route to synchronized wide + tele frames is dual mode `"20"`. There, `libdualpreview_interface.so` (24 KB, `CADCPluginPreview`) calls ArcSoft `ARC_DCVOZ_Process` in `libdualcam_optical_zoom.so` with both sensors' images. An interposer library that exports the `ARC_DCVOZ_*` symbols could copy the pair out and forward the call to the original. Done: see "Stereo mode" below and `docs/re/note8-arcsoft-dcvoz.md`.

## Stereo mode: wide | tele side by side on camera 2 (2026-11-30)

`persist.instruments.camera.bridge_mode=stereo` makes framework camera 2 deliver, in each YUV frame, the wide image in the left half and the telephoto image in the right half. Both come from the same Samsung dual-mode (`"20"`) frame pair, and each frame carries both sensor timestamps. Static analysis: `docs/re/note8-arcsoft-dcvoz.md`.

### How it works

1. `persist.instruments.camera.plugin_dir` points at a directory holding the interposer `libdualcam_optical_zoom.so` (`android/dcvoz_shim`, built by `android/camshim/build.ps1`), the original ArcSoft library renamed `libdualcam_optical_zoom_arc.so`, and the two stock fusion plugins; `tools/camshim/stereo_trial.py install` sets this up from `stocklib` on the phone. The bridge preloads the interposer. Because it has the original's SONAME, the fusion plugin binds to it. The interposer forwards all 23 ArcSoft exports to the original (ARM tail calls through a table).
2. At open the bridge sends Samsung's `USE_ZOOM_BTN` command (`send_command(0x734, 1, 0)`) and sets `zoom=301`. This puts the HAL in sync type 2, so both sensors stream and both feed ArcSoft. It also sets `preview-fps-range=30000,30000`, so auto-exposure cannot drop the rate in dim scenes.
3. In each `ARC_DCVOZ_Process` call, the interposer checks the plugin's object layout. It then centre-crops both inputs to W/2 x H, composes them side by side into a ring slot (`core/stereo_pair`, host-tested), and calls the original. The ring has 8 slots, keyed by the wide sensor timestamp.
4. HAL1 still renders its fused preview into the bridge's pool. That frame's window timestamp equals the wide sensor timestamp of its own Process call. The copier takes the ring slot whose key is within 2 ms of the window timestamp and copies it into the framework buffer. The fused image itself is discarded. If no pair matches, that request fails (`-EAGAIN`, counted as a capture failure), and the bridge never substitutes another pair.

### Frame contract (consumer side, e.g. HoloScan)

- **Format:** the stream size the app configures, W x H (W a multiple of 4, ≥ 64; H even). NV21 or whatever YUV layout the framework buffer has; `yuv420_copy` handles the plane layout.
- **Left half** (columns 0..W/2−1): the wide camera's centre crop at native pixels (no scaling). **Right half:** the telephoto's centre crop. At 1440x1080 both sensors deliver 1440x1080, so each half is the central 720 x 1080 of its camera; the crop origin is (360, 0) in that camera's own frame. A source smaller than its half is centred on black (Y 0, VU 128).
- **Header:** the first 64 bytes of luma row 0, so the left half's row 0 isn't image data. Reject a frame whose magic, version or check value does not match (table below); `tools/camshim/stereo_check.py` (`decode_header`) is a reference decoder.
- **Shutter timestamp** (`SENSOR_TIMESTAMP` in the capture result): wide_ts. Camera 2 reports `timestampSource` REALTIME, which is consistent with this.
- **Pair alignment:** use tele_ts − wide_ts from the header, frame by frame (see the timing results below). A consumer that needs exposure-synchronous pairs should drop frames with |tele_ts − wide_ts| above its own limit. The offset converges within about 1–3 s of stream start.
- **Geometry:** tele/wide scale 1.88 on these crops. Calibrate both cameras' intrinsics and extrinsics on the halves as delivered: the crop is fixed for a given stream size, and the header states it.

Header layout, little-endian:

| Bytes | Field |
|---|---|
| 0 | magic `0x52545349` ("ISTR") |
| 4 | version 1 |
| 8 | seq (1, 2, … per composed pair; gaps mean pairs were dropped) |
| 12 | flags: bit 0 wide fresh, bit 1 tele fresh (timestamp changed since the previous call) |
| 16 | wide_ts, ns, `CLOCK_BOOTTIME` |
| 24 | tele_ts, ns, `CLOCK_BOOTTIME` |
| 32 | process_ts, ns, `CLOCK_BOOTTIME`, when the pair was composed |
| 40–58 | u16 values: wide_w, wide_h, tele_w, tele_h, wide_x, wide_y, tele_x, tele_y (crop origins in each camera's frame), half_w, half_h |
| 60 | FNV-1a 32 of bytes 0–59 |

### Device results (2026-11-30, phone facing the A4 ChArUco target at about 0.5 m, indoor light)

The test shim and interposer were bind-mounted for the runs, and afterwards the original persisted shim was mounted again. Targets were declared in `stereo_check.py` (`EXPECT`) before the runs: scale 1.84–1.94, ≥ 20 fps, |offset| ≤ 1 ms, both halves textured and different.

| Run | Frames | Failed requests | Scale (NCC) | tele − wide offset |
|---|---|---|---|---|
| 3 s, first version (newest pair, window timestamp as shutter) | 46 | 14 | 1.88 (0.97) | +4.1 to +4.3 ms in the first 3 frames |
| 4 s, FIFO pairs, fixed 30 fps | 101 (25.3 fps) | 16 | (not dumped) | −0.6 ms falling to −0.05 ms |
| 5 s, pairs matched by timestamp | 134 (26.8 fps) | 13 (all in the first 0.3 s) | 1.88 (0.97) | +7.9 ms, falling ~2.5 ms/s, locked at −40 µs after 3.0 s |
| **8 s, `stereo_trial.py run`** (`results/sm-n950f/stereo_20261130_134714.json`) | **224 (28.0 fps)** | 12 (first 0.3 s) | **1.88 (0.97)** | −2.2 ms, then **within 1 ms after 1.0 s, max 70 µs** over the 9 later samples |

- The halves are real and distinct: wide and tele luma std are 66.8 and 55.6, and the mean absolute difference between halves is 73.
- The strict target "all pairs within 1 ms" fails, because of the start-up transient. In steady state it is met with a large margin. The checker exits 1 for that reason, and the results file records the full offset series and the settle time.
- With the first version, 14 of 60 requests failed. The fused output trails Process by up to ~8 frames (the window timestamp was 267 ms behind the newest pair), so taking the newest pair and dropping the rest left later frames with nothing. Matching by timestamp fixed this.
- After the runs, in default mode with the stereo-capable shim and again with the original shim restored, cameras 0 and 2 delivered 90 and 86 frames in 3 s (WORKS). No restart beyond the provider restart was needed, and no wedge was seen.

### Back-to-back sessions without a provider restart (2026-11-30)

Before this fix, stereo worked only in the first session after `setprop ctl.restart vendor.camera-provider-2-5; setprop ctl.restart cameraserver`. After any session in which the bridge had restarted HAL1 preview (a client's `abortCaptures`, `flush` or reconfigure: the HoloScan scan does this), every later open logged `zoom=301 -22` and delivered no frames. `stereo_trial.py run` restarts the provider before every run, which hid this. Cause: Samsung's HAL keeps one dual-parameter object for the whole provider process, and a `startPreview` at the stored zoom 301 sets its fallback flag. While that flag is set the delayed-zoom arm is refused. RE: `docs/re/note8-arcsoft-dcvoz.md`, "Stereo after the first session".

The bridge now clears that state with the HAL's own exported setters, before the zoom arm at open and around every `start_preview` (`bridge_dual_state.c`; logic and RE'd constants in `core/exynos_dual`, with host tests and a negative control). It logs `stereo: dual state ...` whenever it changes something. On another `libexynoscamera.so` build the bridge logs `build not the RE'd one`, leaves the HAL alone and behaves as before.

Test hook: `setprop debug.instruments.stereo.keep_restart_zoom 1` (not persisted) skips the guard on restarts, so a session leaves the flag set the way the stock HAL does. The next open then shows the recovery.

Device check (SM-N950F, 1440x1080, one provider restart to load the shim, then no restarts; provider PID 11653 throughout):

| Session | Client | Preview starts | Zoom arm | Frames copied |
|---|---|---|---|---|
| before fix: scan 1, scan 2 | HoloScan scan, 3 s | 2, 2 | 0, **−22** | 174, **0** |
| p1 (hook on) | HoloScan scan | 2 | 0 | 239; leaves fallback set |
| q1 | HoloScan scan | 2 | 0 | 172; HAL logs `fallback(1->0)` at open |
| q2 | HoloScan scan | 2 | 0 | 172 |
| v1, v2, v3 | probe app, 3 s | 1 each | 0 | 75, 76, 76 |
| w1 | HoloScan scan | 2 | 0 | 173 |

An earlier run (g1–g3: three HoloScan scans after one restart, hook off) gave 173 frames each. In q2 both freshness flags were set on every logged pair, and tele − wide went from −2.1 ms to about −50 µs by frame 60, as in the first trial.

### Limits

- The offset is sampled every 30th frame plus the dumped frame, not every frame. The header carries it for every frame.
- A second `configure_streams` in one stereo session fails once the delayed zoom has landed. `hal1_set` resends the current parameters, which include `zoom=301`, and with no arm pending the HAL rejects them with -22. Seen with the probe app's follow-up 320x240 configuration: `configure 320x240 ... -22`, with the HAL logging `checkZoomLevel ... Invalid value (Min: 0, Max: 100, Value: 301)`. Not fixed here. The first configuration of each session, the one HoloScan uses, is unaffected.
- Only one stream size (1440x1080) and one scene were tested. Samsung's lux and distance fallback did not drop the tele in this scene; the interposer's freshness flags would show it if it did.
- The stereo shim is not the persisted one on the phone. To use stereo mode, mount `build/android-native/armeabi-v7a/camera.instruments_shim.so` (`note8_telephoto.py install`), run `stereo_trial.py install`, and set `bridge_mode=stereo` and `plugin_dir=/data/local/tmp/instruments/stereolib`.

## Thresholds

As in `device-probe.md`: a trial WORKS at >= 10 frames per stream in 2 s.
