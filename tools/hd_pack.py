"""Install the PCSX2 HD texture pack for Suikoden V (US) where the game reads it.

usage: hd_pack.py install SOURCE [--dest DIR] [--sha256 HEX]
       hd_pack.py status [--dest DIR]

SOURCE is the pack archive (.7z or .zip) already on this PC, a direct download URL, a MediaFire
file page (the real link is read from the page), or "default" for the source listed in
hd-pack.json. The archive's SLUS-21291/replacements/ folder is unpacked into DEST (default
%LOCALAPPDATA%\\Falena-Reborn\\textures\\SLUS-21291\\replacements), replacing an older pack as its
author advises. Nothing is re-hosted by this project: the pack comes from its author's own link
(DEVLOG "HD texture pack install").

Progress lines start with "[n/total]" (read by the setup window).
"""
from __future__ import annotations

import argparse
import hashlib
import html
import json
import os
import re
import shutil
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "hd-pack.json"
PREFIX = "SLUS-21291/replacements/"
USER_AGENT = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) FalenaRebornSetup"

try:
    # Verify HTTPS through the system (Windows: CryptoAPI). Python only reads the roots already in
    # the Windows store; a fresh Windows fetches missing roots on first use, so MediaFire failed
    # with CERTIFICATE_VERIFY_FAILED on a clean PC (DEVLOG "Clean-PC install test").
    import truststore
    truststore.inject_into_ssl()
except ImportError:
    pass


def default_dest() -> Path:
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        raise SystemExit("LOCALAPPDATA is not set; give --dest")
    return Path(local) / "Falena-Reborn" / "textures" / "SLUS-21291" / "replacements"


def manifest() -> dict:
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def progress(done: int, total: int, what: str, state: dict) -> None:
    # One line per percent (the setup window's log stays short).
    percent = done * 100 // total if total > 0 else -1
    if percent != state.get("percent"):
        state["percent"] = percent
        shown = f"{done / 1e6:.0f} of {total / 1e6:.0f} MB" if total > 0 else f"{done / 1e6:.0f} MB"
        print(f"[{done // 1024}/{max(total, 1) // 1024}] {what} {shown}", flush=True)


def resolve(url: str) -> str:
    """A MediaFire file page holds the real download link in its download button."""
    if "mediafire.com/file" not in url and "mediafire.com/?" not in url:
        return url
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=60) as response:
        page = response.read().decode("utf-8", "replace")
    m = re.search(r'href="(https?://download[^"]+mediafire\.com/[^"]+)"', page)
    if not m:
        raise SystemExit("The MediaFire page has no download link (the file may have been removed).")
    return html.unescape(m.group(1))


def download(url: str, target: Path) -> None:
    request = urllib.request.Request(resolve(url), headers={"User-Agent": USER_AGENT})
    state: dict = {}
    with urllib.request.urlopen(request, timeout=60) as response, open(target, "wb") as out:
        if "text/html" in (response.headers.get("Content-Type") or ""):
            raise SystemExit(f"{url} returned a web page, not the pack archive.")
        total = int(response.headers.get("Content-Length") or 0)
        done = 0
        while chunk := response.read(1 << 20):
            out.write(chunk)
            done += len(chunk)
            progress(done, total, "Downloading the HD texture pack:", state)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def members(names: list[str]) -> list[str]:
    """The archive's files under SLUS-21291/replacements/ (at its top or one folder down)."""
    picked = [n for n in names if n.replace("\\", "/").split(PREFIX, 1)[0].count("/") <= 1
              and PREFIX in n.replace("\\", "/") and not n.endswith("/")]
    if not picked:
        raise SystemExit("The archive has no SLUS-21291/replacements folder: is it the Suikoden V (US) pack?")
    return picked


def unpack(archive: Path, work: Path) -> Path:
    """Unpacks the replacements folder into work and returns it."""
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            wanted = members(z.namelist())
            for i, name in enumerate(wanted, 1):
                z.extract(name, work)
                if i % 100 == 0 or i == len(wanted):
                    print(f"[{i}/{len(wanted)}] Unpacking the HD texture pack: {i} of {len(wanted)} files", flush=True)
    else:
        import py7zr  # requirements.txt; LZMA2 7z archives (the pack's format)

        with py7zr.SevenZipFile(archive) as z:
            wanted = members(z.getnames())
            print(f"[0/{len(wanted)}] Unpacking the HD texture pack: {len(wanted)} files", flush=True)
            z.extract(path=work, targets=wanted)
            print(f"[{len(wanted)}/{len(wanted)}] Unpacking the HD texture pack: done", flush=True)
    found = [p for p in work.rglob("replacements") if p.is_dir() and p.parent.name == "SLUS-21291"]
    if not found:
        raise SystemExit("Unpacking produced no SLUS-21291/replacements folder.")
    return found[0]


def install(source: str, dest: Path, expected: str | None) -> None:
    info = None
    if source == "default":
        info = manifest()
        if not info.get("url"):
            raise SystemExit("No download source is set for the HD texture pack yet (hd-pack.json).")
        source, expected = info["url"], expected or info.get("sha256")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix=".hd-pack-") as tmp:
        work = Path(tmp)
        if re.match(r"https?://", source):
            archive = work / "pack.download"
            download(source, archive)
        else:
            archive = Path(source)
            if not archive.is_file():
                raise SystemExit(f"{archive} does not exist.")
        if expected:
            print("Checking the archive...", flush=True)
            if sha256(archive).lower() != expected.lower():
                raise SystemExit("The downloaded archive is not the expected pack (checksum differs). Try again later.")
        unpacked = unpack(archive, work / "unpacked")
        # Replace the old pack in one step (the pack's author: delete the old folder when updating).
        old = dest.with_name(dest.name + ".old")
        if old.exists():
            shutil.rmtree(old)
        if dest.exists():
            dest.rename(old)
        shutil.move(str(unpacked), str(dest))
        if old.exists():
            shutil.rmtree(old, ignore_errors=True)
    if info:
        (dest.parent / "pack.json").write_text(json.dumps({"version": info.get("version"), "source": info.get("url")}), encoding="utf-8")
    count = sum(1 for p in dest.rglob("*") if p.is_file())
    print(f"HD texture pack installed: {count} files in {dest}", flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    inst = sub.add_parser("install")
    inst.add_argument("source")
    inst.add_argument("--dest", type=Path)
    inst.add_argument("--sha256")
    stat = sub.add_parser("status")
    stat.add_argument("--dest", type=Path)
    args = parser.parse_args()
    dest = args.dest or default_dest()
    if args.command == "install":
        install(args.source, dest, args.sha256)
    else:
        count = sum(1 for p in dest.rglob("*") if p.is_file()) if dest.is_dir() else 0
        print(f"{count} files in {dest}")
        sys.exit(0 if count else 1)


if __name__ == "__main__":
    main()
