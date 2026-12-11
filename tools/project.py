"""Local-only disc preparation and PS2Recomp bring-up commands."""

import sys

# check-disc is read-only, including when Python imports the local helpers for the first time.
if __name__ == "__main__" and sys.argv[1:2] == ["check-disc"]:
    sys.dont_write_bytecode = True

import argparse
import csv
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
import tomllib
import zipfile
from functools import cached_property
from pathlib import Path

import pycdlib

if __package__:
    from .disc_addresses import DiscAddresses
    from .discs import Disc, EU, US, check_image, read_manifest, verified_boot, verify_elf
else:
    from disc_addresses import DiscAddresses
    from discs import Disc, EU, US, check_image, read_manifest, verified_boot, verify_elf

ROOT = Path(__file__).resolve().parents[1]
PRIVATE = ROOT / "private"
UPSTREAM = ROOT / "external" / "PS2Recomp"


def prepared_disc() -> tuple[Disc, dict]:
    return read_manifest(PRIVATE / "game/disc-manifest.json")


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def disc_relative(iso_path: str) -> Path:
    parts = iso_path.removeprefix("/").split("/")
    clean = []
    for part in parts:
        name = re.sub(r";[0-9]+$", "", part)
        if (
            not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]*", name)
            or name.endswith(".")
            or name.split(".")[0].upper()
            in {"CON", "PRN", "AUX", "NUL", *(f"COM{i}" for i in range(10)),
                *(f"LPT{i}" for i in range(10))}
        ):
            raise ValueError(f"Unsupported or unsafe disc path: {iso_path!r}")
        clean.append(name)
    return Path(*clean)


def elf_info(data: bytes) -> dict:
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("Expected an ELF32 little-endian executable")
    fields = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
    kind, machine, version, entry, phoff, shoff, flags, ehsize, phsize, phnum, shsize, shnum, _ = fields
    if (kind, machine, version, ehsize) != (2, 8, 1, 52):
        raise ValueError("Expected a MIPS executable with a valid ELF32 header")
    if not phnum or phsize != 32 or phoff + phsize * phnum > len(data):
        raise ValueError("Invalid ELF program header table")
    if shnum and (shsize != 40 or shoff + shsize * shnum > len(data)):
        raise ValueError("Invalid ELF section header table")
    segments = []
    for index in range(phnum):
        ptype, offset, address, _, size, memsize, pflags, _ = struct.unpack_from(
            "<IIIIIIII", data, phoff + index * phsize
        )
        if ptype == 1:
            if size > memsize or offset + size > len(data):
                raise ValueError("Invalid ELF load segment")
            segments.append(dict(address=address, offset=offset, size=size,
                                 memory_size=memsize, flags=pflags))
    if not any(s["flags"] & 1 and s["address"] <= entry < s["address"] + s["size"]
               for s in segments):
        raise ValueError("ELF entry point is outside file-backed executable segments")
    symbols = any(
        struct.unpack_from("<I", data, shoff + index * shsize + 4)[0] == 2
        for index in range(shnum)
    )
    return dict(entry=f"0x{entry:08X}", flags=f"0x{flags:08X}",
                has_symbol_table=symbols, load_segments=segments)


def unpack_zip(source: Path) -> Path:
    with zipfile.ZipFile(source) as archive:
        images = [item for item in archive.infolist()
                  if not item.is_dir() and item.filename.lower().endswith(".iso")]
        if len(images) != 1:
            raise ValueError("Archive must contain exactly one ISO")
        item = images[0]
        dest = PRIVATE / "disc" / "game.iso"
        if dest.exists():
            raise FileExistsError(f"{dest} exists; pass that ISO directly to prepare")
        dest.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as output:
            temporary = Path(output.name)
            try:
                with archive.open(item) as stream:
                    shutil.copyfileobj(stream, output, 1024 * 1024)
            except (OSError, zipfile.BadZipFile, RuntimeError):
                output.close()
                temporary.unlink()
                raise
        temporary.replace(dest)
        return dest


def prepare(source: Path) -> None:
    destination = PRIVATE / "game"
    if destination.exists():
        raise FileExistsError(f"{destination} already exists; preparation will not overwrite it")
    source = source.resolve(strict=True)
    if source.suffix.lower() == ".zip":
        source = unpack_zip(source)
    image = pycdlib.PyCdlib()
    image.open(str(source))
    try:
        disc, elf, digest = verified_boot(image)
        info = elf_info(elf)
        PRIVATE.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="prepare-", dir=PRIVATE) as staging:
            staged = Path(staging) / "game"
            staged.mkdir()
            files = []
            seen = set()
            for directory, _, names in image.walk(iso_path="/"):
                for name in sorted(names):
                    iso_path = directory.rstrip("/") + "/" + name
                    relative = disc_relative(iso_path)
                    key = relative.as_posix().casefold()
                    if key in seen:
                        raise ValueError(f"Disc paths collide on Windows: {iso_path}")
                    seen.add(key)
                    output = staged / relative
                    output.parent.mkdir(parents=True, exist_ok=True)
                    print(f"Extracting {relative}", flush=True)
                    image.get_file_from_iso(str(output), iso_path=iso_path)
                    record = image.get_record(iso_path=iso_path)
                    files.append(dict(path=relative.as_posix(), size=output.stat().st_size,
                                      lba=record.extent_location(), sha256=sha256(output)))
            manifest = dict(
                serial=disc.serial, boot=disc.boot, elf_sha256=digest,
                elf=info, iso_sha256=sha256(source), files=files,
            )
            (staged / "disc-manifest.json").write_text(
                json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
            )
            staged.rename(destination)
        print(json.dumps({key: value for key, value in manifest.items() if key != "files"}, indent=2))
    finally:
        image.close()


def cdvdfsv_from_ioprp(image: bytes) -> bytes:
    if len(image) < 32 or len(image) > 16 * 1024 * 1024:
        raise ValueError("Invalid IOP reset image size")
    reset_name, _, reset_size = struct.unpack_from("<10sHI", image, 0)
    romdir_name, _, romdir_size = struct.unpack_from("<10sHI", image, 16)
    if (reset_name != b"RESET\0\0\0\0\0" or reset_size != 0
            or romdir_name != b"ROMDIR\0\0\0\0"
            or romdir_size < 48 or romdir_size % 16 or romdir_size > len(image)):
        raise ValueError("Unsupported or invalid IOP reset image directory")

    offset = 0
    entries = {}
    terminated = False
    for pos in range(0, romdir_size, 16):
        raw_name, _, size = struct.unpack_from("<10sHI", image, pos)
        if raw_name == bytes(10):
            if image[pos:romdir_size] != bytes(romdir_size - pos):
                raise ValueError("Invalid IOP reset directory terminator")
            terminated = True
            break
        try:
            name = raw_name.rstrip(b"\0").decode("ascii")
        except UnicodeDecodeError as error:
            raise ValueError("Invalid IOP reset directory name") from error
        if not re.fullmatch(r"[A-Z0-9_]+", name) or name in entries:
            raise ValueError(f"Invalid or duplicate IOP reset module name: {name!r}")
        if size > len(image) - offset:
            raise ValueError(f"Truncated IOP reset module: {name}")
        entries[name] = image[offset:offset + size]
        offset += (size + 15) & ~15
    if not terminated or "CDVDFSV" not in entries:
        raise ValueError("IOP reset image has no complete CDVDFSV entry")

    module = entries["CDVDFSV"]
    if (len(module) < 52 or module[:7] != b"\x7fELF\x01\x01\x01"
            or struct.unpack_from("<HHI", module, 16) not in
            ((0xFF80, 8, 1), (0xFF81, 8, 1))):
        raise ValueError("CDVDFSV does not have a supported IOP ELF header")
    return module


def extract_iop_cdvdfsv() -> None:
    disc, _ = prepared_disc()
    # Both releases carry this CD service at the same disc path.
    image_path = PRIVATE / "game" / "MODULES" / "IOPRP300.IMG"
    with image_path.open("rb") as stream:
        module = cdvdfsv_from_ioprp(stream.read(16 * 1024 * 1024 + 1))
    destination = PRIVATE / "iop" / "CDVDFSV.IRX"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as stream:
        temporary = Path(stream.name)
    try:
        with temporary.open("wb") as stream:
            stream.write(module)
        os.link(temporary, destination)
    finally:
        temporary.unlink()
    print(f"Extracted {destination} from {disc.serial}; the runtime loads it only in the experimental CD-service mode.")


# Upstream paths compiled into ps2_analyzer/ps2_recomp. ps2xRecomp also includes
# ps2_runtime_calls.h (and ps2_call_list.h) and runtime/ps2_address.h from the runtime.
BUILD_PATHS = ("ps2xAnalyzer/", "ps2xRecomp/", "ps2xRuntime/", "ps2xIOP/")
TRANSLATOR_PATHS = (
    "CMakeLists.txt",
    "ps2xAnalyzer/",
    "ps2xRecomp/",
    "ps2xRuntime/include/ps2_runtime_calls.h",
    "ps2xRuntime/include/ps2_call_list.h",
    "ps2xRuntime/include/runtime/",
)


def dirty_paths(porcelain: str) -> list[str]:
    paths = []
    for line in porcelain.splitlines():
        if len(line) > 3:
            path = line[3:]
            paths.extend(part.strip('"') for part in path.split(" -> "))
    return paths


def translator_dirty_paths(paths: list[str]) -> list[str]:
    return [path for path in paths
            if any(path == prefix or (prefix.endswith("/") and path.startswith(prefix))
                   for prefix in TRANSLATOR_PATHS)]


def verify_upstream(translator_only: bool = False) -> None:
    expected = (ROOT / "ps2recomp-revision.txt").read_text().strip()
    actual = subprocess.check_output(
        ["git", "-C", str(UPSTREAM), "rev-parse", "HEAD"], text=True
    ).strip()
    if actual != expected:
        raise ValueError(f"PS2Recomp revision mismatch: expected {expected}, got {actual}")
    dirty = dirty_paths(subprocess.check_output(
        ["git", "-C", str(UPSTREAM), "status", "--porcelain", "--untracked-files=no"],
        text=True,
    ))
    if translator_only:
        dirty = translator_dirty_paths(dirty)
    # Only what the build uses (the Android/Vita/Studio folders are not built; an IDE may edit them).
    dirty = [path for path in dirty if path == "CMakeLists.txt" or path.startswith(BUILD_PATHS)]
    # Our patch series is the one allowed change, and only when fully applied.
    patched = patched_paths()
    if any(path in patched for path in dirty) and not patches_applied():
        raise ValueError("PS2Recomp files touched by patches/ps2recomp differ from the series (partly applied, or edited further); restore them and run tools/project.py apply-patches")
    dirty = [path for path in dirty if path not in patched]
    if not translator_only and not patches_applied():
        raise ValueError("The PS2Recomp patch series is not applied; run tools/project.py apply-patches")
    if dirty:
        raise ValueError("Tracked PS2Recomp source has local changes outside patches/ps2recomp; "
                         "review before building: " + ", ".join(dirty))


DECLARATION = re.compile(
    r"void code_[0-9A-F]{8}_0x[0-9a-f]+\(uint8_t\* rdram, R5900Context\* ctx, PS2Runtime \*runtime\);")


def declarations_only_added(old: str, new: str) -> bool:
    """True when new differs from old only by added function declarations."""
    old_lines, new_lines = old.splitlines(), new.splitlines()
    position = 0
    for line in new_lines:
        if position < len(old_lines) and line == old_lines[position]:
            position += 1
        elif not DECLARATION.fullmatch(line):
            return False
    return position == len(old_lines)


def sync_generated(staging: Path, output: Path) -> dict[str, int]:
    """Replace only changed files so unchanged sources keep their timestamps.

    A header that only gains function declarations keeps its old timestamp:
    existing objects cannot reference the new symbols, so rebuilding every
    includer would not change them. Changed and new sources still see it.
    """
    counts = {"added": 0, "changed": 0, "removed": 0, "unchanged": 0,
              "additive_headers": 0}
    if any(path.is_dir() for path in staging.iterdir()):
        raise RuntimeError(f"Unexpected subdirectory in {staging}; refusing a partial sync")
    staged = {path.name for path in staging.iterdir() if path.is_file()}
    for name in sorted(staged):
        source, destination = staging / name, output / name
        if destination.is_file() and destination.read_bytes() == source.read_bytes():
            counts["unchanged"] += 1
            continue
        keep_time = None
        if destination.is_file() and name.endswith(".h") and declarations_only_added(
                destination.read_text(encoding="utf-8"), source.read_text(encoding="utf-8")):
            previous = destination.stat()
            keep_time = (previous.st_atime_ns, previous.st_mtime_ns)
            counts["additive_headers"] += 1
        counts["changed" if destination.exists() else "added"] += 1
        os.replace(source, destination)
        if keep_time:
            os.utime(destination, ns=keep_time)
    for path in output.iterdir():
        if path.is_file() and path.name not in staged:
            path.unlink()
            counts["removed"] += 1
    shutil.rmtree(staging)
    return counts


# Our PS2Recomp changes outside the build-time text patches (tools/cmake/*.cmake): a patch series
# applied in name order on top of ps2recomp-revision.txt (DEVLOG "PS2Recomp patch series").
PATCHES = ROOT / "patches" / "ps2recomp"


def patch_files() -> list[Path]:
    return sorted(PATCHES.glob("*.patch"))


def patched_paths() -> set[str]:
    paths = set()
    for patch in patch_files():
        for line in patch.read_text(encoding="utf-8").splitlines():
            if line.startswith("diff --git a/"):
                paths.add(line.split(" b/", 1)[1])
    return paths


def patches_applied() -> bool:
    """True when the patched files are exactly the pinned revision plus the series: their pristine
    versions are patched in a temporary folder and compared byte for byte with the checkout, so an
    extra edit in a patched file is caught too (a reverse-apply check alone accepts it)."""
    revision = (ROOT / "ps2recomp-revision.txt").read_text().strip()
    with tempfile.TemporaryDirectory(prefix="ps2recomp-patched-") as tmp:
        work = Path(tmp)
        for path in patched_paths():
            shown = subprocess.run(["git", "-C", str(UPSTREAM), "show", f"{revision}:{path}"], capture_output=True)
            if shown.returncode == 0:  # (a file the series creates has no pristine version)
                (work / path).parent.mkdir(parents=True, exist_ok=True)
                (work / path).write_bytes(shown.stdout)
        # Like tools/build-windows.ps1: apply LF copies of the series (a core.autocrlf=true checkout
        # has CRLF ones, which do not apply to the LF pristine files), keep git from reading the
        # temp folder as part of an enclosing repository, and compare ignoring CR.
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(work.parent))
        for patch in patch_files():
            lf = work / f".patch-{patch.name}"
            lf.write_bytes(patch.read_bytes().replace(b"\r", b""))
            if subprocess.run(["git", "apply", "--whitespace=nowarn", str(lf)], cwd=work, env=env,
                              capture_output=True).returncode != 0:
                return False
            lf.unlink()
        return all((UPSTREAM / path).is_file()
                   and (UPSTREAM / path).read_bytes().replace(b"\r", b"") == (work / path).read_bytes().replace(b"\r", b"")
                   for path in patched_paths())


def apply_patches() -> None:
    """Brings a checkout at the pinned revision to the patched state; nothing to do when applied.
    A checkout that has only the earlier patches of the series gets the missing ones (a patch that
    reverse-applies cleanly is already in)."""
    if patches_applied():
        print(f"PS2Recomp patch series already applied ({len(patch_files())} patches)")
        return
    for patch in patch_files():
        git = ["git", "-C", str(UPSTREAM), "apply", "--whitespace=nowarn"]
        if subprocess.run(git + ["--reverse", "--check", str(patch)], capture_output=True).returncode == 0:
            print(f"Already applied {patch.name}")
            continue
        subprocess.run(git + [str(patch)], check=True)
        print(f"Applied {patch.name}")


# The other external sources the game build uses (tools/cmake/parallel-gs.cmake). Without paraLLEl-GS
# the build only warns and leaves the GPU renderer out, so a fresh tree must fetch them.
PARALLEL_GS = ("https://github.com/Arntzen-Software/parallel-gs", "cc6184af7e0c03da603045ca371ffa5dae9b0655")
XXHASH = ("https://raw.githubusercontent.com/Cyan4973/xxHash/v0.8.2", {
    "xxhash.h": "be275e9db21a503c37f24683cdb4908f2370a3e35ab96e02c4ea73dc8e399c43",
    "LICENSE": "6ffedbc0f7878612d2b23589f1ff2ab15633e1df7963a5d9fc750ec5500c7e7a",
})


def bootstrap_externals() -> None:
    pgs = ROOT / "external" / "parallel-gs"
    url, revision = PARALLEL_GS
    # core.longpaths: Granite's nested submodules hold test files past Windows' 260-character
    # path limit ("Filename too long" in fossilize/cli/SPIRV-Cross on a fresh Windows bootstrap).
    git = ["git", "-c", "core.longpaths=true"]
    if not pgs.exists():
        subprocess.run(git + ["clone", "--no-checkout", url, str(pgs)], check=True)
        subprocess.run(git + ["-C", str(pgs), "checkout", "--detach", revision], check=True)
    # (every time: finishes an interrupted fetch; nothing to do when complete)
    subprocess.run(git + ["-C", str(pgs), "submodule", "update", "--init", "--recursive"], check=True)
    actual = subprocess.check_output(["git", "-C", str(pgs), "rev-parse", "HEAD"], text=True).strip()
    if actual != revision:
        raise ValueError(f"paraLLEl-GS revision mismatch: expected {revision}, got {actual}")
    xxhash = ROOT / "external" / "xxhash"
    base, files = XXHASH
    xxhash.mkdir(parents=True, exist_ok=True)
    import urllib.request
    try:
        import truststore  # system certificate verification (see tools/hd_pack.py)
        truststore.inject_into_ssl()
    except ImportError:
        pass
    for name, digest in files.items():
        target = xxhash / name
        if not target.is_file():
            with urllib.request.urlopen(f"{base}/{name}") as response:
                target.write_bytes(response.read())
        if hashlib.sha256(target.read_bytes()).hexdigest() != digest:
            raise ValueError(f"{target} does not match xxHash v0.8.2")


def bootstrap() -> None:
    bootstrap_externals()
    revision = (ROOT / "ps2recomp-revision.txt").read_text().strip()
    if not UPSTREAM.exists():
        UPSTREAM.parent.mkdir(parents=True, exist_ok=True)
        git = ["git", "-c", "core.longpaths=true"]
        subprocess.run(git + ["clone", "--no-checkout", "https://github.com/ran-j/PS2Recomp.git", str(UPSTREAM)],
                       check=True)
        subprocess.run(git + ["-C", str(UPSTREAM), "checkout", "--detach", revision], check=True)
        subprocess.run(git + ["-C", str(UPSTREAM), "submodule", "update", "--init", "--recursive"], check=True)
        apply_patches()
    else:
        move_upstream(revision)
    verify_upstream()


def move_upstream(revision: str) -> None:
    """An existing checkout at another revision (a folder set up by an earlier version, before
    ps2recomp-revision.txt moved) goes to the pinned one: the files our series touches are restored
    (the old series' edits and new files), then the new revision is checked out and the series
    applied. Other local edits are kept; git stops if the new revision changes them."""
    git = ["git", "-c", "core.longpaths=true", "-C", str(UPSTREAM)]
    actual = subprocess.check_output(git + ["rev-parse", "HEAD"], text=True).strip()
    if actual == revision:
        apply_patches()  # a series that gained a patch since the checkout was set up
        return
    print(f"Moving PS2Recomp from {actual[:7]} to {revision[:7]} (ps2recomp-revision.txt)")
    if subprocess.run(git + ["cat-file", "-e", f"{revision}^{{commit}}"], capture_output=True).returncode != 0:
        subprocess.run(git + ["fetch", "--quiet", "origin"], check=True)
    tracked = set(subprocess.check_output(git + ["ls-files"], text=True).splitlines())
    paths = sorted(patched_paths())
    restore = [path for path in paths if path in tracked]
    if restore:
        subprocess.run(git + ["checkout", "--quiet", "HEAD", "--"] + restore, check=True)
    for path in paths:
        if path not in tracked and (UPSTREAM / path).is_file():
            (UPSTREAM / path).unlink()
    subprocess.run(git + ["checkout", "--quiet", "--detach", revision], check=True)
    subprocess.run(git + ["submodule", "update", "--init", "--recursive"], check=True)
    apply_patches()


def diagnostic_counts(log: Path) -> dict[str, int]:
    counts = {"errors": 0, "warnings": 0}
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if "[error]" in line.lower():
                counts["errors"] += 1
            elif "[warning]" in line.lower():
                counts["warnings"] += 1
    return counts


# libm functions that this game's newlib builds for a soft-float double ABI
# (argument and result as 64-bit doubles in $a0/$v0). The runtime's HLE stubs
# of the same names use the single-precision FPU ABI ($f12 -> $f0), so they
# returned the argument unchanged; fabs() of a negative dot product stayed
# negative and the harbour's character shadows became ellipses
# (private/attempts/shadow-size-watch-283). Translate the guest code instead.
SOFT_FLOAT_DOUBLE_LIBM = frozenset({"atan", "cos", "fabs", "floor", "sin"})
# Game functions whose runtime stub has different semantics: newlib's rand
# (0x105438) is a 64-bit LCG returning 0..0x7FFFFFFF, the stub returns
# std::rand() & 0x7FFF (DEVLOG "rand: wrong range stub"). The newlib heap
# (dlmalloc) places blocks differently from the runtime's first-fit stub, and
# the game reads a table from a freed block (DEVLOG "Lordlake colour wash");
# its own allocator runs instead, with sbrk below the runtime's private heap
# (tools/cmake/ee-guest-heap.cmake).
GUEST_SEMANTICS = frozenset({
    "rand",
    # newlib's float sine/cosine kernels: the stubs' results differ from the
    # game's code; the sphere table at *(gp+0x4354)+0x60 (sin/cos in 0.1 degree
    # steps) came out wrong (Lordlake colour wash; PCSX2 state
    # private/reference/lordlake-pcsx2.p2s).
    "__ieee754_rem_pio2f", "__kernel_sinf", "__kernel_cosf",
    "malloc", "free", "_malloc_r", "_free_r", "_calloc_r", "_realloc_r",
    "malloc_extend_top", "_malloc_trim_r",
    # libsd remote (EE side of SDRDRV): with the SPU2 model (SUIKODEN_SPU2=1) the
    # game's own code sends its commands to the IOP; without it
    # runtime/suikoden5_overrides.cpp puts the HLE stubs back.
    "sceSdRemoteInit", "sceSdTransToIOP", "sceSdRemote",
    # Stubs new in PS2Recomp ccc1655 (its analyzer now matches them): the game's
    # own code stays translated, as tested on the upstream-move branch (disc
    # searches go through our CDVDFSV RPC, pads through our pad path; ROADMAP
    # "New upstream subsystems": keep libpad2 and the rest unused for now).
    "sceCdLayerSearchFile", "sceSifSearchModuleByAddress", "sceVibSetActParam",
    "scePad2Init", "scePad2End", "scePad2CreateSocket", "scePad2DeleteSocket",
    "scePad2Read", "scePad2GetButtonProfile", "scePad2GetState",
})


_SQRT_SITE = re.compile(
    r"(// 0x[0-9a-f]+: 0x(?P<word>[0-9a-f]+)[^\n]*\n(?:(?!    // 0x)[^\n]*\n){0,4}?)"
    r"(?P<lhs>[ \t]*ctx->f\[(?P<fd>\d+)\] = FPU_SQRT_S\(ctx->f\[)(?P<src>\d+)\]\)")


def fix_r5900_sqrt(text: str) -> tuple[str, int]:
    """Point every translated SQRT.S at its ft operand.

    The R5900 encodes SQRT.S as `fd, ft` (fs is zero); PS2Recomp reads fs, so
    43 of the game's 92 square roots used $f0. One of them normalises the
    camera's side frustum planes, which left those planes unnormalised and
    culled large meshes (the harbour foam; private/attempts/foam-frustum-323).
    """
    fixed = 0

    def repl(match: re.Match) -> str:
        nonlocal fixed
        word = int(match.group("word"), 16)
        if (word >> 26) != 0x11 or ((word >> 21) & 31) != 0x10 or (word & 63) != 4:
            raise ValueError(f"FPU_SQRT_S without a SQRT.S word: {match.group(0)!r}")
        ft, fd = (word >> 16) & 31, (word >> 6) & 31
        if int(match.group("fd")) != fd:
            raise ValueError(f"SQRT.S destination mismatch: {match.group(0)!r}")
        if int(match.group("src")) != ft:
            fixed += 1
        return match.group(1) + match.group("lhs") + f"{ft}])"

    out = _SQRT_SITE.sub(repl, text)
    if out.count("FPU_SQRT_S(") != text.count("FPU_SQRT_S("):
        raise ValueError("unexpected FPU_SQRT_S form in generated code")
    return out, fixed


_MOVZN_SITE = re.compile(
    r"(// 0x[0-9a-f]+: 0x[0-9a-f]+\s+mov[zn]\s[^\n]*\n(?:(?!\s*// 0x)[^\n]*\n){0,3}?"
    r"[^\n]*if \(GPR_U64\(ctx, \d+\) [!=]= 0\) )SET_GPR_VEC\(ctx, (\d+), GPR_VEC\(ctx, (\d+)\)\);")


def fix_r5900_movzn(text: str) -> tuple[str, int]:
    """MOVZ/MOVN are 64-bit conditional moves: rd's upper 64 bits stay.

    PS2Recomp copies all 128 bits (SET_GPR_VEC), putting rs's upper half into
    rd (PCSX2 moves UD[0] only). Same fix as transformers-armada-recomp patch
    0048 and ran-j/PS2Recomp PR #135.
    """
    out, n = _MOVZN_SITE.subn(lambda m: m.group(1) + f"SET_GPR_U64(ctx, {m.group(2)}, GPR_U64(ctx, {m.group(3)}));", text)
    return out, n


_SIGN_BRANCH_SITE = re.compile(r"(const bool branch_taken_0x[0-9a-f]+ = \()GPR_S32(\(ctx, \d+\) (?:<|<=|>|>=) 0\);)")


def fix_r5900_sign_branches(text: str) -> tuple[str, int]:
    """BLEZ/BGTZ/BLTZ/BGEZ (and likely/link forms) test bit 63, not bit 31.

    32-bit results are sign-extended, so this only changes genuine 64-bit
    values (PCSX2 tests SD[0]; transformers-armada-recomp patch 0048).
    """
    return _SIGN_BRANCH_SITE.subn(r"\1GPR_S64\2", text)


_PHMADH_SITE = re.compile(
    r"(// 0x[0-9a-f]+: 0x(?P<word>[0-9a-f]+)\s+phmadh\s[^\n]*\n[ \t]*ctx->pc = 0x[0-9a-f]+u;\n)"
    r"[ \t]*\{ __m128i evens = .*?SET_GPR_U64\(ctx, \d+, acc\); \}\n", re.S)


def fix_r5900_phmadh(text: str) -> tuple[str, int]:
    """PHMADH works per lane; PS2Recomp summed all eight products into one value.

    EE: p[i] = rs.h[i] * rt.h[i]; LO.w0 = p1+p0, LO.w1 = p1, HI.w0 = p3+p2,
    HI.w1 = p3, LO.w2 = p5+p4, LO.w3 = p5, HI.w2 = p7+p6, HI.w3 = p7;
    rd = (LO.w0, HI.w0, LO.w2, HI.w2). LO/HI upper halves are lo1/hi1. As in
    PCSX2 and transformers-armada-recomp patch 0080.
    """
    def repl(m: re.Match) -> str:
        word = int(m.group("word"), 16)
        if (word >> 26) != 0x1C or (word & 0x7FF) != 0x449:
            raise ValueError(f"phmadh comment with another word: {word:08x}")
        rs, rt, rd = (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
        body = ("    { alignas(16) int16_t ps2_a[8], ps2_b[8]; "
                f"_mm_store_si128((__m128i *)ps2_a, GPR_VEC(ctx, {rs})); _mm_store_si128((__m128i *)ps2_b, GPR_VEC(ctx, {rt})); "
                "uint32_t ps2_w[8]; for (int ps2_i = 0; ps2_i < 4; ++ps2_i) { "
                "const int32_t ps2_e = (int32_t)ps2_a[2 * ps2_i] * ps2_b[2 * ps2_i], ps2_o = (int32_t)ps2_a[2 * ps2_i + 1] * ps2_b[2 * ps2_i + 1]; "
                "ps2_w[2 * ps2_i] = (uint32_t)ps2_o + (uint32_t)ps2_e; ps2_w[2 * ps2_i + 1] = (uint32_t)ps2_o; } "
                "ctx->lo = (uint64_t)ps2_w[0] | ((uint64_t)ps2_w[1] << 32); ctx->hi = (uint64_t)ps2_w[2] | ((uint64_t)ps2_w[3] << 32); "
                "ctx->lo1 = (uint64_t)ps2_w[4] | ((uint64_t)ps2_w[5] << 32); ctx->hi1 = (uint64_t)ps2_w[6] | ((uint64_t)ps2_w[7] << 32); "
                f"if ({rd} != 0) SET_GPR_VEC(ctx, {rd}, _mm_setr_epi32((int32_t)ps2_w[0], (int32_t)ps2_w[2], (int32_t)ps2_w[4], (int32_t)ps2_w[6])); }}\n")
        return m.group(1) + body
    return _PHMADH_SITE.subn(repl, text)


_INSTRUCTION_COMMENT = re.compile(r"^\s*// 0x([0-9a-f]+): ")
EE_INSTRUCTION_COUNTER = "g_suikodenEeInstructions"


def fix_count_instructions(text: str) -> tuple[str, int]:
    """Count executed guest instructions per basic block for EE timing.

    PS2Recomp charges a flat 32 EE cycles at every backward branch and 8 at every
    call through the dispatcher; straight-line code is free. In the Withered Forest
    the game's task list walk (0x229470) crossed two backward branches per task and
    took about 60% of all charged cycles, so emulated time ran ahead, the game
    missed VBlanks and fell to about 23 frames per second while the host thread was
    idle 40% of the time (DEVLOG "Forest speed: EE cycle charge"). Each basic block
    (function entry, every label, the fall-through after each branch or call
    block) now adds its instruction count to g_suikodenEeInstructions; the
    scheduler's checkpoint charges that count instead of the flat amount
    (tools/cmake/runtime-integration.cmake). One instruction counts as one cycle.
    """
    lines = text.split("\n")
    try:
        body = next(i for i, line in enumerate(lines) if line.startswith("void code_") and line.endswith("{"))
    except StopIteration:
        return text, 0
    first = next((i for i in range(body, len(lines)) if lines[i].startswith("    // 0x")), None)
    if first is None:
        return text, 0
    # (insert_before_index, segment_start, segment_end)
    starts = {first}
    depth = 0
    for i in range(first, len(lines)):
        line = lines[i]
        if line.startswith("label_") and line.endswith(":"):
            starts.add(i + 1)
        elif line == "    {":
            depth += 1
        elif line == "    }" and depth:
            depth -= 1
            starts.add(i + 1)
    ordered = sorted(starts)
    inserts = []
    for k, begin in enumerate(ordered):
        finish = ordered[k + 1] if k + 1 < len(ordered) else len(lines)
        seen = {m.group(1) for line in lines[begin:finish] if (m := _INSTRUCTION_COMMENT.match(line))}
        if seen:
            inserts.append((begin, len(seen)))
    for index, count in reversed(inserts):
        lines.insert(index, f"    {EE_INSTRUCTION_COUNTER} += {count}u;")
    out = "\n".join(lines)
    out = out.replace(lines[body], f"extern uint32_t {EE_INSTRUCTION_COUNTER};\n" + lines[body], 1)
    return out, len(inserts)


class RewriteSites:
    """Bind the DEVLOG's US sites to this preparation's ELF, once per tree."""

    def __init__(self, addresses: DiscAddresses, elf: bytes):
        self.addr = addresses.addr
        self.disc = addresses.disc
        self.elf = elf
        self.segments = elf_info(elf)["load_segments"]

    def word(self, us: int) -> int:
        pc = self.addr(us)
        for seg in self.segments:
            offset = pc - seg["address"]
            if pc % 4 == 0 and seg["flags"] & 1 and 0 <= offset <= seg["size"] - 4:
                return struct.unpack_from("<I", self.elf, seg["offset"] + offset)[0]
        raise ValueError(f"{self.disc.serial}: mapped site {pc:#x} is outside executable ELF bytes")

    def comment(self, us: int) -> str:
        return f"// 0x{self.addr(us):x}: 0x{self.word(us):x}"

    def pc(self, us: int, *, upper: bool = False) -> str:
        return "0x" + format(self.addr(us), "X" if upper else "x") + "u"

    @cached_property
    def walk(self) -> re.Pattern:
        return re.compile(
            rf"({self.comment(0x247664)}  lui         \$v0, 0x3F80\n[ \t]*ctx->pc = {self.pc(0x247664)};\n[ \t]*)"
            r"SET_GPR_S32\(ctx, 2, \(int32_t\)\(\(uint32_t\)16256 << 16\)\);")

    @cached_property
    def fov(self) -> re.Pattern:
        return re.compile(
            rf"({self.comment(0x1B8820)}  swc1        \$f2, 0x68\(\$a0\)\n"
            rf"[ \t]*ctx->pc = {self.pc(0x1B8820)};\n)")

    @cached_property
    def fmv(self) -> re.Pattern:
        return re.compile(
            rf"({self.comment(0x256E08)}  cvt\.s\.w     \$f13, \$f0 \(Delay Slot\)\n[ \t]*\{{[^\n]*\}}\n"
            rf"[ \t]*ctx->in_delay_slot = false;\n)([ \t]*ctx->pc = {self.pc(0x2280C0, upper=True)};\n)")

    @cached_property
    def mirror_quad(self) -> re.Pattern:
        return re.compile(rf"([ \t]*{self.comment(0x265EE8)}  lwc1        \$f0, 0x90\(\$sp\)\n)")

    @cached_property
    def mirror_register(self) -> int:
        # The following SWC1 targets the quad matrix. The EU compiler allocated
        # its base to a different saved register (see the mapped FP window).
        word = self.word(0x265EEC)
        register = (word >> 21) & 31
        if (self.addr(0x265EEC) != self.addr(0x265EE8) + 4
                or word >> 26 != 0x39 or not 16 <= register <= 23):
            raise ValueError(f"{self.disc.serial}: mirror quad matrix store does not follow the rewrite site")
        return register

    @cached_property
    def cri(self) -> re.Pattern:
        return re.compile(
            rf"([ \t]*)ctx->pc = jumpTarget;\n[ \t]*if \(!runtime->dispatchGuestBranch\(rdram, ctx, jumpTarget, "
            rf"{self.pc(0x2C17FC, upper=True)}, {self.pc(0x2C1804, upper=True)}, "
            r'PS2Runtime::GuestBranchKind::IndirectCall, "JALR"\)\) \{\n[ \t]*return;\n[ \t]*\}\n')

    @cached_property
    def fade(self) -> re.Pattern:
        return re.compile(
            rf"({self.comment(0x2388D4)}  sw          \$zero, [^\n]+\n"
            rf"[ \t]*ctx->pc = {self.pc(0x2388D4)};\n"
            r"[ \t]*do \{ uint32_t _value = )static_cast<uint32_t>\(GPR_U32\(ctx, 0\)\);")

    def validate_targets(self) -> None:
        # Also resolve secondary sites that are not rewrite markers. Reading the
        # words verifies that mapped control-flow addresses still denote code.
        for us in (0x2280C0, 0x26515C, 0x2C1804):
            self.word(us)
        self.mirror_register  # validate the adjacent matrix store
        if self.disc.serial != US.serial:
            for us in (0x799348, 0x799358):
                pc = self.addr(us)
                if pc % 4 or not any(s["address"] <= pc <= s["address"] + s["memory_size"] - 4
                                     for s in self.segments):
                    raise ValueError(f"{self.disc.serial}: mapped fade global {pc:#x} is outside ELF memory")


def declare_before_function(text: str, declaration: str) -> str:
    if declaration in text:
        return text
    body = next(line for line in text.split("\n") if line.startswith("void code_") and line.endswith("{"))
    return text.replace(body, declaration + "\n" + body, 1)


def fix_fps60_walk_speed(text: str, sites: RewriteSites) -> tuple[str, int]:
    """Opt-in 60 fps: halve the field walk speed factor (DEVLOG "60 fps").

    0x247664 loads 1.0f as the factor of the player's per-frame field movement
    (after x2 when running). The community PCSX2 60 fps code for SLUS-21291 sets it
    to 0.5f (CodeBreaker 20247664 3C023F00) next to the frame interval 1; the
    recompiled code ignores guest instruction memory, so the constant reads
    g_suikodenFps60 (runtime/suikoden5_overrides.cpp, SUIKODEN_FPS60=1).
    """
    out, n = sites.walk.subn(
        lambda m: m.group(1) + "SET_GPR_S32(ctx, 2, (int32_t)(g_suikodenFps60 ? 0x3F000000u : 0x3F800000u));", text)
    if n:
        out = declare_before_function(out, "extern int g_suikodenFps60;")
    return out, n


_WIDESCREEN_MIRROR_QUAD = (
    "    if (g_suikodenWidescreen) {\n"
    "        for (uint32_t i = 0; i < 3u; ++i) {\n"
    "            const uint32_t addr = ADD32(GPR_U32(ctx, @MATRIX_REGISTER@), 16u + 4u * i);\n"
    "            uint32_t bits = READ32(addr); float f; std::memcpy(&f, &bits, sizeof(f));\n"
    "            f *= 0.75f; std::memcpy(&bits, &f, sizeof(bits)); WRITE32(addr, bits);\n"
    "        }\n"
    "    }\n")


def fix_widescreen(text: str, sites: RewriteSites, site: int) -> tuple[str, int]:
    """Opt-in 16:9 (DEVLOG "Display aspect and widescreen").

    Same changes as the widescreen code of PCSX2's SLUS-21291_BCD0B7CD.pnach
    (author nemesis2000): 0x1B8800 stores the camera's horizontal projection scale
    at +0x68 (a1[0], a half-width extent: 0x70 holds its inverse); the patch
    divides it by 0.75 (div.s $f2,$f2,$f1 with $f1 = 0.75), widening the view. The movie setup calls
    0x2280C0 with the movie size in $f12/$f13; the patch passes 480 x 448 so 4:3
    movies keep their shape on a 16:9 display. Both read g_suikodenWidescreen
    (runtime/suikoden5_overrides.cpp, SUIKODEN_WIDESCREEN=1).

    Floor reflections (DEVLOG "Palace floor reflection: widened twice"): 0x265110 sets
    the mirror camera's extents from the main camera's +0x68, already widened, by
    calling 0x1B8800 from 0x265154; widening them again stretched the mirror image
    against the floor (characters' reflections started well below their feet). That
    call (return address 0x26515C) is left alone. The mirror picture is laid over the
    screen on a 20 x 15.125 quad (made at 0x264F50, f12/f13 for 0x265C70) that 0x265D40
    places each frame so its width fills the view; in 16:9 that 4:3 quad overshot the
    screen's height and showed only rows 0.12-0.88 of the picture, so 0x265D40's quad
    matrix gets its vertical axis (+0x10 of $s5, after normalising) scaled by 3/4 in
    16:9. Done there rather than at creation so save states made before work too.
    Another aspect ratio needs the same factor in both places (camera widening and quad
    height): derive one from the ratio if more than 16:9 is ever offered.
    """
    if site == 0x1B8820:
        return_address = sites.pc(0x26515C, upper=True)
        if "ctx->f[2] /= 0.75f;" in text:
            return text, 0
        out, n = sites.fov.subn(
            lambda m: m[1] + f"    if (g_suikodenWidescreen && GPR_U32(ctx, 31) != {return_address}) ctx->f[2] /= 0.75f;\n", text)
    elif site == 0x256E08:
        if "if (g_suikodenWidescreen) { ctx->f[12] = 480.0f; ctx->f[13] = 448.0f; }" in text:
            return text, 0
        out, n = sites.fmv.subn(
            lambda m: m[1] + "    if (g_suikodenWidescreen) { ctx->f[12] = 480.0f; ctx->f[13] = 448.0f; }\n" + m[2], text)
    elif site == 0x265EE8:
        patch = _WIDESCREEN_MIRROR_QUAD.replace("@MATRIX_REGISTER@", str(sites.mirror_register))
        if patch in text:
            return text, 0
        out, n = sites.mirror_quad.subn(lambda m: patch + m[1], text)
    else:
        raise ValueError(f"Unknown widescreen site {site:#x}")
    if n:
        out = declare_before_function(out, "extern int g_suikodenWidescreen;")
    return out, n


def fix_sj_null_method(text: str, sites: RewriteSites) -> tuple[str, int]:
    """Skip a call through a cleared CRI method (DEVLOG "Boat-transition freeze").

    0x2C1788 walks a list of CRI stream entries and calls method +0x20 of each entry's
    ring-buffer object (0x2C17FC). Once in 18 real-time runs at the Options -> boat
    transition (audio-route1-763) the object had already been destroyed (its method
    table cleared) and the call went to address 0, a missing target that froze the game.
    CRI's lock here is only a counter (no lock function registered at 0x9BD720), so only
    thread order protects the list; on a PS2 this cannot happen. A null target now skips
    the call (the destroyed buffer has nothing left to do) and logs once.
    """
    call = sites.pc(0x2C17FC, upper=True)
    resume = sites.pc(0x2C1804, upper=True)

    def repl(m: re.Match) -> str:
        ind = m.group(1)
        return (f"{ind}if (jumpTarget == 0u) {{\n"
                f"{ind}    static bool logged = false;\n"
                f"{ind}    if (!logged) {{ logged = true; std::fprintf(stderr, \"[SJFIX] null CRI method at {call[:-1]} skipped (a0=%08X)\\n\", GPR_U32(ctx, 4)); }}\n"
                f"{ind}}} else {{\n"
                f"{ind}ctx->pc = jumpTarget;\n"
                f"{ind}if (!runtime->dispatchGuestBranch(rdram, ctx, jumpTarget, {call}, {resume}, "
                f"PS2Runtime::GuestBranchKind::IndirectCall, \"JALR\")) {{\n"
                f"{ind}    return;\n"
                f"{ind}}}\n"
                f"{ind}}}\n")
    out, n = sites.cri.subn(repl, text)
    if n and "#include <cstdio>" not in out:
        out = "#include <cstdio>\n" + out
    return out, n


def fix_fade_restart(text: str, sites: RewriteSites) -> tuple[str, int]:
    """Screen fade-out restarted from a black screen (DEVLOG "Black flashes at scene changes").

    The fade-out setup stores 0 into the fade level at 0x799348 (0 clear, 255 black). When a
    second fade-out is requested while the first has already reached black (pressing X during
    the black screen after a cutscene skips the wait and fades out again), the old scene was
    redrawn at full brightness and faded out over 8 frames: a flash. The level now stays at
    black then (suikodenFadeOutStart, runtime/suikoden5_overrides.cpp; SUIKODEN_FADE_FIX=0 off).
    """
    if sites.disc.serial == US.serial:
        out, n = sites.fade.subn(lambda m: m[1] + "suikodenFadeOutStart(rdram);", text)
        if n:
            out = declare_before_function(out, "uint32_t suikodenFadeOutStart(uint8_t *rdram);")
        return out, n

    # The existing runtime helper reads the US globals. Use the same rule with the
    # mapped EU globals until the helper itself accepts per-disc addresses.
    level = sites.pc(0x799348, upper=True)
    step = sites.pc(0x799358, upper=True)
    out, n = sites.fade.subn(
        lambda m: m[1] + (
            "([&]() -> uint32_t { "
            "static const bool on = [] { const char *v = suikodenSwitch(suikoden_switch::FADE_FIX); "
            "return !(v && v[0] == '0'); }(); "
            f"if (!on || READ32({level}) != 0x437F0000u) return 0u; "
            f"const uint32_t step = READ32({step}); "
            "return (step & 0x80000000u) == 0u && step != 0u ? 0x437F0000u : 0u; })();"), text)
    if n:
        out = '#include "suikoden5_switch.h"\n' + out
    return out, n


GENERATED_FIXES = (
    ("basic blocks counted for EE timing", "    // 0x", fix_count_instructions),
    ("SQRT.S operands (R5900 uses ft)", "FPU_SQRT_S(", fix_r5900_sqrt),
    ("MOVZ/MOVN 128-bit copies (R5900 moves 64 bits)", "SET_GPR_VEC", fix_r5900_movzn),
    ("sign branches on the low word (R5900 tests bit 63)", "branch_taken_", fix_r5900_sign_branches),
    ("PHMADH lane layouts", "phmadh", fix_r5900_phmadh),
    ("opt-in 60 fps walk speed", 0x247664, fix_fps60_walk_speed),
    ("opt-in widescreen field of view and movie size", 0x1B8820, fix_widescreen),
    ("opt-in widescreen movie size", 0x256E08, fix_widescreen),
    ("opt-in widescreen floor-reflection quad", 0x265EE8, fix_widescreen),
    ("null CRI method skipped at 0x2C17FC", 0x2C17FC, fix_sj_null_method),
    ("fade-out from black keeps black (0x2388D4)", 0x2388D4, fix_fade_restart),
)


def generated_fixes_id(disc: Disc = US) -> str:
    """Fingerprint of the rewrites fix_generated_tree applies to translated code, and of the
    address lists and overlay unpacker the code is translated from.

    Recorded with each generated tree ("fixes" in provenance.json); setup.ps1 refreshes
    a tree whose fingerprint differs (`recompile --update`, `recompile-overlay`), so a
    changed or new rewrite reaches folders set up before it without a PS2Recomp move
    (DEVLOG "Generated code follows rewrite changes"). It hashes the source of
    fix_generated_tree, of every fixer and of the functions, patterns and constants
    they use, found through their code objects: no version number to remember. Since
    v0.4.0 it also hashes the address lists and tools/overlays.py: a function range
    added to fix a freeze reaches updated folders too (DEVLOG "Updates missed address-list
    changes"). Since the register-locals pass it also hashes tools/codegen_locals.py, and
    SUIKODEN_CODEGEN=classic (a diagnostic tree without that pass) gives another fingerprint, so
    a classic tree is refreshed once the variable is gone (DEVLOG "Game thread: register locals").
    """
    import inspect
    import types
    module = sys.modules[__name__]
    parts = [inspect.getsource(RewriteSites).replace("\r\n", "\n")]
    seen: set[str] = set()

    def names(code: types.CodeType) -> list[str]:
        found = list(code.co_names)
        for const in code.co_consts:
            if isinstance(const, types.CodeType):
                found += names(const)
        return found

    def visit(name: str) -> None:
        if name in seen or not hasattr(module, name):
            return
        seen.add(name)
        value = getattr(module, name)
        if isinstance(value, types.FunctionType) and value.__module__ == module.__name__:
            parts.append(inspect.getsource(value).replace("\r\n", "\n"))
            for inner in names(value.__code__):
                visit(inner)
        elif isinstance(value, re.Pattern):
            parts.append(f"{name}={value.pattern!r}/{value.flags}")
        elif isinstance(value, (str, int, float, tuple, frozenset)):
            parts.append(f"{name}={stable(value)}")

    def stable(value) -> str:
        # Functions inside a table (GENERATED_FIXES) by name, their source added: a plain
        # repr would carry memory addresses.
        if isinstance(value, types.FunctionType):
            visit(value.__name__)
            return value.__name__
        if isinstance(value, tuple):
            return "(" + ", ".join(stable(v) for v in value) + ")"
        if isinstance(value, frozenset):
            return "{" + ", ".join(sorted(stable(v) for v in value)) + "}"
        return repr(value)

    visit("fix_generated_tree")
    # The recompiler's other inputs shipped with the project: the function ranges (a range added
    # for a freeze changes what is translated) and the overlay unpacker (which code it marks
    # executable). Line ends normalised: a Windows checkout may have CRLF.
    # The register-locals pass (codegen_locals.py) rewrites every function last.
    lists = ROOT / disc.address_lists
    if disc.serial == US.serial:
        eu_lists = ROOT / EU.address_lists
        inputs = [p for p in sorted(lists.rglob("*.csv")) if eu_lists not in p.parents]
    else:
        parts.append(disc.serial)
        inputs = [lists / "instruction-ranges.csv", *sorted((lists / "overlays").glob("*.csv")),
                  lists / "address-map.csv"]
    inputs.extend(ROOT / "tools" / name for name in ("overlays.py", "codegen_locals.py", "discs.py",
                                                     "disc_addresses.py"))
    for path in inputs:
        if path.is_file():
            digest = hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()
            parts.append(f"{path.relative_to(ROOT).as_posix()}:{digest}")
    if not register_locals_enabled():
        parts.append("codegen=classic")
    return hashlib.sha256("\n".join(parts).encode("utf-8")).hexdigest()[:16]


def register_locals_enabled() -> bool:
    """The register-locals pass (tools/codegen_locals.py) is on unless SUIKODEN_CODEGEN=classic
    (diagnostics: the translated code as PS2Recomp writes it, with the rewrites above)."""
    return os.environ.get("SUIKODEN_CODEGEN", "").strip().lower() != "classic"


REGISTER_LOCALS = "functions with guest registers in locals"


def fix_generated_tree(output: Path, sites: RewriteSites | None = None) -> dict[str, int]:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import codegen_locals
    locals_on = register_locals_enabled()
    # Game-specific sites are in the boot ELF, not in overlays. Resolve all
    # markers before editing, so a missing address cannot silently skip a fix.
    fixes = [(name, sites.comment(marker) + " " if isinstance(marker, int) else marker, fixer, marker)
             for name, marker, fixer in GENERATED_FIXES if sites is not None or isinstance(marker, str)]
    if sites is not None:
        sites.validate_targets()
    totals = {name: 0 for name, _, _ in GENERATED_FIXES}
    totals[REGISTER_LOCALS] = 0
    for path in sorted(output.glob("*.cpp")):
        text = path.read_text(encoding="utf-8")
        new = text
        for name, marker, fixer, site in fixes:
            if marker not in new:
                continue
            if fixer is fix_r5900_sqrt and len(_SQRT_SITE.findall(new)) != new.count("FPU_SQRT_S("):
                raise ValueError(f"{path.name}: FPU_SQRT_S uses, pattern matched fewer")
            if fixer is fix_widescreen:
                new, fixed = fixer(new, sites, site)
            elif isinstance(site, int):
                new, fixed = fixer(new, sites)
            else:
                new, fixed = fixer(new)
            totals[name] += fixed
        # Every translated movz/movn, sign branch and phmadh must have been rewritten.
        if (new.count("  movz ") + new.count("  movn ") != len(re.findall(r"if \(GPR_U64\(ctx, \d+\) [!=]= 0\) SET_GPR_U64", new))
                or "__m128i evens = " in new or re.search(r"branch_taken_0x[0-9a-f]+ = \(GPR_S32", new)):
            raise ValueError(f"{path.name}: a movz/movn, sign branch or phmadh site was not rewritten")
        # Last, on the corrected text (DEVLOG "Game thread: register locals"): guest GPRs in C++
        # locals. A file that already includes suikoden5_cg.h has had it.
        if locals_on and '#include "suikoden5_cg.h"' not in new:
            stats = codegen_locals.Stats()
            new = codegen_locals.rewrite_file(new, stats)
            totals[REGISTER_LOCALS] += stats.rewritten
        if new != text:
            path.write_text(new, encoding="utf-8")
    if sites and sites.disc.serial != US.serial:
        for name, _, _, site in fixes:
            if isinstance(site, int) and totals[name] != 1:
                raise ValueError(f"{sites.disc.serial}: expected one {name} rewrite at "
                                 f"{sites.addr(site):#x}, applied {totals[name]}")
    return totals


def matched_runtime_stubs(analyzer_config: dict, function_map: Path) -> list[str]:
    with function_map.open(newline="", encoding="utf-8-sig") as stream:
        mapped_starts = {
            int(row["Start"], 0)
            for row in csv.DictReader(stream)
            if row.get("Start")
        }

    matched = []
    seen = set()
    for selector in analyzer_config.get("general", {}).get("stubs", []):
        match = re.fullmatch(r"[^@\r\n]+@0x([0-9A-Fa-f]{1,8})", selector)
        if not match:
            raise ValueError(f"Unexpected analyzer runtime stub selector: {selector!r}")
        if selector.split("@", 1)[0] in SOFT_FLOAT_DOUBLE_LIBM | GUEST_SEMANTICS:
            continue
        if int(match.group(1), 16) in mapped_starts and selector not in seen:
            matched.append(selector)
            seen.add(selector)
    return matched


def recompile(tools: Path, ghidra_csv: Path | None = None, update: bool = False) -> None:
    verify_upstream(translator_only=True)
    game = PRIVATE / "game"
    disc, manifest = prepared_disc()
    elf = game / disc.boot
    elf_data = elf.read_bytes()
    if verify_elf(disc, elf_data) != manifest["elf_sha256"]:
        raise ValueError("Boot ELF changed since preparation")
    sites = RewriteSites(DiscAddresses(disc, ROOT), elf_data)
    if ghidra_csv is None:
        ghidra_csv = ROOT / disc.address_lists / "instruction-ranges.csv"
    final_output = PRIVATE / "generated"
    output = final_output
    if update:
        if not (final_output / "provenance.json").is_file():
            raise FileNotFoundError(f"--update needs an existing generated tree at {final_output}")
        output = PRIVATE / "generated.staging"
        if output.exists():
            raise FileExistsError(f"{output} exists; remove the stale staging tree first")
    elif final_output.exists():
        raise FileExistsError(f"{final_output} exists; move it aside or use --update")
    config_dir = PRIVATE / "config"
    config_dir.mkdir(parents=True, exist_ok=True)
    logs = PRIVATE / "logs"
    logs.mkdir(parents=True, exist_ok=True)
    suffix = ".exe" if os.name == "nt" else ""
    analyzer = tools.resolve() / "ps2xAnalyzer" / ("ps2_analyzer" + suffix)
    recompiler = tools.resolve() / "ps2xRecomp" / ("ps2_recomp" + suffix)
    raw_config = config_dir / "analyzer.toml"
    with (logs / "analyzer.log").open("w", encoding="utf-8") as log:
        subprocess.run([str(analyzer), str(elf), str(raw_config)],
                       stdout=log, stderr=subprocess.STDOUT, check=True, cwd=ROOT)
    analysis = tomllib.loads(raw_config.read_text(encoding="utf-8"))
    runtime_stubs = matched_runtime_stubs(analysis, ghidra_csv)
    # Keep the analyzer's binding check, at the entry corresponding to the US SDK function.
    sif_init = sites.addr(0x001F27A0)
    if not any(
        name.lower() == "scesifinitrpc" and int(pc, 16) == sif_init
        for selector in runtime_stubs
        for name, pc in [selector.split("@", 1)]
    ):
        raise ValueError(
            "The Ghidra instruction map does not contain the analyzer-identified "
            f"sceSifInitRpc runtime binding at {sif_init:#010x} on {disc.serial}."
        )
    # One game function cut into several ranges costs a dispatcher round trip at
    # every branch between the pieces (DEVLOG "Forest speed: split functions").
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from split_functions import merge_split_functions
    merged_csv = config_dir / "instruction-ranges.merged.csv"
    groups = merge_split_functions(ghidra_csv, merged_csv, elf, PRIVATE / "overlays",
                                   overlay_slot=disc.overlay_load if disc.serial != US.serial else None)
    with merged_csv.open(newline="") as f:
        merged_starts = {int(row["Start"], 16) for row in csv.DictReader(f)}
    lost = [s for s in runtime_stubs if int(s.split("@", 1)[1], 16) not in merged_starts]
    if lost:
        raise ValueError(f"Merging split functions swallowed runtime bindings: {lost}")
    print(f"Merged {groups} groups of split functions")
    ghidra_csv = merged_csv
    config = config_dir / "suikoden5.toml"
    # Heuristic SDK matches are evidence, not permission to replace guest behavior.
    config.write_text(
        "[general]\n"
        f"input = {json.dumps(elf.as_posix())}\n"
        f"output = {json.dumps(output.as_posix() + '/')}\n"
        f"ghidra_output = {json.dumps(ghidra_csv.resolve().as_posix())}\n"
        "single_file_output = false\nlow_memory_mode = true\noutput_worker_threads = 1\n"
        "patch_syscalls = false\npatch_cop0 = false\npatch_cache = false\n"
        f"stubs = {json.dumps(runtime_stubs)}\n"
        "skip = []\n"
        "entry_points = []\n",
        encoding="utf-8",
    )
    with (logs / "recompiler.log").open("w", encoding="utf-8") as log:
        subprocess.run([str(recompiler), str(config)], stdout=log, stderr=subprocess.STDOUT,
                       check=True, cwd=ROOT)
    if not list(output.glob("*.cpp")):
        raise RuntimeError("Recompiler returned without producing C++ source")
    counts = diagnostic_counts(logs / "recompiler.log")
    if counts["errors"]:
        raise RuntimeError(
            f"PS2Recomp emitted {counts['errors']} error diagnostics despite exiting zero. "
            f"Output retained for investigation in {output}; see {logs / 'recompiler.log'}."
        )
    for name, fixed in fix_generated_tree(output, sites).items():
        print(f"Corrected {fixed} {name}")
    (output / "provenance.json").write_text(
        json.dumps(dict(serial=disc.serial, elf_sha256=manifest["elf_sha256"],
                        upstream=(ROOT / "ps2recomp-revision.txt").read_text().strip(),
                        config_sha256=sha256(config),
                        ghidra_csv_sha256=sha256(ghidra_csv),
                        runtime_stub_count=len(runtime_stubs),
                        fixes=generated_fixes_id(disc),
                        diagnostics=counts), indent=2) + "\n", encoding="utf-8"
    )
    if update:
        sync = sync_generated(output, final_output)
        output = final_output
        print("Updated generated tree: " + ", ".join(f"{k}={v}" for k, v in sync.items()))
    print(
        f"Generated C++ in {output} with {len(runtime_stubs)} analyzer-identified "
        "runtime bindings; this does NOT establish playability."
    )


OVERLAYS = PRIVATE / "overlays"
OVERLAY_OUTPUT = PRIVATE / "generated-ovl"


def prefix_overlay_tree(output: Path, stem: str) -> int:
    """Give every symbol of one overlay's generated tree an overlay prefix.

    All overlays share the guest range 0x00A51600.., so plain generated names
    (code_00A52EB0_0xa52eb0) and the function table globals would clash between
    overlays and with each other's headers. Functions become ovl_<stem>_<name>,
    files ovl_<stem>_<file>, the table globals g_suikodenOvl_<stem>_*, and the
    declarations header ovl_<stem>_functions.h.
    """
    header = output / "ps2_recompiled_functions.h"
    names = set(re.findall(r"^void (\w+)\(uint8_t\* rdram", header.read_text(encoding="utf-8"), re.M))
    if not names:
        raise RuntimeError(f"no functions declared in {header}")
    pattern = re.compile(r"\b(" + "|".join(sorted(map(re.escape, names), key=len, reverse=True)) + r")\b")
    prefix = f"ovl_{stem}_"
    for path in sorted(output.iterdir()):
        if path.suffix not in (".cpp", ".h"):
            continue
        text = path.read_text(encoding="utf-8")
        text = pattern.sub(lambda m: prefix + m.group(1), text)
        text = text.replace("<ps2_recompiled_functions.h>", f"<{prefix}functions.h>")
        text = text.replace("g_ps2RecompiledFunctionTable", f"g_suikodenOvl_{stem}_Table")
        text = text.replace("PS2_RECOMPILED_FUNCTIONS_H", f"SUIKODEN_OVL_{stem.upper()}_FUNCTIONS_H")
        if path.name == "ps2_recompiled_functions.h":
            target = output / f"{prefix}functions.h"
        elif path.name == "ps2_recompiled_stubs.h":
            target = path  # the main program's stub declarations are used instead
            path.unlink()
            continue
        else:
            target = output / (prefix + path.name)
        target.write_text(text, encoding="utf-8")
        if target != path:
            path.unlink()
    return len(names)


def write_overlay_index() -> None:
    """List every translated overlay for runtime/suikoden5_overlays.cpp."""
    manifest = {o["stem"]: o for o in json.loads((OVERLAYS / "manifest.json").read_text(encoding="utf-8"))}
    lines = ["// Generated by tools/project.py recompile-overlay; do not edit."]
    entries = []
    for directory in sorted(p for p in OVERLAY_OUTPUT.iterdir() if p.is_dir() and not p.name.endswith(".staging")):
        stem = directory.name
        info = manifest[stem]
        table = f"g_suikodenOvl_{stem}_Table"
        lines += [f"extern const uint32_t {table}Base;", f"extern const uint32_t {table}End;",
                  f"extern PS2Runtime::RecompiledFunction {table}[];"]
        entries.append(f"    {{0x{info['id']:02X}u, &{table}Base, &{table}End, {table}, \"{info['name']}\"}},")
    lines.append("static const SuikodenOverlayTable g_suikodenOverlayTables[] = {")
    lines += entries or ["    {0u, nullptr, nullptr, nullptr, \"\"},"]
    lines.append("};")
    (OVERLAY_OUTPUT / "overlay_tables.inc").write_text("\n".join(lines) + "\n", encoding="utf-8")


def recompile_overlay(tools: Path, stem: str) -> None:
    """Translate one unpacked overlay (tools/overlays.py) into private/generated-ovl/<stem>."""
    verify_upstream(translator_only=True)
    disc, _ = prepared_disc()
    elf = OVERLAYS / f"{stem}.elf"
    ranges = ROOT / disc.address_lists / "overlays" / f"{stem}.csv"
    working_copy = OVERLAYS / "ranges" / f"{stem}.csv"
    if disc.serial == US.serial and working_copy.is_file():
        ranges = working_copy
    for required in (elf, ranges):
        if not required.is_file():
            raise FileNotFoundError(required)
    # An empty mapped list (EU dbgmenu) must not ask the recompiler to guess.
    with ranges.open(newline="", encoding="utf-8-sig") as stream:
        if next(csv.DictReader(stream), None) is None:
            print(f"{disc.serial}: no mapped ranges for {stem}; skipping")
            return
    overlays = json.loads((OVERLAYS / "manifest.json").read_text(encoding="utf-8"))
    if not any(info["stem"] == stem and info["load"] == disc.overlay_load for info in overlays):
        raise ValueError(f"{stem}: unpacked overlay does not match the {disc.serial} load address")
    staging = OVERLAY_OUTPUT / f"{stem}.staging"
    final = OVERLAY_OUTPUT / stem
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)
    suffix = ".exe" if os.name == "nt" else ""
    recompiler = tools.resolve() / "ps2xRecomp" / ("ps2_recomp" + suffix)
    config = OVERLAYS / f"{stem}.toml"
    config.write_text(
        "[general]\n"
        f"input = {json.dumps(elf.as_posix())}\n"
        f"output = {json.dumps(staging.as_posix() + '/')}\n"
        f"ghidra_output = {json.dumps(ranges.resolve().as_posix())}\n"
        "single_file_output = false\nlow_memory_mode = true\noutput_worker_threads = 1\n"
        "patch_syscalls = false\npatch_cop0 = false\npatch_cache = false\n"
        "stubs = []\nskip = []\nentry_points = []\n",
        encoding="utf-8",
    )
    log_path = PRIVATE / "logs" / f"recompiler-ovl-{stem}.log"
    with log_path.open("w", encoding="utf-8") as log:
        subprocess.run([str(recompiler), str(config)], stdout=log, stderr=subprocess.STDOUT,
                       check=True, cwd=ROOT)
    counts = diagnostic_counts(log_path)
    if counts["errors"]:
        raise RuntimeError(f"PS2Recomp reported {counts['errors']} errors for {stem}; see {log_path}")
    for name, fixed in fix_generated_tree(staging).items():
        print(f"{stem}: corrected {fixed} {name}")
    functions = prefix_overlay_tree(staging, stem)
    (staging / "provenance.json").write_text(
        json.dumps(dict(serial=disc.serial, fixes=generated_fixes_id(disc), diagnostics=counts),
                   indent=2) + "\n", encoding="utf-8")
    if final.exists():
        sync = sync_generated(staging, final)
    else:
        staging.rename(final)
        sync = {"added": len(list(final.iterdir()))}
    write_overlay_index()
    print(f"{stem}: {functions} functions in {final} ({', '.join(f'{k}={v}' for k, v in sync.items())}); "
          f"diagnostics {counts}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("bootstrap")
    commands.add_parser("apply-patches")
    verify = commands.add_parser("verify-upstream")
    verify.add_argument("--translator-only", action="store_true",
                        help="only the recompiler's own paths (the Tools build stage)")
    prep = commands.add_parser("prepare")
    prep.add_argument("source", type=Path, help="Your local ZIP or ISO")
    check = commands.add_parser("check-disc", help="identify an ISO and verify its boot ELF without extracting it")
    check.add_argument("--iso", type=Path, required=True, help="Your local disc image")
    commands.add_parser("extract-iop-cdvdfsv")
    commands.add_parser("fixes-id", help="print the fingerprint of the generated-code rewrites and recompiler inputs")
    recomp = commands.add_parser("recompile")
    recomp.add_argument("--tools", type=Path, default=ROOT / "build" / "tools")
    recomp.add_argument("--ghidra-csv", type=Path)
    recomp.add_argument("--update", action="store_true",
                        help="Regenerate in staging and replace only changed files in "
                             "private/generated, so incremental builds stay incremental")
    ovl = commands.add_parser("recompile-overlay")
    ovl.add_argument("stem", help="overlay name as unpacked by tools/overlays.py, e.g. batle")
    ovl.add_argument("--tools", type=Path, default=ROOT / "build" / "tools")
    args = parser.parse_args()
    if args.command == "bootstrap":
        bootstrap()
    elif args.command == "apply-patches":
        apply_patches()
    elif args.command == "verify-upstream":
        verify_upstream(args.translator_only)
    elif args.command == "prepare":
        prepare(args.source)
    elif args.command == "check-disc":
        try:
            disc, digest = check_image(args.iso)
        except (OSError, ValueError, pycdlib.pycdlibexception.PyCdlibException) as error:
            parser.exit(1, f"Disc check failed: {error}\n")
        print(f"{disc.serial} v{disc.version} ({disc.boot}): ELF SHA-256 verified ({digest})")
    elif args.command == "extract-iop-cdvdfsv":
        extract_iop_cdvdfsv()
    elif args.command == "fixes-id":
        disc, _ = prepared_disc()
        print(generated_fixes_id(disc))
    elif args.command == "recompile":
        recompile(args.tools, args.ghidra_csv, args.update)
    elif args.command == "recompile-overlay":
        recompile_overlay(args.tools, args.stem)


if __name__ == "__main__":
    main()
