"""Tests for stereo_check.py (frame and timing checks) and the pure parts of stereo_trial.py."""
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stereo_check as sc  # noqa: E402
import stereo_trial as st  # noqa: E402

W, H = 1440, 1080


def header_bytes(**kw) -> bytes:
    v = {"seq": 7, "flags": 3, "wide_ts": 1_000_000, "tele_ts": 1_000_050, "process_ts": 1_060_000}
    v.update(kw)
    u16 = (1440, 1080, 1440, 1080, 360, 0, 360, 0, 720, 1080)
    body = struct.pack("<IIIIqqq10H", sc.MAGIC, sc.VERSION, v["seq"], v["flags"], v["wide_ts"], v["tele_ts"],
                       v["process_ts"], *u16)
    return body + struct.pack("<I", sc.fnv1a(body))


def texture(h: int, w: int, seed: int = 1) -> np.ndarray:
    import cv2
    rng = np.random.default_rng(seed)
    t = cv2.GaussianBlur(rng.uniform(0, 255, (h, w)).astype(np.float32), (0, 0), 3)
    return cv2.normalize(t, None, 0, 255, cv2.NORM_MINMAX).astype(np.uint8)


def stereo_frame(scale: float | None) -> bytes:
    """wide | tele NV21; tele is the wide half's centre magnified `scale` times (None: a copy)."""
    import cv2
    wide = texture(H, W // 2)
    tele = wide.copy()
    if scale:
        ch, cw = round(H / scale), round(W / 2 / scale)
        y0, x0 = (H - ch) // 2, (W // 2 - cw) // 2
        tele = cv2.resize(wide[y0:y0 + ch, x0:x0 + cw], (W // 2, H), interpolation=cv2.INTER_LINEAR)
    y = np.hstack([wide, tele])
    y[0, :64] = np.frombuffer(header_bytes(), np.uint8)
    return y.tobytes() + bytes([128]) * (W * H // 2)


class Header(unittest.TestCase):
    def test_round_trip(self):
        h = sc.decode_header(header_bytes(seq=9))
        self.assertEqual((h["seq"], h["flags"], h["half_w"], h["tele_x"]), (9, 3, 720, 360))

    def test_any_flipped_bit_or_wrong_magic_is_rejected(self):
        b = bytearray(header_bytes())
        b[20] ^= 1
        self.assertIsNone(sc.decode_header(bytes(b)))
        self.assertIsNone(sc.decode_header(b"\0" * 64))
        self.assertIsNone(sc.decode_header(header_bytes()[:40]))


class Offsets(unittest.TestCase):
    def test_settling_is_found_and_measured_after_the_last_excursion(self):
        pairs = [(i * 33_000_000, i * 33_000_000 + d) for i, d in enumerate([7_800_000, 2_000, -40_000, 1_500_000, 60_000, -50_000])]
        s = sc.offset_summary(pairs, 1000)
        self.assertEqual(s["series_us"], [7800, 2, -40, 1500, 60, -50])
        self.assertEqual(s["settled_after_ms"], 132.0)  # from the sample after the 1500 us one
        self.assertEqual((s["max_abs_after_settle_us"], s["samples_after_settle"]), (60, 2))

    def test_never_settling_reports_none(self):
        s = sc.offset_summary([(0, 5_000_000), (33, 4_000_000)], 1000)
        self.assertIsNone(s["settled_after_ms"])

    def test_log_lines_from_bridge_and_interposer_are_merged_once(self):
        log = ("stereo frame 0: seq 1 flags 3 wide_ts 100 tele_ts 4100 (d 4 us)\n"
               "Process 9: wide_ts 100 tele_ts 4100 (d 4 us)\nProcess 10: wide_ts 200 tele_ts 150 (d 0 us)\n")
        self.assertEqual(sc.pairs_from_log(log), [(100, 4100), (200, 150)])


class Frame(unittest.TestCase):
    def test_telephoto_half_measures_its_scale_and_passes_the_image_checks(self):
        m = sc.check(stereo_frame(1.88), W, H, None, None)
        self.assertAlmostEqual(m["scale"], 1.88, delta=0.03)
        c = m["checks"]
        self.assertTrue(c["header_valid"] and c["halves_real"] and c["halves_distinct"] and c["scale_in_range"])
        self.assertFalse(c["fps_ok"])  # no report: a missing measurement fails
        self.assertTrue(c["offset_within_1ms"])  # the header's own pair (50 ns apart) is a sample

    def test_offset_beyond_1ms_fails(self):
        log = "stereo frame 0: seq 1 flags 3 wide_ts 1000000 tele_ts 5300000\n"
        self.assertFalse(sc.check(stereo_frame(1.88), W, H, log, None)["checks"]["offset_within_1ms"])

    def test_negative_control_copied_halves_fail(self):
        c = sc.check(stereo_frame(None), W, H, None, None)["checks"]
        self.assertFalse(c["halves_distinct"])
        self.assertFalse(c["scale_in_range"])

    def test_report_fps_and_offset(self):
        report = {"stream_trials": [{"open_id": "2", "frames": [224], "duration_ms": 8000}]}
        log = "stereo frame 0: seq 1 flags 3 wide_ts 1000000 tele_ts 1000500\n"
        m = sc.check(stereo_frame(1.88), W, H, log, report)
        self.assertEqual(m["fps"], 28.0)
        self.assertTrue(m["checks"]["fps_ok"] and m["checks"]["offset_within_1ms"])


class Cli(unittest.TestCase):
    def test_exit_codes(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "f.nv21"
            p.write_bytes(stereo_frame(1.88))
            self.assertEqual(sc.main([str(p), "--size", "1441x1080"]), 2)
            self.assertEqual(sc.main([str(Path(d) / "missing"), "--size", "1440x1080"]), 3)
            self.assertEqual(sc.main([str(p), "--size", "1440x1080", "--dry-run"]), 0)
            out = Path(d) / "r.json"
            self.assertEqual(sc.main([str(p), "--size", "1440x1080", "--out", str(out)]), 1)  # no fps
            self.assertIn("checks", json.loads(out.read_text()))


class TrialPlans(unittest.TestCase):
    def test_install_writes_nothing_under_system_and_renames_the_original(self):
        steps = [s[1] for s in st.install_plan()]
        self.assertTrue(all("/system" not in s and "remount" not in s for s in steps))
        self.assertIn(f"cp {st.STOCK_DIR}/libdualcam_optical_zoom.so {st.STEREO_DIR}/libdualcam_optical_zoom_arc.so", steps)

    def test_setprop_quotes_empty_values_and_restarts_cameras_last(self):
        steps = [s[1] for s in st.setprop_plan({"bridge_mode": ""})]
        self.assertEqual(steps[0], "setprop persist.instruments.camera.bridge_mode ''")
        self.assertEqual(steps[-1], "setprop ctl.restart cameraserver")

    def test_trial_summary_keeps_no_device_fields(self):
        report = {"device": {"model": "SM-N950F"}, "stream_trials": [
            {"open_id": "0", "frames": [1]}, {"open_id": "2", "frames": [224], "verdict": "WORKS", "serial": "x"}]}
        s = st.trial_summary(report)
        self.assertEqual((s["frames"], s["verdict"]), ([224], "WORKS"))
        self.assertNotIn("serial", s)

    def test_bridge_log_keeps_only_instruments_tags(self):
        log = "a InstrumentsDcvoz: x\nb SurfaceFlinger: y\nc InstrumentsCameraBridge: z\n"
        self.assertEqual(st.bridge_log(log).count("\n"), 1)


if __name__ == "__main__":
    unittest.main()
