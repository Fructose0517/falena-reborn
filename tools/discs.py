"""Supported Suikoden V discs, shared by setup, recompilation and overlay tools."""

import argparse
from dataclasses import dataclass
import hashlib
import io
import json
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]


@dataclass(frozen=True)
class Disc:
    serial: str
    boot: str
    version: str
    elf_sha256: str
    overlay_load: int
    gp: int
    address_lists: str
    # Executable spans in data (DEVLOG "Duel overlay: its entry function sits in data").
    code_in_data: tuple[tuple[str, int, int], ...]
    # Sectors this disc's voice archive (DATA.PAK COMMON/GEN5_ADX.AFS) and movies (MOVIE/*.PSS) lie
    # after the US disc's: the files are byte-identical on both discs, so the Japanese voices built
    # for one serve both, their disc positions kept as US sectors (tools/jp_voices.py; the runtime's
    # copy is s5disc::kVoicesShift / kMoviesShift in runtime/suikoden5_disc.h; DEVLOG "Japanese
    # voices on the European disc").
    voices_shift: int = 0
    movies_shift: int = 0


# The address lists only fit these exact executables (DEVLOG "Building from the ISO alone").
US, EU = DISCS = (
    Disc("SLUS-21291", "SLUS_212.91", "1.01",
         "2fba51f3b8b2ee28edf31d3275e9ce262117147900f8a916886000444510f495",
         0x00A51600, 0x006E52F0, "address-lists",
         (("ikki.ovl", 0x00A89300, 0x00A895DC),)),
    Disc("SLES-54087", "SLES_540.87", "1.01",
         "622504e6f817f187d1a5856fedc577c485c8a1a5b23445150780385939afc766",
         0x00A5B780, 0x006FE070, "address-lists/SLES-54087",
         (("ikki.ovl", 0x00A94900, 0x00A9558C),), voices_shift=273, movies_shift=244),
)


def boot_entry(cnf: bytes) -> tuple[Disc, str]:
    match = re.search(rb"^BOOT2[ \t]*=[ \t]*cdrom0:[\\/]+([^\r\n]+)", cnf,
                      re.MULTILINE | re.IGNORECASE)
    if not match:
        raise ValueError("SYSTEM.CNF has no supported BOOT2 entry")
    boot = match[1].decode("ascii").strip()
    name = re.sub(r";[0-9]+$", "", boot)
    for disc in DISCS:
        if name == disc.boot:
            return disc, "/" + boot
    raise ValueError(f"Unsupported BOOT2 name {boot!r}. Use Suikoden V (US SLUS-21291 or EU SLES-54087).")


def read_cnf(image) -> bytes:
    cnf = io.BytesIO()
    image.get_file_from_iso_fp(cnf, iso_path="/SYSTEM.CNF;1")
    return cnf.getvalue()


def verify_elf(disc: Disc, data: bytes) -> str:
    digest = hashlib.sha256(data).hexdigest()
    if digest != disc.elf_sha256:
        raise ValueError(f"{disc.serial}: {disc.boot} SHA-256 does not match the known v{disc.version} release "
                         f"(got {digest}, expected {disc.elf_sha256}); use the supported revision and a clean dump")
    return digest


def verified_boot(image) -> tuple[Disc, bytes, str]:
    """Read SYSTEM.CNF and verify the referenced boot ELF in an open ISO."""
    disc, boot = boot_entry(read_cnf(image))
    stream = io.BytesIO()
    image.get_file_from_iso_fp(stream, iso_path=boot)
    data = stream.getvalue()
    return disc, data, verify_elf(disc, data)


def check_image(path: Path) -> tuple[Disc, str]:
    import pycdlib
    image = pycdlib.PyCdlib()
    image.open(str(path))
    try:
        disc, _, digest = verified_boot(image)
        return disc, digest
    finally:
        image.close()


def detect(iso_or_cnf: Path | str | bytes) -> Disc:
    """Identify a disc by BOOT2 in an ISO or SYSTEM.CNF, not by filename or VER."""
    if isinstance(iso_or_cnf, bytes):
        return boot_entry(iso_or_cnf)[0]
    path = Path(iso_or_cnf)
    if path.suffix.lower() == ".cnf":
        return detect(path.read_bytes())
    import pycdlib
    image = pycdlib.PyCdlib()
    image.open(str(path))
    try:
        return detect(read_cnf(image))
    finally:
        image.close()


def read_manifest(path: Path) -> tuple[Disc, dict]:
    manifest = json.loads(path.read_text(encoding="utf-8"))
    serial = manifest.get("serial")
    # Older US preparations stored the boot name as the serial and had no boot key.
    if serial == US.boot and "boot" not in manifest:
        serial, boot = US.serial, US.boot
    else:
        boot = manifest.get("boot")
    for disc in DISCS:
        if (serial, boot) == (disc.serial, disc.boot):
            return disc, manifest
    raise ValueError(f"{path}: unsupported disc serial or boot name")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--image", type=Path, help="identify the disc and verify its boot ELF")
    source.add_argument("--manifest", type=Path)
    parser.add_argument("--prepared", type=Path, help="if present, require this preparation to match --image")
    parser.add_argument("--field", choices=("serial", "boot", "address_lists"),
                        default="serial")
    args = parser.parse_args()
    if args.prepared and not args.image:
        parser.error("--prepared requires --image")
    # Reading a manifest needs no ISO library (build scripts on a host without pycdlib).
    if args.image:
        import pycdlib
        failures = (OSError, ValueError, pycdlib.pycdlibexception.PyCdlibException)
    else:
        failures = (OSError, ValueError)
    try:
        disc = check_image(args.image)[0] if args.image else read_manifest(args.manifest)[0]
        if args.prepared and args.prepared.is_file():
            prepared, _ = read_manifest(args.prepared)
            if disc != prepared:
                raise ValueError(f"Your image is {disc.serial}, but this folder was prepared for "
                                 f"{prepared.serial}. Use a separate setup folder for the other release.")
    except failures as error:
        print(f"Disc check failed: {error}", file=sys.stderr)
        return 1
    print(getattr(disc, args.field))
    return 0


if __name__ == "__main__":
    sys.exit(main())
