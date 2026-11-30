#!/usr/bin/env python3
"""Checks a stereo-mode frame from camera 2 (wide | tele side by side, NV21) against declared targets.

    stereo_check.py FRAME.nv21 --size 1440x1080 [--log logcat.txt] [--probe report.json] [--out r.json]

FRAME is the bridge's dump (persist.instruments.camera.bridge_dump): the framework buffer after the
copy. Decodes the 64-byte pair header in luma row 0 (layout: docs/units/camera-bridge.md, "Stereo
mode"), checks that both halves hold distinct real images, measures the tele/wide scale by NCC
(tools/microscope/ncc_scale.py), and, given the logcat and the probe report, the delivered frame rate
and the wide-to-tele sensor timestamp offset. Targets are fixed in EXPECT before any run.

Exit codes: 0 all targets met; 1 a target missed (JSON still written); 2 usage error; 3 unreadable input.
"""
from __future__ import annotations

import argparse
import json
import re
import statistics
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "microscope"))

MAGIC, VERSION, HEADER_BYTES = 0x52545349, 1, 64
HEADER_FMT = "<IIIIqqq10HI"
HEADER_U16 = ("wide_w", "wide_h", "tele_w", "tele_h", "wide_x", "wide_y", "tele_x", "tele_y", "half_w", "half_h")
# Declared before the device run (brief for this unit, 2026-11-30).
EXPECT = {
    "scale": (1.84, 1.94),  # tele vs wide on these streams: 1.867-1.92 measured on 2026-11-14
    "min_fps": 20.0,
    "max_offset_us": 1000,  # |tele_ts - wide_ts|; above it the measured offset is reported
    "min_half_std": 4.0,  # a half with less luma spread is blank
    "min_half_diff": 8.0,  # mean |wide - tele| luma below this means the halves are copies
}
FRAME_RE = re.compile(r"stereo frame (\d+): seq (\d+) flags (\d+) wide_ts (-?\d+) tele_ts (-?\d+)")
PROCESS_RE = re.compile(r"Process (\d+): wide_ts (-?\d+) tele_ts (-?\d+)")


def fnv1a(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def decode_header(row0: bytes) -> dict | None:
    """The pair header from the first 64 bytes of luma row 0, or None if absent or corrupt."""
    if len(row0) < HEADER_BYTES:
        return None
    v = struct.unpack(HEADER_FMT, row0[:HEADER_BYTES])
    if v[0] != MAGIC or v[1] != VERSION or v[-1] != fnv1a(row0[:60]):
        return None
    out = {"version": v[1], "seq": v[2], "flags": v[3], "wide_ts": v[4], "tele_ts": v[5], "process_ts": v[6]}
    out.update(zip(HEADER_U16, v[7:17]))
    return out


def halves(y, w: int):
    """Wide (left) and tele (right) luma halves, without row 0 (it carries the header)."""
    return y[1:, : w // 2], y[1:, w // 2:]


def image_stats(wide, tele) -> dict:
    import numpy as np
    a, b = wide.astype(np.float32), tele.astype(np.float32)
    return {"wide_mean": round(float(a.mean()), 2), "wide_std": round(float(a.std()), 2),
            "tele_mean": round(float(b.mean()), 2), "tele_std": round(float(b.std()), 2),
            "mean_abs_diff": round(float(np.abs(a - b).mean()), 2)}


def ncc_scale(wide, tele, factor: float = 0.5) -> tuple[float, float]:
    import cv2
    import numpy as np
    from ncc_scale import best_scale
    shrink = [cv2.resize(x.astype(np.float32), None, fx=factor, fy=factor, interpolation=cv2.INTER_AREA)
              for x in (wide, tele)]
    return best_scale(shrink[0], shrink[1])


def pairs_from_log(text: str) -> list[tuple[int, int]]:
    """(wide_ts, tele_ts) of every pair the bridge or the interposer logged with both sensors."""
    out = set()
    for rx in (FRAME_RE, PROCESS_RE):
        for m in rx.finditer(text):
            wide, tele = int(m.group(m.lastindex - 1)), int(m.group(m.lastindex))
            if wide > 0 and tele > 0:
                out.add((wide, tele))
    return sorted(out)


def offset_summary(pairs: list[tuple[int, int]], limit_us: int) -> dict:
    """tele - wide offsets in time order, and when they settle within limit_us for good."""
    pairs = sorted(pairs)
    d = [round((t - w) / 1000) for w, t in pairs]
    lock = next((i for i in range(len(d)) if all(abs(x) <= limit_us for x in d[i:])), None)
    out = {"n": len(d), "series_us": d, "min": min(d), "max": max(d), "median": statistics.median(d),
           "settled_after_ms": None, "max_abs_after_settle_us": None, "samples_after_settle": 0}
    if lock is not None:
        out["settled_after_ms"] = round((pairs[lock][0] - pairs[0][0]) / 1e6, 1)
        out["max_abs_after_settle_us"] = max(abs(x) for x in d[lock:])
        out["samples_after_settle"] = len(d) - lock
    return out


def fps_from_report(report: dict) -> float | None:
    """Frames per second of the first camera-2 stream trial in a probe report."""
    for t in report.get("stream_trials", []):
        frames, ms = t.get("frames"), t.get("stream_ms") or t.get("duration_ms")
        if frames and ms and "2" in [str(c) for c in t.get("cameras", ["2"])]:
            return round(sum(frames) / len(frames) * 1000 / ms, 2) if isinstance(frames, list) else round(frames * 1000 / ms, 2)
    return None


def evaluate(m: dict) -> dict:
    """Pass/fail per target; a target whose measurement is missing fails."""
    lo, hi = EXPECT["scale"]
    off = m.get("offset") or {}
    return {
        "header_valid": m.get("header") is not None,
        "halves_real": min(m["stats"]["wide_std"], m["stats"]["tele_std"]) >= EXPECT["min_half_std"],
        "halves_distinct": m["stats"]["mean_abs_diff"] >= EXPECT["min_half_diff"],
        "scale_in_range": m.get("scale") is not None and lo <= m["scale"] <= hi,
        "fps_ok": m.get("fps") is not None and m["fps"] >= EXPECT["min_fps"],
        "offset_within_1ms": bool(off) and max(abs(off["min"]), abs(off["max"])) <= EXPECT["max_offset_us"],
    }


def check(frame: bytes, w: int, h: int, log: str | None, report: dict | None) -> dict:
    import numpy as np
    y = np.frombuffer(frame, np.uint8, w * h).reshape(h, w)
    wide, tele = halves(y, w)
    m: dict = {"size": [w, h], "header": decode_header(frame[:HEADER_BYTES]), "stats": image_stats(wide, tele)}
    m["scale"], m["scale_ncc"] = ncc_scale(wide, tele)
    pairs = pairs_from_log(log) if log else []
    if m["header"] and m["header"]["wide_ts"] and m["header"]["tele_ts"]:
        pairs = sorted(set(pairs) | {(m["header"]["wide_ts"], m["header"]["tele_ts"])})
    m["offset"] = offset_summary(pairs, EXPECT["max_offset_us"]) if pairs else None
    m["fps"] = fps_from_report(report) if report else None
    m["checks"] = evaluate(m)
    return m


def parse_size(s: str) -> tuple[int, int]:
    w, h = (int(x) for x in s.lower().split("x"))
    if w < 64 or w % 4 or h < 2 or h % 2:
        raise ValueError(f"bad size {s}: width a multiple of 4 and >= 64, height even")
    return w, h


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("frame", type=Path)
    ap.add_argument("--size", required=True, help="WxH of the stereo stream, e.g. 1440x1080")
    ap.add_argument("--log", type=Path, help="logcat text of the run")
    ap.add_argument("--probe", type=Path, help="probe report JSON of the run")
    ap.add_argument("--out", type=Path, help="write the result JSON here")
    ap.add_argument("-v", "--verbose", action="store_true", help="print the full result")
    ap.add_argument("--dry-run", action="store_true", help="validate arguments and inputs, measure nothing")
    try:
        args = ap.parse_args(argv)
        w, h = parse_size(args.size)
    except (SystemExit, ValueError) as e:
        if isinstance(e, ValueError):
            print(e, file=sys.stderr)
        return 2 if not isinstance(e, SystemExit) or e.code else 0
    try:
        frame = args.frame.read_bytes()
        log = args.log.read_text(encoding="utf-8", errors="replace") if args.log else None
        report = json.loads(args.probe.read_text(encoding="utf-8")) if args.probe else None
    except (OSError, ValueError) as e:
        print(f"cannot read input: {e}", file=sys.stderr)
        return 3
    if len(frame) < w * h * 3 // 2:
        print(f"{args.frame}: {len(frame)} bytes < {w * h * 3 // 2} for {w}x{h} NV21", file=sys.stderr)
        return 3
    if args.dry_run:
        print(f"would check {args.frame} as {w}x{h}" + (f", write {args.out}" if args.out else ""))
        return 0
    result = {"schema": "instruments.stereo_check/1", "expect": EXPECT, **check(frame, w, h, log, report)}
    if args.out:
        args.out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result if args.verbose else result["checks"], indent=2))
    return 0 if all(result["checks"].values()) else 1


if __name__ == "__main__":
    sys.exit(main())
