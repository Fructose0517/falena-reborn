"""Pacing of the pictures the window showed, from SUIKODEN_SHOW_TIMES (show-times.txt).

    python tools/analysis/show_pacing.py ATTEMPT [ATTEMPT...] [--window MS] [--per-second]

Each shown picture has a display time and a content time: the VBlank at which its game frame was
first shown, plus, for an in-between picture, its fraction of the VBlanks to the next frame (the game
moves by elapsed VBlanks). It is held until the next change. Even motion means content time grows in
a straight line with display time. For each picture, a line is fitted to the pictures within
+-WINDOW ms (default 100) of its midpoint; the error is how far its content lies from that line.
Reported: the error's RMS weighted by display time ("unevenness", in ms of game time; 0 is
perfectly even at any frame rate), its 95th percentile, pictures that go back in content, and shown
pictures and game VBlanks per second.
"""
import sys
from pathlib import Path

import numpy as np


def load(path):
    shown, arrivals = [], []
    for line in Path(path).read_text().splitlines():
        kind, t, v = line.split()
        (shown if kind == "S" else arrivals).append((float(t), float(v)))
    return np.array(shown), np.array(arrivals)


def analyse(shown, arrivals, window):
    t, c = shown[:, 0], shown[:, 1]
    hold = np.diff(t)
    t, c = t[:-1], c[:-1]
    mid = t + hold / 2
    err = np.zeros(len(t))
    for i in range(len(t)):
        sel = np.abs(mid - mid[i]) <= window
        if sel.sum() < 3:
            continue
        a, b = np.polyfit(mid[sel], c[sel], 1, w=np.sqrt(hold[sel]))
        err[i] = c[i] - (a * mid[i] + b)
    rms = float(np.sqrt(np.sum(err ** 2 * hold) / np.sum(hold)))
    back = int(np.sum(np.diff(c) < -1e-6))
    secs = (t[-1] - t[0]) / 1000.0
    vb = 1001.0 / 60.0  # ms per VBlank
    return {
        "unevenness": rms * vb, "p95": float(np.percentile(np.abs(err), 95)) * vb, "back": back,
        "shown/s": len(t) / secs, "vblanks/s": (c[-1] - c[0]) / secs, "err": err * vb, "t": t, "hold": hold,
        "c": c,
    }


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    window = 100.0
    if "--window" in sys.argv:
        window = float(sys.argv[sys.argv.index("--window") + 1])
        args = [a for a in args if a != sys.argv[sys.argv.index("--window") + 1]]
    for att in args:
        p = Path(att)
        p = p / "show-times.txt" if p.is_dir() else p
        shown, arrivals = load(p)
        r = analyse(shown, arrivals, window)
        print(f"{att}: unevenness {r['unevenness']:.2f} ms (p95 {r['p95']:.2f}), back {r['back']}, "
              f"{r['shown/s']:.1f} pictures/s, game time {r['vblanks/s']:.1f} VBlanks/s")
        if "--per-second" in sys.argv:
            sec = (r["t"] // 1000).astype(int)
            for s in np.unique(sec):
                m = sec == s
                e = np.sqrt(np.sum(r["err"][m] ** 2 * r["hold"][m]) / np.sum(r["hold"][m]))
                print(f"  s{s:3d}: unevenness {e:5.2f} ms, {m.sum()} pictures")


if __name__ == "__main__":
    main()
