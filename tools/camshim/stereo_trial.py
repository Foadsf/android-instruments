#!/usr/bin/env python3
"""Device trial of camera 2's stereo mode (wide | tele side by side) on the Note8.

    install  push the interposer (build/android-native/armeabi-v7a/libdualcam_optical_zoom.so) into
             STEREO_DIR, next to copies of the stock fusion libraries already in STOCK_DIR on the
             phone (the original ArcSoft library becomes libdualcam_optical_zoom_arc.so)
    run      switch the bridge to stereo mode, run the probe app's camera 2 trial, pull the bridge
             log and one dumped frame, check them (stereo_check.py), write
             results/<device>/stereo_<stamp>.json, then restore the previous bridge properties

The camera shim with stereo support must already be bind-mounted (note8_telephoto.py install).
Needs adb as root. The dumped frame and log stay in --work (outside the repo by default: they show
the room); the results file holds numbers only, no device identifiers.

Exit codes: 0 every target met; 1 a target missed (results still written); 2 usage error;
3 could not run (no phone, not root, probe failed).
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import note8_telephoto as n8  # noqa: E402
import stereo_check as sc  # noqa: E402

REPO = n8.REPO
INTERPOSER = REPO / "build" / "android-native" / "armeabi-v7a" / "libdualcam_optical_zoom.so"
STOCK_DIR = f"{n8.REMOTE_DIR}/stocklib"
STEREO_DIR = f"{n8.REMOTE_DIR}/stereolib"
DUMP = f"{n8.REMOTE_DIR}/dump/stereo.nv21"
PROP = "persist.instruments.camera."
STEREO_PROPS = {"bridge_mode": "stereo", "plugin_dir": STEREO_DIR, "bridge_dump": DUMP, "bridge_dump_at": "45"}
LOG_TAGS = ("InstrumentsCameraBridge", "InstrumentsDcvoz")


def install_plan() -> list[list[str]]:
    """adb steps after the interposer is pushed to STEREO_DIR. Pure: unit-tested."""
    cp = [f"cp {STOCK_DIR}/{lib} {STEREO_DIR}/{lib}" for lib in
          ("libdualpreview_interface.so", "libdualcapture_interface.so")]
    return [["shell", f"mkdir -p {STEREO_DIR} {n8.REMOTE_DIR}/dump"],
            ["shell", f"cp {STOCK_DIR}/libdualcam_optical_zoom.so {STEREO_DIR}/libdualcam_optical_zoom_arc.so"],
            *(["shell", c] for c in cp),
            ["shell", f"chmod 644 {STEREO_DIR}/*"],
            ["shell", f"chcon {n8.LABEL} {STEREO_DIR}/*"]]


def setprop_plan(values: dict[str, str]) -> list[list[str]]:
    """setprop steps for the bridge properties, then a camera restart. Pure: unit-tested."""
    return [["shell", f"setprop {PROP}{k} '{v}'"] for k, v in values.items()] + n8.restart_plan()


def bridge_log(logcat: str) -> str:
    return "\n".join(line for line in logcat.splitlines() if any(t in line for t in LOG_TAGS))


def trial_summary(report: dict) -> dict:
    """The camera 2 trial of a probe report, without device identifiers."""
    for t in report.get("stream_trials", []):
        if t.get("open_id") == "2":
            keep = ("label", "kind", "configured", "frames", "duration_ms", "capture_failures", "verdict", "error")
            return {k: t.get(k) for k in keep}
    return {}


def install(adb: n8.Adb, interposer: Path) -> int:
    if not interposer.is_file() and not adb.dry_run:
        print(f"{interposer} missing: run android/camshim/build.ps1", file=sys.stderr)
        return 2
    adb.run(["shell", f"mkdir -p {STEREO_DIR}"])
    adb.run(["push", str(interposer), f"{STEREO_DIR}/libdualcam_optical_zoom.so"])
    for step in install_plan():
        adb.run(step)
    print(f"interposer installed in {STEREO_DIR}")
    return 0


def run_probe(args: argparse.Namespace, work: Path) -> Path | None:
    cmd = [sys.executable, str(REPO / "tools" / "probe" / "run_probe.py"), "--no-install", "--trials", "2",
           "--stream-ms", str(args.stream_ms), "--results", str(work / "probe"), "--timeout", "120"]
    if args.serial:
        cmd += ["--serial", args.serial]
    if args.verbose or args.dry_run:
        print("+ " + " ".join(cmd), file=sys.stderr)
    if args.dry_run:
        return None
    subprocess.run(cmd, check=False, capture_output=not args.verbose, timeout=300)
    reports = sorted((work / "probe").rglob("probe_*.json"), key=lambda p: p.stat().st_mtime)
    return reports[-1] if reports else None


def run(adb: n8.Adb, args: argparse.Namespace) -> int:
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    before = {k: adb.run(["shell", f"getprop {PROP}{k}"]).strip() for k in STEREO_PROPS}
    try:
        adb.run(["shell", f"rm -f {DUMP}"])
        for step in setprop_plan(STEREO_PROPS):
            adb.run(step)
        adb.run(["logcat", "-c"], check=False)
        time.sleep(0 if adb.dry_run else 4)  # provider restart
        report_path = run_probe(args, work)
        log = bridge_log(adb.run(["logcat", "-d"], check=False))
        adb.run(["pull", DUMP, str(work / "stereo.nv21")], check=False)
    finally:
        for step in setprop_plan(before):
            adb.run(step)
    if adb.dry_run:
        return 0
    (work / "bridge_log.txt").write_text(log, encoding="utf-8")
    frame = (work / "stereo.nv21").read_bytes() if (work / "stereo.nv21").is_file() else b""
    if not report_path or len(frame) < args.width * args.height * 3 // 2:
        print(f"probe report or dumped frame missing (see {work})", file=sys.stderr)
        return 3
    report = json.loads(report_path.read_text(encoding="utf-8"))
    m = sc.check(frame, args.width, args.height, log, report)
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%d_%H%M%S")
    model = (report.get("device", {}).get("model") or "unknown").lower()
    out = args.results / model / f"stereo_{stamp}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    result = {"schema": "instruments.stereo_trial/1", "created_utc": stamp, "expect": sc.EXPECT,
              "trial": trial_summary(report), "probe_report": report_path.name, **m}
    out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(m["checks"], indent=2))
    print(f"wrote {out}")
    return 0 if all(m["checks"].values()) else 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("action", choices=["install", "run"])
    ap.add_argument("--serial")
    ap.add_argument("--interposer", type=Path, default=INTERPOSER)
    ap.add_argument("--stream-ms", type=int, default=8000, help="trial length (probe app: 500..60000)")
    ap.add_argument("--size", default="1440x1080", help="the probe app's camera 2 stream size")
    ap.add_argument("--work", type=Path, default=REPO / "build" / "stereo_trial", help="frame and log go here")
    ap.add_argument("--results", type=Path, default=REPO / "results")
    ap.add_argument("-v", "--verbose", action="store_true", help="echo adb commands and the probe's output")
    ap.add_argument("--dry-run", action="store_true", help="print the commands without running them")
    try:
        args = ap.parse_args(argv)
        args.width, args.height = sc.parse_size(args.size)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    except SystemExit as e:
        return 2 if e.code else 0
    if not 500 <= args.stream_ms <= 60000:
        print("--stream-ms must be within 500..60000", file=sys.stderr)
        return 2
    adb = n8.Adb(args.serial, args.verbose, args.dry_run)
    try:
        if not n8.require_root(adb):
            print("adb is not root: enable rooted debugging and run `adb root`", file=sys.stderr)
            return 3
        return install(adb, args.interposer) if args.action == "install" else run(adb, args)
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as e:
        print(f"failed: {e}", file=sys.stderr)
        return 3


if __name__ == "__main__":
    sys.exit(main())
