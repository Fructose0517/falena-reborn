# VU1 fast engine and JIT from transformers-armada-recomp

`vu1-jit.patch` is taken from
[kayliox/transformers-armada-recomp](https://github.com/kayliox/transformers-armada-recomp)
at commit `f3957b9c51da00ef9ddb6886bfaaac4c4ec49df9` (2026-11-19). That project
is licensed GPL-3.0, the same licence as PS2Recomp.

The patch combines these files from its `patches/ps2recomp/` series, limited to
the VU1 files:

- `0003-vu1-fast-engine-and-jit.patch`, all of it;
- `0005-runtime-scheduler-hle-save-states.patch`, only `runtime/ps2_vu1_native.h`;
- `0027-vu0-micro-on-the-fast-engine.patch`, its VU1 hunks;
- `0042-vu1-after-hook-copies-data-observer.patch`, its VU1 hunks;
- `0081-vu1-upload-ring.patch`, its VU1 hunks.

Their pinned PS2Recomp is `c5a9d025`, four commits behind ours (`e5636981`).
One hunk of 0003 (the XGKICK FLG=3 case) is already upstream, so it is left
out. The patch was regenerated as a single diff against our pristine upstream
files.

`tools/vu1-jit.cmake` applies the patch to copies of those files in the build
directory. The x86-64 JIT emits AVX code through xbyak (header-only,
BSD-3-Clause), which is fetched at configure time.

Their engine settings are environment variables, documented in their
`docs/RUNTIME.md` ("VU1"):

| Variable | Effect |
| --- | --- |
| `PS2X_VU1_JIT=0` | Use the fast interpreter instead of the JIT. |
| `PS2X_VU1_REFERENCE=1` | Use the cycle-by-cycle reference interpreter. |
| `PS2X_VU1_VERIFY=1` | Run every program on both the reference and the fast engine and compare them. |

## SPU2 model (`spu2/`)

`spu2/iop_spu2.h` and `spu2/iop_spu2.cpp` are taken from the same commit's
`patches/ps2recomp/0001-iop-emulator.patch` (`ps2xIOP/src/emulator/core/iop_spu2.*`),
GPL-3.0. Local changes: a public `keyOnCount` counter (marked "Suikoden5-PC
addition"). `spu2/ps2x/state_stream.h` points at `runtime/savestate/state_stream.h`,
itself taken from that patch's `ps2xIOP/include/ps2x/state_stream.h`.
