#!/usr/bin/env python3
"""Write the HD movie index (DEVLOG "HD movies"): one "NAME LBA SECTORS" line per MOVIE/*.PSS.

usage: hd_movie_index.py [MANIFEST] OUT_DIR
MANIFEST defaults to private/game/disc-manifest.json. The runtime
(runtime/suikoden5_movie_hd.cpp) maps EE disc reads to the movie being streamed with it.
Positions are always US sectors: the European disc's movies are the same files 244 sectors further
on (tools/discs.py movies_shift), which the runtime adds back (s5disc::kMoviesShift), so one
index serves both discs (DEVLOG "Movie index on the European disc").
"""
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import discs  # noqa: E402


def main():
    args = sys.argv[1:]
    manifest = args[0] if len(args) == 2 else os.path.join(os.path.dirname(__file__), '..', '..', 'private', 'game', 'disc-manifest.json')
    out_dir = args[-1]
    disc, _ = discs.read_manifest(Path(manifest))
    files = json.load(open(manifest))['files']
    lines = []
    for f in sorted(files, key=lambda f: f['lba']):
        path = f['path'].replace('\\', '/')
        if path.upper().startswith('MOVIE/') and path.upper().endswith('.PSS'):
            name = os.path.splitext(os.path.basename(path))[0]
            lines.append(f"{name} {f['lba'] - disc.movies_shift} {(f['size'] + 2047) // 2048}")
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, 'index.txt'), 'w', newline='\n') as out:
        out.write('\n'.join(lines) + '\n')
    print(f"{len(lines)} movies -> {os.path.join(out_dir, 'index.txt')}")


if __name__ == '__main__':
    main()
