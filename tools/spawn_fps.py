#!/usr/bin/env python3
"""Automated spawn frame-rate test for Gangstar Rio on a PS Vita.

Needs a build with GANGSTAR_RELEASE_PERF_LOG=ON (one RIO_PERF_RELEASE line per
5 s in ux0:data/gangstarrio/port.log) and VitaCompanion (FTP 1337, commands
1338). One run:
  1. optionally uploads an eboot.bin and/or perf.cfg (verified by read-back);
  2. quits the game, launches it, taps through the title screen and Continue;
  3. waits for the world to load, lets it settle, then measures a fixed number
     of 5 s windows without touching the controls (the player stands at the
     save's spawn point);
  4. quits the game and prints one JSON line with the result, also appended
     to work/hardware/spawn_fps.jsonl.
"""
import argparse
import ftplib
import hashlib
import io
import json
import re
import socket
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TITLE = "G4HM00001"
EBOOT = "/ux0:/app/" + TITLE + "/eboot.bin"
DATA = "/ux0:/data/gangstarrio/"
LOAD_US = 3_000_000   # a 5 s window with a frame this long is a startup loading screen


def command(host, text, port=1338):
    with socket.create_connection((host, port), timeout=10) as sock:
        sock.settimeout(8)
        sock.sendall((text + "\n").encode())
        data = b""
        while b"\n" not in data:
            part = sock.recv(4096)
            if not part:
                break
            data += part
        return data.decode(errors="replace").strip()


def ftp_open(host):
    ftp = ftplib.FTP()
    ftp.connect(host, 1337, timeout=60)
    ftp.login()
    return ftp


def ftp_get(host, remote):
    for attempt in range(3):
        try:
            with ftp_open(host) as ftp:
                out = io.BytesIO()
                ftp.retrbinary("RETR " + remote, out.write, blocksize=65536)
                return out.getvalue()
        except ftplib.error_perm:
            return b""
        except (OSError, EOFError, ftplib.Error):
            time.sleep(2 + attempt * 3)
    return b""


def ftp_put_verified(host, remote, data):
    with ftp_open(host) as ftp:
        ftp.storbinary("STOR " + remote, io.BytesIO(data), blocksize=65536)
    back = ftp_get(host, remote)
    if hashlib.md5(back).digest() != hashlib.md5(data).digest():
        raise RuntimeError("read-back mismatch for " + remote)


def ftp_delete(host, remote):
    try:
        with ftp_open(host) as ftp:
            ftp.delete(remote)
    except ftplib.error_perm:
        pass


def tap(host, x, y):
    command(host, f"press front-touch 0 {x * 2} {y * 2}")
    time.sleep(0.15)
    command(host, "release front-touch 0")


def windows(log):
    rows = []
    for line in log.decode(errors="replace").splitlines():
        if "RIO_PERF_RELEASE" in line:
            rows.append({k: float(v) for k, v in re.findall(r"(\w+)=([0-9.]+)", line)})
    return rows


def quit_game(host):
    command(host, "quit " + TITLE)
    time.sleep(4)


def gameplay_windows(rows, mark, settle, measure):
    """Select complete gameplay windows after warmup, regardless of FPS."""
    if rows and "gameplay_frames" not in rows[-1]:
        raise ValueError("build lacks gameplay_frames; rebuild with the current release performance logger")
    first = next((i for i, row in enumerate(rows) if i >= mark and row.get("gameplay_frames", 0) > 0), None)
    if first is None:
        return False, None
    start = first + 1 + settle
    if len(rows) < start + measure:
        return True, None
    selected = rows[start:start + measure]
    if any(row.get("gameplay_frames", 0) != row["frames"] for row in selected):
        raise ValueError("measurement interrupted: a menu or transition occurred during gameplay")
    return True, selected


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("host", nargs="?", default="192.168.3.79")
    p.add_argument("--eboot", type=Path, help="eboot.bin to install first")
    p.add_argument("--cfg", type=Path, help="perf.cfg to install first")
    p.add_argument("--no-cfg", action="store_true", help="remove perf.cfg first (stock settings)")
    p.add_argument("--measure", type=int, default=3, help="5 s windows to measure (default 3 = 15 s)")
    p.add_argument("--settle", type=int, default=3, help="windows skipped after loading")
    p.add_argument("--label", default="", help="free text stored with the result")
    p.add_argument("--keep-running", action="store_true", help="leave the game running afterwards")
    p.add_argument("--attach", action="store_true", help="measure new windows in the running game without restarting")
    a = p.parse_args()
    if a.measure < 1 or a.settle < 0:
        p.error("--measure must be positive and --settle nonnegative")
    evidence = ROOT / "work/hardware" / time.strftime("spawn-%Y%m%d-%H%M%S")
    evidence.mkdir(parents=True, exist_ok=False)

    if command(a.host, "version").startswith("Error"):
        raise SystemExit("VitaCompanion not answering")
    command(a.host, "nosleep on")
    if a.attach and (a.eboot or a.cfg or a.no_cfg):
        raise SystemExit("--attach cannot install an executable or configuration")
    if not a.attach:
        quit_game(a.host)
    if a.eboot:
        ftp_put_verified(a.host, EBOOT, a.eboot.read_bytes())
        print("installed", a.eboot, flush=True)
    if a.no_cfg:
        ftp_delete(a.host, DATA + "perf.cfg")
    elif a.cfg:
        ftp_put_verified(a.host, DATA + "perf.cfg", a.cfg.read_bytes())

    executable = a.eboot.read_bytes() if a.eboot else ftp_get(a.host, EBOOT)
    if not executable:
        raise SystemExit("could not record the installed executable")
    effective_cfg = ftp_get(a.host, DATA + "perf.cfg")
    (evidence / "perf.cfg").write_bytes(effective_cfg)
    provenance = {"eboot_sha256": hashlib.sha256(executable).hexdigest(),
                  "cfg_sha256": hashlib.sha256(effective_cfg).hexdigest(),
                  "label": a.label, "measure": a.measure, "settle": a.settle}
    (evidence / "provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")

    if not a.attach:
        reply = command(a.host, "launch " + TITLE)
        if reply != "Launched.":
            raise SystemExit("launch failed: " + reply)
    started = time.monotonic()
    # Title screen ("Touch the screen to continue") appears ~30-40 s after launch.
    # Its 5 s windows run near 60 fps after the startup loading windows.
    stage = "loading" if a.attach else "title"
    continue_taps = 0
    continue_at = 0.0
    mark = len(windows(ftp_get(a.host, DATA + "port.log"))) if a.attach else 0
    result = None
    seen_gameplay = False
    log_bytes, log_grew = 0, started
    while time.monotonic() - started < 420:
        time.sleep(3 if stage == "title" else 5)
        log = ftp_get(a.host, DATA + "port.log")
        rows = windows(log)
        # The log gains lines every 5 s of play; loading frames last up to ~10 s.
        if len(log) != log_bytes:
            log_bytes, log_grew = len(log), time.monotonic()
        elif rows and time.monotonic() - log_grew > 30:
            print("FROZEN: the log has not grown for 30 s", flush=True)
            break
        (evidence / "port.log").write_bytes(log)
        loads = [i for i, r in enumerate(rows) if r.get("worst_us", 0) >= LOAD_US]
        if stage == "title":
            # The title screen follows the startup loading windows; once a steady
            # window comes after them, tap it, give the main menu 10 s, press Continue.
            # (A steady 60 fps window also shows up before the title's own ~8 s load,
            # around 20 s in; the title itself is up after ~40 s.)
            if (time.monotonic() - started > 40 and loads and len(rows) > loads[-1] + 1
                    and rows[-1].get("fps", 0) > 20):
                tap(a.host, 480, 300)
                time.sleep(10)
                # The menu tends to ignore the first touch after it appears: tap twice.
                tap(a.host, 90, 485)
                time.sleep(2)
                tap(a.host, 90, 485)
                stage, mark, continue_taps, continue_at = "loading", len(rows), 1, time.monotonic()
                print(f"Continue pressed at {time.monotonic() - started:.0f}s", flush=True)
        elif stage == "loading":
            # The main menu also preloads world textures and renders a 3D scene.
            # Require the engine's GS3DStuff state, independently of frame rate.
            try:
                world, g = gameplay_windows(rows, mark, a.settle, a.measure)
            except ValueError as error:
                raise SystemExit(str(error)) from error
            seen_gameplay = seen_gameplay or world
            if not world and seen_gameplay:
                raise SystemExit("gameplay log disappeared; stopped without sending more menu input")
            if not world and not a.attach and time.monotonic() - continue_at > 10:
                if continue_taps >= 4:
                    break
                tap(a.host, 90, 485)   # Continue missed: press it again
                continue_taps += 1; continue_at = time.monotonic()
                print(f"Continue pressed again at {time.monotonic() - started:.0f}s", flush=True)
            if g:
                frames = sum(r["frames"] for r in g)
                span = sum(r["frames"] * r["frame_us"] for r in g) / 1e6
                result = {
                    "time": time.strftime("%Y-%m-%d %H:%M:%S"), "label": a.label,
                    "eboot": hashlib.md5(executable).hexdigest()[:8],
                    **provenance,
                    "cfg": a.cfg.name if a.cfg and not a.no_cfg else ("none" if a.no_cfg else "unchanged"),
                    "seconds": round(span), "fps": round(frames / span, 1),
                    "min_window_fps": min(r["fps"] for r in g), "max_window_fps": max(r["fps"] for r in g),
                    "frame_ms": round(span * 1000 / frames, 2),
                    "over50_per_1k": round(1000 * sum(r["over50ms"] for r in g) / frames, 1),
                    "worst_ms": round(max(r["worst_us"] for r in g) / 1000),
                    "evidence": str(evidence.relative_to(ROOT)),
                }
                if "swap_us" in g[0]:   # time blocked in vglSwapBuffers (GPU/vblank wait)
                    result["swap_ms"] = round(sum(r["swap_us"] * r["frames"] for r in g) / frames / 1000, 2)
                    result["cpu_ms"] = round(result["frame_ms"] - result["swap_ms"], 2)
                for key in ("heap_used_k", "vram_free_k", "vglram_free_k"):
                    if key in g[0]:
                        result[key.replace("_k", "_min_mib" if "free" in key else "_max_mib")] = round(
                            (min if "free" in key else max)(r[key] for r in g) / 1024, 1)
                print(f"measured from {time.monotonic() - started:.0f}s", flush=True)
                (evidence / "windows.json").write_text(json.dumps(g, indent=2) + "\n")
                break
    if not a.keep_running:
        quit_game(a.host)
    if not result:
        raise SystemExit("no measurement (did not reach the world)")
    line = json.dumps(result)
    (evidence / "result.json").write_text(line + "\n")
    print(line)
    out = ROOT / "work/hardware/spawn_fps.jsonl"
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("a") as f:
        f.write(line + "\n")


if __name__ == "__main__":
    main()
