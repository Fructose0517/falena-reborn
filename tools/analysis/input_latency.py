#!/usr/bin/env python3
"""Input delay from SUIKODEN_LATENCY_LOG=1 lines (DEVLOG "Input delay measured").

  tools/analysis/input_latency.py ATTEMPT_DIR_OR_LOG [--skip SECONDS]

For every game frame the GPU renderer published (p), on the host clock:
  read -> VBlank   the game's last pad read before the VBlank that first scans the frame out (v):
                   the game computing and drawing the frame, as on a PS2 (game time) plus how
                   the host paces emulated time
  VBlank -> publish  the emulated scanout to the picture being ready for the window (renderer,
                   readback, the ring's delay)
  publish -> swap  the window taking it and its swap returning (s)
  read -> swap     the sum: what the port adds after the game has read the pad, up to the swap.
Not included: the age of the input when the game reads it (the window polls once per redraw:
on average half a redraw, ~2 ms at 240 Hz), the frames the game itself needs before a press
shows (as on a PS2), and the display's own delay after the swap.
"""
from __future__ import annotations

import argparse
import bisect
import re
import statistics
from pathlib import Path

LINE = re.compile(r"\[LAT\] ([vrps]) ([0-9.]+) (\d+)")


def percentiles(values: list[float]) -> str:
    if not values:
        return "n/a"
    values = sorted(values)

    def at(q: float) -> float:
        return values[min(len(values) - 1, int(q * (len(values) - 1) + 0.5))]

    return (f"median {statistics.median(values):6.1f}  p10 {at(0.10):6.1f}  p90 {at(0.90):6.1f}  "
            f"max {values[-1]:6.1f} ms  (n={len(values)})")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=Path, help="an attempt folder (its stderr.log) or a log file")
    parser.add_argument("--skip", type=float, default=6.0, help="seconds from the first line to leave out (loading)")
    args = parser.parse_args()
    path = args.source / "stderr.log" if args.source.is_dir() else args.source
    v: dict[int, float] = {}
    p: dict[int, float] = {}
    s: dict[int, float] = {}
    reads: list[tuple[int, float]] = []
    first = None
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = LINE.search(line)
        if not match:
            continue
        kind, ms, tick = match.group(1), float(match.group(2)), int(match.group(3))
        first = ms if first is None else first
        if ms - first < args.skip * 1000.0:
            continue
        if kind == "v":
            v.setdefault(tick, ms)
        elif kind == "p":
            p.setdefault(tick, ms)
        elif kind == "s":
            s.setdefault(tick, ms)
        else:
            reads.append((tick, ms))
    reads.sort()
    read_ticks = [t for t, _ in reads]
    stages: dict[str, list[float]] = {k: [] for k in ("read->vblank", "vblank->publish", "publish->swap",
                                                       "vblank->swap", "read->swap")}
    frame_gaps: list[float] = []
    previous = None
    for tick in sorted(p):
        if tick not in v or tick not in s:
            continue
        stages["vblank->publish"].append(p[tick] - v[tick])
        stages["publish->swap"].append(s[tick] - p[tick])
        stages["vblank->swap"].append(s[tick] - v[tick])
        i = bisect.bisect_left(read_ticks, tick) - 1  # the last read before this VBlank
        if i >= 0:
            stages["read->vblank"].append(v[tick] - reads[i][1])
            stages["read->swap"].append(s[tick] - reads[i][1])
        if previous is not None:
            frame_gaps.append(tick - previous)
        previous = tick
    print(f"{path}")
    if frame_gaps:
        print(f"game frames: {len(frame_gaps) + 1}, VBlanks per frame median {statistics.median(frame_gaps):.0f}")
    for name, values in stages.items():
        print(f"  {name:16s} {percentiles(values)}")


if __name__ == "__main__":
    main()
