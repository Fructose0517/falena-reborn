"""Translate the US addresses cited by generated-code rewrites (DEVLOG)."""

import csv
from functools import cached_property
from pathlib import Path

if __package__:
    from .discs import Disc, ROOT, US, read_manifest
else:
    from discs import Disc, ROOT, US, read_manifest


class DiscAddresses:
    def __init__(self, disc: Disc, root: Path = ROOT):
        self.disc = disc
        self.path = root / disc.address_lists / "address-map.csv"

    @cached_property
    def addresses(self) -> dict[int, int]:
        try:
            with self.path.open(newline="", encoding="utf-8-sig") as stream:
                reader = csv.DictReader(stream)
                if reader.fieldnames != ["us", "eu", "kind", "evidence", "note"]:
                    raise ValueError(f"{self.path}: invalid address map header")
                entries = {}
                for line, row in enumerate(reader, 2):
                    try:
                        us, eu = int(row["us"], 0), int(row["eu"], 0)
                        kind = row["kind"]
                        if kind == "gp":
                            valid = all(-0x8000 <= value <= 0x7FFF for value in (us, eu))
                        else:
                            valid = (kind in ("code", "data") and
                                     all(0 <= value <= 0xFFFFFFFF for value in (us, eu)) and
                                     (kind != "code" or (us | eu) % 4 == 0))
                        if not valid or us in entries or not row["evidence"].strip() or None in row:
                            raise ValueError
                    except (ValueError, TypeError, AttributeError):
                        raise ValueError(f"{self.path}:{line}: invalid or duplicate mapping") from None
                    entries[us] = eu
        except FileNotFoundError as error:
            raise ValueError(f"Missing address map for {self.disc.serial}: {self.path}") from error
        return entries

    def addr(self, us: int) -> int:
        if self.disc.serial == US.serial:
            return us
        try:
            return self.addresses[us]
        except KeyError:
            raise ValueError(f"{self.disc.serial}: no mapping for US address {us:#x} in {self.path}") from None


def addr(us: int) -> int:
    disc, _ = read_manifest(ROOT / "private/game/disc-manifest.json")
    return DiscAddresses(disc, ROOT).addr(us)
