#!/usr/bin/env python3
"""Shrink old probe runs in private/attempts/ without losing anything (DEVLOG "Compacting attempts").

DEVLOG cites these runs as evidence, so nothing is deleted; only re-encoded, losslessly:
  - PPM frames (P5/P6, 8-bit) -> PNG with the same name (ffmpeg; every pixel is checked after),
  - binary dumps (.bin .raw .rgb .gs, 1 MB or more) -> .zst next to them (zstd -t checks them),
  - snapshot folders of generated C++ (more than 1000 .cpp files) -> <folder>.tar.zst.
Runs changed in the last --keep-days days are left alone. Before reading a compressed dump with a
tool (gsdump_parse.py, vu_sim.py...), `zstd -dk FILE.zst`; a snapshot: `tar --zstd -xf X.tar.zst`.

    tools/compact-attempts.py [--dry-run] [--keep-days 7] [-j 8] [RUN ...]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tarfile
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent / "private" / "attempts"
DUMPS = {".bin", ".raw", ".rgb", ".gs"}
MIN_DUMP = 1 << 20


def read_ppm(path):
    data = path.read_bytes()
    fields, pos = [], 2
    if data[:2] not in (b"P5", b"P6"):
        return None
    while len(fields) < 3:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            pos = data.index(b"\n", pos) + 1
            continue
        start = pos
        while not data[pos:pos + 1].isspace():
            pos += 1
        fields.append(int(data[start:pos]))
    pos += 1
    width, height, maxval = fields
    channels = 3 if data[:2] == b"P6" else 1
    pixels = data[pos:pos + width * height * channels]
    if maxval != 255 or len(pixels) != width * height * channels:
        return None
    return width, height, channels, pixels


def png_matches(png, channels, pixels):
    # Decode a PNG and compare every pixel: the check that nothing was lost.
    decode = subprocess.run(["ffmpeg", "-v", "error", "-i", str(png), "-f", "rawvideo", "-pix_fmt",
                             "rgb24" if channels == 3 else "gray", "-"], capture_output=True)
    return decode.returncode == 0 and decode.stdout == pixels


def compact_ppm(path, dry):
    image = read_ppm(path)
    if image is None:
        return 0, f"skipped (not 8-bit P5/P6): {path}"
    width, height, channels, pixels = image
    stat = path.stat()
    target = path.with_suffix(".png")
    if target.exists():
        # (a PNG of the same picture, e.g. from an interrupted run: only the PPM goes)
        if png_matches(target, channels, pixels):
            if not dry:
                path.unlink()
            return stat.st_size, None
        target = path.with_name(path.name + ".png")
    if dry:
        return stat.st_size * 3 // 4, None  # (estimate)
    partial = target.with_name(target.stem + ".compacting.png")
    encode = subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", str(path), "-pred", "mixed",
                             "-compression_level", "9", str(partial)])
    if encode.returncode != 0 or not png_matches(partial, channels, pixels):
        partial.unlink(missing_ok=True)
        return 0, f"FAILED (PNG differs): {path}"
    os.utime(partial, (stat.st_atime, stat.st_mtime))
    os.replace(partial, target)
    path.unlink()
    return stat.st_size - target.stat().st_size, None


def compact_dump(path, dry):
    size = path.stat().st_size
    if dry:
        return size // 2, None  # (estimate)
    target = path.with_name(path.name + ".zst")
    result = subprocess.run(["zstd", "-q", "-10", "-T1", "--keep", "-f", str(path), "-o", str(target)])
    if result.returncode != 0 or subprocess.run(["zstd", "-q", "-t", str(target)]).returncode != 0:
        target.unlink(missing_ok=True)
        return 0, f"FAILED (zstd): {path}"
    os.utime(target, (path.stat().st_atime, path.stat().st_mtime))
    path.unlink()
    return size - target.stat().st_size, None


def compact_tree(path, dry):
    size = sum(f.stat().st_size for f in path.rglob("*") if f.is_file())
    if dry:
        return size * 4 // 5, None  # (estimate)
    target = path.with_name(path.name + ".tar.zst")
    tar_path = path.with_name(path.name + ".tar")
    with tarfile.open(tar_path, "w") as archive:
        archive.add(path, arcname=path.name)
    names = set(tarfile.open(tar_path).getnames())
    expected = {path.name} | {f"{path.name}/{p.relative_to(path).as_posix()}" for p in path.rglob("*")}
    if names != expected or subprocess.run(["zstd", "-q", "-10", "-T1", "--rm", "-f", str(tar_path),
                                            "-o", str(target)]).returncode != 0 \
            or subprocess.run(["zstd", "-q", "-t", str(target)]).returncode != 0:
        tar_path.unlink(missing_ok=True)
        target.unlink(missing_ok=True)
        return 0, f"FAILED (archive): {path}"
    # (the archive keeps the snapshot's date: a fresh one would make the run look recent)
    newest = max((f.stat().st_mtime for f in path.rglob("*")), default=path.stat().st_mtime)
    os.utime(target, (newest, newest))
    shutil.rmtree(path)
    return size - target.stat().st_size, None


def work_items(run):
    trees = [Path(top) for top, _, files in os.walk(run)
             if sum(name.endswith(".cpp") for name in files) > 1000]
    # (only the outermost snapshot folder)
    trees = [d for d in trees if not any(t in d.parents for t in trees)]
    items = [("tree", d) for d in trees]
    for f in run.rglob("*"):
        if not f.is_file() or any(t in f.parents for t in trees):
            continue
        if f.suffix == ".ppm":
            items.append(("ppm", f))
        elif f.suffix in DUMPS and f.stat().st_size >= MIN_DUMP:
            items.append(("dump", f))
    return items


def run_item(item, dry):
    kind, path = item
    try:
        return {"ppm": compact_ppm, "dump": compact_dump, "tree": compact_tree}[kind](path, dry)
    except Exception as error:  # (one bad file must not stop the rest)
        return 0, f"FAILED ({error}): {path}"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("runs", nargs="*", help="run folders (default: every run in private/attempts)")
    parser.add_argument("--dry-run", action="store_true", help="only report what would be saved")
    parser.add_argument("--keep-days", type=float, default=7, help="leave runs changed in the last N days")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    args = parser.parse_args()
    if not shutil.which("zstd") or not shutil.which("ffmpeg"):
        sys.exit("zstd and ffmpeg are required (apt install zstd ffmpeg)")
    runs = [Path(r).resolve() for r in args.runs] or sorted(p for p in ROOT.iterdir() if p.is_dir())
    cutoff = time.time() - args.keep_days * 86400
    items = []
    for run in runs:
        newest = max((f.stat().st_mtime for f in run.rglob("*")), default=run.stat().st_mtime)
        if newest < cutoff:
            items += work_items(run)
    print(f"{len(items)} file(s) or folder(s) to compact in {len(runs)} run(s)"
          f"{' (dry run)' if args.dry_run else ''}", flush=True)
    saved, failures, done = 0, 0, 0
    with ProcessPoolExecutor(args.jobs) as pool:
        for gain, message in pool.map(run_item, items, [args.dry_run] * len(items), chunksize=4):
            saved += gain
            done += 1
            if message:
                print(message, flush=True)
                failures += message.startswith("FAILED")
            if done % 2000 == 0:
                print(f"  {done}/{len(items)}, {saved / 1e9:.1f} GB saved", flush=True)
    print(f"{'About ' if args.dry_run else ''}{saved / 1e9:.1f} GB saved, {failures} failure(s)")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
