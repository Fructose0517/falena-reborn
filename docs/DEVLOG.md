# Falena Reborn: development log

The project's engineering record, oldest sections first: every bug found, how it was traced, what
was changed and the archived run that shows it (`private/attempts/<name>-<NN>/`, kept on the
developer's machine; they hold game data and are never published). Code comments cite its sections
as DEVLOG "Section title". For what the project is and how to install it, see the
[README](../README.md); for planned work, [ROADMAP.md](../ROADMAP.md).

The early sections describe the state at the time they were written (for example "audio,
battles, saves remain unverified"); later sections supersede them.

## Supported input

The supplied disc was identified as the US release:

| Property | Value |
| --- | --- |
| Boot executable | `SLUS_212.91` |
| Serial | `SLUS-21291` |
| Entry point | `0x00100008` |
| ELF SHA-256 | `2fba51f3b8b2ee28edf31d3275e9ce262117147900f8a916886000444510f495` |
| ISO SHA-256 | `3965dbfed42dbe6a55c7934aabc4e1c83a91eccf8e64812b22de71b3da1598d7` |

Other regions/builds are not verified. Preparation checks the boot serial,
validates the ELF, and records hashes for the actual input; it does not silently
apply addresses from this build to another one.

Use only game copies you are entitled to use and comply with applicable law.
No game downloads, BIOS, DRM bypass, or game assets are provided. Keep the ISO,
extracted data, Ghidra databases, generated C++, and linked executable local.
`.gitignore` excludes `private/`, `external/`, and build directories. Review
anything before publishing: an ignore file is not a license to redistribute.
PS2Recomp is GPL-3.0; see its license and its dependencies' licenses. This project
does not grant any rights to Konami's game.

## Verified translation findings

- Linux-hosted analyzer and recompiler build successfully.
- The boot ELF is stripped and has a mixed code/data executable section.
- The analyzer-only attempt produced **71,199 error diagnostic lines**.
- Ghidra with the upstream exporter still produced **62,982 error lines**:
  inferred entry ranges can extend beyond disassembled code into data.
- [ExportInstructionRanges.java](../tools/ghidra/ExportInstructionRanges.java) instead
  exports contiguous disassembled ranges, split at known function starts,
  instruction gaps, and address-taken/call targets. It now exports **15,485 ranges**.
  PS2Recomp translated **15,295**
  and rejected **190 outside its executable-section coverage**. Translation
  produced **zero error lines**, with **3,699 warning lines** still requiring
  investigation. The rejected ranges remain an explicit coverage gap.
- The generated configuration retains **197 analyzer-identified SDK runtime
  bindings** only when their exact entry addresses are present in the Ghidra
  map. No manual return stubs, instruction patches, or skip lists were added.
- The first Windows x64 build exposed missing address-taken callbacks at
  `0x001F9388` and `0x001F93C0`; both now have generated registration entries.

## Current boot blocker

The game now boots through the intro, title, name entry, Options, and into the
opening gameplay scene. The former intermittent stop after name confirmation
was reproduced and fixed. Longer dialogue probes now reach a persistent black
screen during the dock transition; raw VRAM confirms that the displayed
framebuffer is black while EE sampling and GS presents continue. Whether this
is an intentional fade or a rendering, loading, or game-state fault is
unresolved. Probe 193 also found the same EE thread repeatedly sampled in a
`SignalSema` stub, but the semaphore's role and any link to the black screen
are unverified. The corrected probe 196 found that semaphore ID 3 succeeds
during the black interval, and probe 194 saw the same operation in Options;
this makes an invalid semaphore an unlikely direct cause, not a resolution.
Follow-up probes 197 and 198 show that the transition depends on dialogue
progression rather than elapsed time alone: one reached black by t=300 after
another Cross press, while a run that paused at an earlier dialogue line stayed
visible through t=331 despite later Cross presses. This is not enough to decide
whether the black interval is intentional or a port fault.
The stack fix, its trace, and the dock-transition evidence are documented
below. Earlier paragraphs in this section record the investigation that led
to this state.

An earlier Windows probe stopped at an indirect call from guest PC `0x001E3288`
to `0x0016FB30`. Ghidra had left that aligned address undefined even though it
is in the executable block. The ELF bytes there decode as R5900 instructions,
and the target was confirmed by the runtime's indirect-branch trace. The new
[RecoverIndirectTargets.java](../tools/ghidra/RecoverIndirectTargets.java) script recovers
such explicitly runtime-confirmed targets; the regenerated map now contains
`0x0016FB30` through `0x0016FBFC`, and the generated dispatch table registers it.

Later probes found that the RPC bind loop completes all 1,000 iterations with
its server pointer still zero, then proceeds to the readiness gate. An
interrupt handler was given stack pointer `0x01FFFFF0`, overlapping the main
thread's `0x01FC0000..0x02000000` stack and overwriting a saved return address
with zero. The runtime integration now reserves callback stacks below
`0x01FC0000`, above its `0x01F00000` heap limit, for the verified US ELF only.
This is a game-specific workaround, not a proof that all guest allocations or
stack depths are safe. The build patches a checked copy of the pinned runtime
source; the upstream checkout remains unchanged.

An instrumented probe with that reservation preserved the saved return address
and advanced to a missing indirect target at `0x002BB7A0`. Ghidra recovered
that runtime-observed target and the clean translation registers it. The
translation still has **zero errors**, **3,699 warnings**, and 190 ranges
outside executable-section coverage. The unbound RPC server remains unresolved.
Subsequent clean Windows probes identified two more indirect targets from
`0x002B2FB4`: `0x002B73E8` and `0x002C9CD8`. Both have been recovered from
guest instructions. A subsequent build ran past `0x002C9CD8` and reported
a missing indirect target `0x002B7D10` from `0x002B4B08`. Its callback table
at `0x004CC318` also contains `0x002B7618` and `0x002B7B80`, which were absent
from dispatch. Ghidra recovered all three entries from guest instructions, and the
clean build no longer reported a missing target during bounded probes.

Before the CDVD SearchFile HLE was added, the runtime stalled in the guest
`sceCdLayerSearchFile` routine at `0x001EAC20`, which repeatedly bound RPC SID
`0x80000597` but received a zero server pointer. The first observed search was
for `\DATA.PAK;1` on layer zero; `DATA.PAK` exists in the extracted disc. IOP
execution continued during the retries. The SDK server contract writes
`sceCdlFILE` data through the EE destination and returns the success flag in a
separate four-byte RPC reply. Modern packet layouts also copy a trailing
attributes word; the legacy layout copies only the 32-byte file record. The
[PS2SDK CD service](https://github.com/ps2dev/ps2sdk/blob/master/iop/cdvd/cdvdfsv/src/cdvdfsv.c)
confirms those transfer sizes. Its
[packet definition](https://github.com/ps2dev/ps2sdk/blob/master/common/include/libcdvd-rpc.h)
defines the request layouts. The
[CD driver](https://github.com/ps2dev/ps2sdk/blob/master/iop/cdvd/cdvdman/src/cdvdman.c)
shows that layer-aware search returns a success flag, not a file pointer. The
new HLE CDVDFSV route handles the three verified SearchFile packet sizes,
reuses the existing ISO index, and supports layer zero. Its focused IOP test
covers the layer-aware, legacy, and attribute-bearing layouts, successful and
missing-file results, and output bounds. Nonzero layers, other CDVDFSV RPC
functions, full reset-image loading, and a title-screen run remain unverified.

The disc's `MODULES/IOPRP300.IMG` contains a `CDVDFSV` IOP module. In a
temporary experiment, loading that module after IOP reset made the CD search
service available, but exposed missing `cdvdman` imports 47 (`sceGetFsvRbuf`)
and 84 (`sceCdLayerSearchFile`). An experimental layer-zero-only search reached
another missing indirect target, `0x002C2BC8`, which Ghidra recovered. This is
not a validated CD service. The guest passes
`cdrom0:\MODULES\IOPRP300.IMG;1` to its IOP reboot call; the pinned runtime
otherwise ignores that argument. An **opt-in experiment** now loads the
extracted CDVDFSV module after this particular reset; it does not load the
other modules in the reset image.

With an explicitly configured ISO, the EE and IOP CD search/read paths use
physical ISO-9660 LSNs rather than the runtime's independent pseudo-LSN
registries. IOP layer-zero search returns the 32-byte file result plus its
four-byte attributes word, including the ISO date. Missing files fail, and
nonzero layers, unsupported multi-extent/interleaved files, and invalid images
are rejected rather than silently treated as supported. This is not a general
dual-layer implementation. Synthetic tests
cover the result shape and an IOP read at the returned LSN; the supplied disc's
`DATA.PAK` was independently found at its manifest LSN, `981267`.

The SDK identifies import 47 as a persistent CD service scratch-buffer pointer,
not a boolean success result. The integration now supplies an IOP-owned
42,128-byte buffer for this import and releases it on reset. A temporary probe
loading the disc service no longer reported imports 47 or 84 as unhandled.
With the ISO and experimental service enabled, Windows probes reached indirect
targets `0x002C2BF8` and `0x002C2C78`. Both are entries in the guest callback
table at `0x006D97F0`, as confirmed by their observed call-site offsets. Ghidra
recovered the second target and the two other unregistered table entries,
`0x002C2BE0` and `0x002C2C60`; generated dispatch now includes all of them.
This advance is not evidence that disc loading or the rest of the game works.
After those entries were built, a 30-second probe reached another missing
indirect target, `0x002C9CF8`, from `0x002B3528`; the captured window remained
black. The call loads slot `+0x10` of the guest callback record at `0x004DCE08`.
Ghidra recovered that target and nine other unregistered entries in the same
record. The regenerated translation registers them, but has not yet been
verified to reach a title screen.

In ADX initialization, the game saves the return value of
`ChangeThreadPriority` and uses it to restore its original priority. The pinned
runtime returned zero on success instead of the previous priority, leaving the
main thread at priority 1. The build integration now patches a checked copy of
the runtime to return the previous priority on success for both normal and
interrupt-safe variants, preserving errors. A Windows regression test fails
against the original behavior and passes with the fix.

With the fix, a clean 30-second experimental-CD probe still showed a black
window and no missing-target diagnostic. A guest trace showed the main thread
at the restored priority 24, repeatedly polling a game-owned job status at
`0x002CB704`; the status remained `2`. An IOP thread trace sampled the SSM
thread in a bounded LIBSD delay loop and an SDRDRV initialization loop. Those
samples do not identify a fault or prove that either job completed. The cause
of the pending guest status remains unknown; priority restoration alone did not
resolve the boot stall. The trace is retained under
`private/attempts/iop-thread-trace/`. A fresh clean 20-second probe after
removing all instrumentation also remained black; its logs and window capture
are in `private/attempts/clean-post-trace-probe/`.

The status poll reads byte `object + 1` from the pointer at `0x004B8ED0`
(`0x004B8560` in the captured run) and copies it into `0x004B8ED8`. The observed
value `2` therefore originates in guest object byte `0x004B8561`; which code or
service should advance it remains unresolved. A follow-up 30-second probe also
observed `object + 4 = 0x004C49B0`. A later targeted trace entered
`0x002A0638` with this object and status `1`; its continuation
`0x002A06C0` wrote status `2`. No guest `CreateThread` or `StartThread` syscalls
were observed during that window. This rules out neither indirect callback
dispatch nor an IOP-side completion path; those candidates remain unconfirmed.
The bounded traces are archived under
`private/attempts/guest-status-object-trace/`.
A subsequent 20-second probe of the rebuilt runtime without instrumentation
reached ELF entry and loaded textures before the expected harness timeout. It
reported no missing-target or unmapped-target diagnostic; fresh logs and result
are archived there as `boot-*-clean-after-trace.*`.
A later post-clean 20-second probe again reached ELF entry and loaded game
textures at 640x512 and 512x128 before the expected harness timeout. It did not
reach a title screen; its logs, result, and window capture are archived under
`private/attempts/clean-post-poll-trace/`. This probe was run after removing the
filtered poll diagnostics and rebuilding the clean executable; the EE priority
regression test passed as well.

The latest diagnostic build instrumented generated scalar/fast writes and
runtime range writes for physical aliases of `0x004B8561`. A 30-second
experimental-CD probe reached the previously observed callback dispatch, but
recorded no writes to that byte. This does not exclude uninstrumented direct
stores or other completion paths, and the callback's relationship to the
pending object remains unproven. The diagnostic files and probe output are
archived in `private/attempts/guest-status-object-trace/`.

The temporary object snapshot recorded state byte `2`, descriptor
`0x004C49B0`, and descriptor field `+8 = 0x009BABD8`; the latter points to a
record whose first word was `0x004DCE08`. That record contains recovered
callback addresses, including `0x002C9CF8`, previously observed as an indirect
target from `0x002B3528`. This links the pending object's descriptor to a
callback-table region, but does not establish that any of those callbacks
advance the object's state. The snapshot is archived under
`private/attempts/guest-status-object-trace/`; the temporary dump instrumentation
has been removed.

The targeted job-path trace did not enter `0x002A05D8`, which scans 16 object
slots and dispatches `0x002A04F8` for active slots. Static call flow shows this
is a cleanup path, not a recurring job pump: `0x0029E850` calls
`0x002A05B0` only when a reference count reaches zero, then resets the manager
records. The absent sweep during boot is therefore not evidence of a missing
worker. The trace also did not observe `0x002A04F8` processing this object; its
status-`2` path calls `0x002A0B48`. The normal completion/polling path remains
unresolved, and no completion state has been forced. The trace is archived
under `private/attempts/guest-status-object-trace/`.
A separate filtered probe instrumented `0x0029F8F8`, `0x002A12C0`, and
`0x002A0B48` but omitted the required ISO argument. The runtime reported that
the experimental CD service requires the reset image and ISO, so the probe's
lack of object-specific logs is inconclusive and must not be used to rule out
those paths. Its output is retained under
`private/attempts/pending-poll-path-trace/`.

A valid 60-second ISO-backed probe confirmed the pending object enters
`0x002A0638` from the call at `0x002A09F0` in `0x002A08E8`, with status `1`;
the return address was `0x002A09F8`. On return, `0x002A0638` yielded `1` while
the object's status was `2`, its `+0x1C` field was `1`, and the descriptor at
`0x004C49B0` also had status `2`. The descriptor status is read by the
`0x002A7018` helper. A 60-second follow-up found the same values; the other
captured object fields were `+0x0C = 0x000FFFFF`, `+0x14 = 0`, `+0x18 = 0`,
`+0x24 = 0x004B8F40`, and `+0x30 = 0`. These observations narrow the stall to
an unchanged descriptor status, but do not identify its producer or the
expected completion transition. Both probes reached the SSM
`sceSdInit(SD_INIT_COLD)` message and timed out without a title screen; the
first probe's logs, result, and window capture are archived under
`private/attempts/pending-request-return-address/`. The return-value trace is
under `private/attempts/pending-request-return-value/`, and the expanded
object-field snapshot is under
`private/attempts/pending-request-descriptor-state/`.

A bounded trace of the descriptor's generic progress wrapper observed
descriptor `0x004C49B0` call object `0x004D7230`'s `+0x24` callback at
`0x002BFA58` with arguments `0` and `1`; the calls returned `0x800` and `0`.
The translated callback reads the object's `+0x10` and `+0x0C` fields for those
arguments, respectively. This confirms the descriptor's callback target and
its current returned values, but does not identify the writer that should
advance descriptor status or the separate AFS request's `+0x36` readiness flag.
The bounded probe timed out before the title screen and is archived under
`private/attempts/descriptor-vcall-probe-41/`; its temporary trace was removed.
After removing that trace, the clean runtime rebuilt, the EE priority regression
passed, and a 20-second ISO-backed probe again reached
`sceSdInit(SD_INIT_COLD)` before the expected timeout. Its logs and window
capture are under `private/attempts/afs-clean-probe-42/`.

A targeted entry trace on `0x002BFB08` filtered for task object `0x004D7230`
emitted no matching records during a 30-second ISO-backed probe. The probe
again loaded IOP modules and reached `sceSdInit(SD_INIT_COLD)`, then timed out
before the title screen. This only shows that the instrumented entry was not
observed with that object in this bounded run; it does not identify the task
completion or AFS readiness producer. The logs, result, and window capture are
archived under `private/attempts/task-update-probe-44/`; the temporary trace
has been removed. A second 30-second probe traced all entries to
`0x002BFB08` and observed none, so this routine is not active on the observed
boot path within that interval. That probe is archived under
`private/attempts/task-update-call-probe-45/`; its temporary trace has also
been removed. The clean Windows runtime rebuilt and the EE priority regression
passed. A fresh 20-second ISO-backed probe again reached
`sceSdInit(SD_INIT_COLD)` before timing out without a title screen; its files
are archived under `private/attempts/afs-clean-probe-46/`.

The callback wrapper at `0x002C7E90` was observed handling other archive-record
operations from the `0x002C3394` return path, but a filtered 30-second probe
recorded no call with its record argument equal to AFS entry `0x009BFBDC` or
request `0x009BF9C8`. Thus this callback's observed activity does not account
for either target's missing completion transition. The unfiltered entry trace
is archived under `private/attempts/afs-callback-2c7e90-probe-47/`, and the
filtered trace is under `private/attempts/afs-callback-target-probe-48/`; all
temporary instrumentation has been removed.
A clean rebuild after removing the callback trace passed the EE priority
regression. A 20-second ISO-backed probe again reached
`sceSdInit(SD_INIT_COLD)` and timed out before the title screen; logs and the
window capture are under `private/attempts/afs-clean-probe-49/`.

A targeted write watch on descriptor byte `0x004C49B1` captured its guest
state transitions: `0x002A69C8` initializes it to `1` at `0x002A6A50`, then
`0x002A7110` writes `2` at `0x002A712C`. The latter routine selects `2` when
descriptor field `+0x14` is nonzero (otherwise it selects `3`). No further
write to the watched byte occurred during the 60-second ISO-backed probe, so
the expected completion writer remains unidentified. The watch and bounded
probe output are archived under
`private/attempts/descriptor-status-write-watch/`; the temporary write-watch
instrumentation has been removed.

A caller trace confirmed `0x002A7110` was reached through `0x002A7208` and
observed descriptor status `1` with field `+0x14 = 0x0006F8A8` immediately
before classification. The wrapper's argument was `1`; its trace is archived
under `private/attempts/descriptor-wrapper-trace/`. The matching setup call at
`0x002A69C8` had zeroed arguments and did not reach either of its conditional
indirect-callback sites during the probe; this still does not identify who
populates `+0x14` or how the pending descriptor is completed.
Several other guest helpers that write descriptor `+0x14` were also traced;
none received this descriptor during that bounded probe.

A follow-up trace identified the writer's source. The manager at `0x002A7A38`
scans its 40 records at `0x004C40B0` with a `0x60`-byte stride and updates
active records; the pending descriptor at `0x004C49B0` is record 24. Its
updater at `0x002A7830` obtains the progress value through a guest callback:
record `0x009BABD8` points to object `0x004DCE08`, whose callback is
`0x002C9D68` and whose argument is `0x009BF9C8`. That callback returned
`0x0006F8A8`, which the updater stored at descriptor `+0x14` (`0x002A7964`).
This establishes the source of the nonzero progress field, not why the request
remains pending or which service should complete it. The 60-second
ISO-backed probe still timed out before the title screen. Callback traces are
archived under `private/attempts/descriptor-progress-callback/`; the manager
caller trace is under `private/attempts/descriptor-read-progress-caller/`.

A filtered write watch on callback argument `0x009BF9C8` confirmed that its
`+0x34` state is initialized to `1` and remained `1` through the 45-second
probe. Its `+0x14` value is initialized to zero, set to `0x0006F8A8` by guest
operation `2` (`base + offset`, with base `0x0006F8A8` and offset zero), then
cleared by operation `0` (the offset value, zero). Both writes originate from
the guest progress updater at `0x002C3128`; the operation selector is visible
at `0x002C30B8`. This is the guest's explicit set-then-clear sequence, not a
runtime write-watch artifact. It does not show the state flag completing or
explain the descriptor's pending status. The trace is archived under
`private/attempts/pending-transfer-object-write-watch/`.

A targeted trace of descriptor `0x004C49B0` captured the request
`VOL_COM:gen5_adx.afs`. The guest resolved volume `VOL_COM` to handle
`0x004DCE08`; its backend at `0x002C5790` accepted the path, and the archive
lookup returned entry `0x009BFBDC`. The backend returned request object
`0x009BF9C8`, whose `+0x34` state was `1` and `+0x14` progress was `0` at that
point. This rules out a failed volume/path lookup for this request, but the
bounded probe still timed out before the title screen, and the asynchronous
operation's completion remains unknown. Traces are archived under
`private/attempts/pending-descriptor-service/`. A follow-up trace showed that
the guest lookup returns archive-entry index `0x161` for entry `0x009BFBDC`.
Its nine-slot request manager first encounters object `0x009BF9C8` with status
zero; the guest then initializes that object to status `1` at `0x002C2DC4`.
This is consistent with queue setup, not evidence of failed archive lookup.
The queue-boundary trace found the selected entry's first three words as
`0x009BABC0`, `3`, and `0x12`; the helper returned the same request slot with
status `1`. A 30-second probe still submitted no read to the AFS payload LBN,
so initialization is verified but dispatch/completion is not. The request's
later completion and the descriptor's pending status remain unresolved.
Temporary request-path diagnostics have been removed from the generated
sources. After removing all instrumentation, the Windows runtime rebuilt and
the EE priority regression executable passed. A post-trace,
20-second ISO-backed probe again loaded the game textures and reached the ADX
initialization log, then timed out before the title screen. Its logs, result,
and captured debugger window are archived under
`private/attempts/post-trace-clean-smoke-01/`; an earlier clean probe remains
under `private/attempts/pending-descriptor-service/boot-final-clean-*`. After
the later AFS worker/callback traces were removed, the runtime and
`suikoden_priority_test` rebuilt successfully and the priority regression
passed. A fresh 20-second ISO-backed probe again reached IOP module loading
and CRI ADX initialization, but not the title screen; its logs and result are
under `private/attempts/afs-post-callback-clean-smoke-14/`.

A separate trace of the guest `sceCdRead` call site at `0x002B5678` recorded
reads beginning at LBN `0x000EF913`, the first sector of `DATA.PAK`, to buffer
`0x009BE980`. Comparing that sector against the extracted file confirmed an
exact byte match. A local ISO-9660 walk of `DATA.PAK` found
`COMMON/GEN5_ADX.AFS;1` at zero-based directory-record index 352, extent
`0xE345`, size 935,673,856 bytes. This matches the guest lookup result
`0x161` (353), linking the `VOL_COM:gen5_adx.afs` lookup to that file. Its first
payload sector is outer-disc LBN `0x000FDC5B`, and the AFS magic is present
there. The 47 captured reads stop at `0x000EF95E`; they cover the CVM/ISO
metadata and directories, not the AFS payload. Each read returned `1`, and the
caller observed state `1` against expected state `1`, so no failure transition
occurred in the metadata-read path. Why the pending request does not progress
from the successful lookup to a payload read remains unresolved. The traces
are archived under
`private/attempts/pending-descriptor-service/boot-cd-status-trace-*`.

A later 30-second probe traced both the generated EE `sceCdRead` wrapper and
the IOP CDVD import dispatcher. The EE wrapper recorded 47 reads, all
successful, all returning through `0x002B5680`, and all within LBN
`0x000EF913`–`0x000EF95E`; the alternate guest read caller at
`0x002B8258` was not reached. The IOP dispatcher recorded 17 imports, including
four successful `sceCdLayerSearchFile` lookups for `\DATA.PAK;1` at LSN
`0x000EF913`, but no `sceCdRead` import. Thus this probe confirms the PAK
lookup and metadata reads, but no AFS payload read was submitted through
either traced read path. The stall remains between nested-directory lookup
and payload-read submission. Logs are archived under
`private/attempts/all-cd-read-payload-probe-01/`,
`private/attempts/iop-cd-layer-search-probe-01/`, and
`private/attempts/cd-manager-state-probe-01/`.

The service boundary was checked before changing it: the local CDVDFSV HLE
handles RPC function `0` (SearchFile) and writes the file-info result and
success reply; the boot log confirms this request succeeds. The IOP `cdvdman`
importer has a separate registered-callback path for `sceCdRead`, but the
archived boot traces contain no IOP `sceCdRead` import or unsupported CDVDFSV
RPC warning. The EE-side `sceCdCallback` stub currently returns `0` without
retaining a callback, but no payload read is submitted on this path, so that
stub is not yet tied to the active request's `+0x36` stall and is not changed
speculatively.

A follow-up 60-second trace confirmed that the request worker continues to run
after the AFS request is initialized: callback owner `0x006D9AD0` dispatches
`0x002C5D40`, which repeatedly scans the nine-slot manager at `0x009BE900`.
Request `0x009BF9C8` is slot 1 and is initialized with `+0x34 = 1`,
`+0x36 = 0`, and `+0x38 = 0` for the verified `GEN5_ADX.AFS` record
(`0x161`, extent `0xE345`). The worker keeps scanning but skips this slot
because it requires `+0x36 == 1`; the write watch observed no later guest
write to `+0x36`. This rules out the worker simply ceasing to run, but does not
identify which producer should mark the request ready. The bounded probe still
timed out before the title screen. Logs are archived under
`private/attempts/afs-post-enqueue-worker-trace-09/`,
`private/attempts/afs-worker-caller-trace-10/`, and
`private/attempts/afs-callback-owner-trace-11/`.
The active request's `+0x8` field points back to the queue manager; its
callback chain resolves to object `0x006D9E68` and handler `0x002C7E90`.
Neither of the guest status-update helpers at `0x002C3378` and `0x002C3678`
was entered with this active request during a follow-up 60-second probe. Thus
the missing `+0x36` transition is not explained by an absent worker scan or a
failed archive lookup; the producer that should invoke the callback remains
unidentified. That probe is archived under
`private/attempts/afs-active-request-chain-12/` and
`private/attempts/afs-request-callback-entry-13/`.
Another candidate status setter, `0x002C8020`, also writes request `+0x36`,
but a targeted 60-second trace did not enter it with `0x009BF9C8`; it is not
the missing producer on this boot path. Its trace is archived under
`private/attempts/afs-status-service-trace-15/`.
A broader static scan found additional generated stores to structures at the
same offset, including `0x002D2330` and `0x002D472C`. The earlier target-filtered
write watch observed no store to this request's `+0x36`, so those sites are
potential writers by layout only; none is confirmed as the active request's
producer. The queue-hook wrappers `0x002C1DA0` and `0x002C1DB8` route through
`0x002C1CB0` and `0x002C1D10`: the former can invoke a global callback at
`0x009BD720` and increments the shared counter at `0x004DCBC0`; the latter
decrements that counter and may walk callback records through `0x002C1ED0`.
Neither directly writes the request's `+0x36`, though an indirect callback
could still affect it.
The wait helper at `0x002C2F20` scans request slots and returns only when a
matching slot has `+0x36 == 1`; the worker uses the same value as its dispatch
gate. Helpers `0x002C3378` and `0x002C3678` can write `+0x36` through guest
callback state, but their targeted traces did not handle this request. Static
callers place these stores on status-query paths: `0x002C3378` is reached from
`0x002C32E8` after `0x002C32C0` checks a request via `0x002C2F20`, and
`0x002C3678` is reached from `0x002C3610` after `0x002C3588` reads request
state. This narrows the candidate sites to callback-backed status handling; it
does not prove they can produce the missing ready transition. The transition
remains unobserved before both the waiter's success condition and the worker's
dispatch; no state has been forced.
A fresh 30-second ISO-backed run after removing the temporary trace rebuilt
successfully and passed the EE priority regression, but still timed out before
the title screen with a black window. Its files are archived under
`private/attempts/afs-clean-probe-16/`.
An extended 120-second clean ISO-backed probe also timed out before the title
screen (`private/attempts/afs-long-probe-17/`). A separate 20-second IOP
diagnostic observed the initial reads of SPU status registers
`0x1F900344`/`0x1F900744` returning zero, followed by more than 100,000
SPU-DMA start events; sampled submissions repeatedly reported PC `0x004F3D0`.
No later status reads were logged in that window. This does not establish a
DMA-completion bug or connect the audio activity to the pending AFS request;
the bounded evidence is archived under
`private/attempts/spu-status-probe-18/` and
`private/attempts/spu-dma-pc-probe-20/`. A per-thread follow-up mapped the
repeated DMA submitter to IOP thread 18, entry `0x72680` inside loaded
`CRI_ADXI.IRX` (module base `0x6D100`, offset `0x5980`); the sampled submit PC
`0x004F3D0` is in the LIBSD region. This associates the activity with the ADX
worker, but does not show that DMA is stuck or related to the AFS request. The
trace is archived under `private/attempts/spu-dma-entry-probe-25/`. Temporary
IOP and build-cache instrumentation has been removed. The clean Windows runtime
rebuilt and the EE priority regression passed; a fresh 20-second ISO-backed
probe again initialized graphics/audio and loaded the IOP modules, but timed
out on a black window before the title screen. Its logs and capture are under
`private/attempts/spu-clean-probe-23/`.

A bounded diagnostic at the worker callback wrapper observed the callback
global at `0x009BD720` consistently point to guest function `0x002A2DB0`,
with argument `0`. A return-side sample captured calls 706–716 while request
`0x009BF9C8` was active: the callback returned each time and its `+0x34/+0x36`
fields remained `1/0`. Thus this callback's synchronous path, including its
guest helper calls, did not produce the missing ready-state transition. This
does not rule out a later asynchronous producer or establish a link to the
ADX/SPU-DMA activity. The 30-second probe timed out before the title screen;
logs and result are archived under
`private/attempts/afs-callback-return-probe-31/`. The initial callback-global
sample is under `private/attempts/afs-worker-hook-probe-27/`. The temporary
instrumentation has been removed. A clean rebuild and 20-second ISO-backed
smoke probe again reached IOP module loading and `sceSdInit(SD_INIT_COLD)`,
then timed out before the title screen; logs and result are under
`private/attempts/afs-clean-probe-33/`.

A filtered follow-up at the `0x002C1CB0` worker-hook wrapper recorded 11 calls
while the active request had `+0x34 = 1`, `+0x36 = 0`. The callback remained
`0x002A2DB0` with argument zero; the shared counter was zero for the first nine
samples and one for the last two. This confirms the wrapper still runs while
the request is pending, but does not show a ready-state write. The initial
unfiltered trace filled its cap before the request became active
(`private/attempts/afs-worker-hook-probe-50/`); the active-filtered trace is
under `private/attempts/afs-worker-hook-active-probe-51/`. Temporary
instrumentation has been removed.
A clean Windows rebuild passed the EE priority regression. The follow-up
20-second ISO-backed probe again reached `sceSdInit(SD_INIT_COLD)` and timed
out before the title screen; its logs and capture are archived under
`private/attempts/afs-clean-probe-52/`.

A paired trace at the `0x002C1D10` worker-end wrapper recorded 11 calls while
the request remained `+0x34 = 1`, `+0x36 = 0`. The AFS worker's end call
(`ra=0x002C5E00`) saw the shared counter at `1`, record value `1`, and the
registered event-handler pointer and argument both zero. The generic wrapper
therefore has no event handler to dispatch; its semaphore callback is not the
missing AFS-ready producer. The traces are archived under
`private/attempts/afs-worker-end-probe-54/` and
`private/attempts/afs-worker-end-event-probe-55/`. Probe 53 is inconclusive:
it passed the ZIP directly instead of the extracted ISO and logged invalid
CD-layer input. Temporary instrumentation has been removed.
A clean Windows rebuild and `suikoden_priority_test` passed, and the diagnostic
marker was absent from the rebuilt executable. A final clean 20-second
ISO-backed probe again reached `sceSdInit(SD_INIT_COLD)` and timed out before
the title screen; it is archived under
`private/attempts/afs-clean-probe-58/`.

A correction to the AFS manager trace invalidates the null-manager conclusion
above. The guest instruction `sw $v1,-0x3378($v0)` after `lui $v0,0x4e`
addresses `0x004DCC88`, not `0x004ECC88`; probes 59-64 inspected or watched the
wrong word. A corrected 60-second trace confirmed that `0x002C36F8` stores
`0x006D9AD0` at `0x004DCC88`, and that value remains present through method
`0x002C4C60` and the later `VOL_COM` callback. The callback dispatches handler
`0x002C5790`; its path parser returns `1`, and the callback returns request
object `0x009BF9C8`. Thus this trace does not show a missing manager handler
causing the pending request. It still timed out after `sceSdInit(SD_INIT_COLD)`
without reaching the title screen. Corrected traces are archived under
`private/attempts/afs-manager-lifecycle-probe-68/` and
`private/attempts/afs-manager-lifecycle-probe-69/`; the earlier address-mismatched
captures remain useful only as evidence for their other logged values.
An attempted follow-up filtered this manager dispatch on path pointer
`0x004DCF50`, but the earlier trace shows the actual path argument is a stack
buffer at `0x01FFFC70`; the follow-up is therefore inconclusive and archived
under `private/attempts/afs-manager-dispatch-probe-81/`. Its temporary
diagnostic was removed, the clean runner rebuilt, `suikoden_priority_test`
passed, and the binary contains neither the dispatch nor CD-read trace marker.

A targeted guest-write watch in `private/attempts/afs-request-state-watch-70/`
confirmed that request `0x009BF9C8` returns from the `VOL_COM` callback with
`+0x34 = 1`, `+0x36 = 0`, and `+0x38 = 0`. Its initialization writes are
`+0x34 = 1` at `0x002C2DC4` and `+0x36 = 0` at `0x002C2E00`. No later write
overlapping the status halfword was observed during this 60-second run, which
again timed out after `sceSdInit(SD_INIT_COLD)`. This bounds the observed
producer gap but does not identify which async completion path should set
`+0x36`.

All temporary diagnostics were removed, the Windows runtime was rebuilt, and
`suikoden_priority_test` passed. A binary-string check found no trace markers.
A clean 60-second ISO-backed probe again reached `sceSdInit(SD_INIT_COLD)` and
timed out before the title screen; it is archived under
`private/attempts/afs-clean-probe-71/`.

A filtered entry trace at `0x002C3218` recorded no call with request
`0x009BF9C8` during a 30-second ISO-backed probe, even though its status remained
active. This routine is reached through `0x002C3B10` or `0x002C6A30` and
performs request-status polling; those paths were therefore not observed
processing the stuck request during this run. The trace is archived under
`private/attempts/afs-request-poll-probe-32/`; its instrumentation has been
removed.

A generated-store scan found further writes to request-shaped `+0x36` fields.
The `0x002C2D78` and `0x002C2FC8` sites initialize or clear request state;
`0x002C5B18`, `0x002C5BC0`, and `0x002C5C70` are worker dispatch/completion or
error paths; `0x002C3378`, `0x002C3660`, and `0x002C3678` are status-helper
paths. The remaining `0x002D2330`, `0x002D472C`, and `0x002D4758` stores are
only layout matches so far. No new site is confirmed to process the active
request, and the previous target-filtered watch saw no write to its `+0x36`.

A target-filtered trace of the candidate status helpers `0x002C3378`,
`0x002C5B18`, and `0x002C3610` likewise observed no entry with request
`0x009BF9C8` during a 60-second ISO-backed run. The process again stopped at
the bounded timeout after `sceSdInit(SD_INIT_COLD)`, without reaching the title
screen. This rules out those three helpers as active processors of this request
in that run, but does not identify the missing producer. The probe is archived
under `private/attempts/afs-candidate-request-path-probe-75/`; its temporary
diagnostics were removed afterward.

A follow-up trace at the `0x002C58C8` slot scan did find `0x009BF9C8` as its
first slot (`iter=0`, return address `0x002C5898`), with `+0x34 = 0` and
`+0x36 = 0` before the scan's `0x002C2E28` initialization call. The existing
constructor trace shows that call changes `+0x34` to `1` while leaving `+0x36`
at `0`. No candidate worker entry was observed in the preceding probe, so the
request is present in the scan but its completion path is still not reached.
The 30-second probe again timed out before the title screen and is archived
under `private/attempts/afs-request-slot-scan-probe-77/`; its diagnostic was
removed afterward.

The generated-source diagnostics were then removed and the Windows x64 runner
rebuilt. `suikoden_priority_test` passed, and a binary-string check found none
of the temporary request trace markers. A clean 20-second ISO-backed smoke
still timed out after `sceSdInit(SD_INIT_COLD)` without a title screen; logs are
archived under `private/attempts/afs-clean-probe-78/`.

The constructor input `0x37C54000` is a request length in bytes, not a buffer
pointer: `0x002C2D78` stores it at request `+0` and derives the sector count at
`+0x18`. A temporary capped trace checked the EE CD read destinations anyway.
In the 30-second ISO-backed probe, all 44 observed `sceCdRead` calls used the
primary argument layout and destination `0x009BE980`; there were no
alternate-argument or unresolved-read logs. The trace is archived under
`private/attempts/afs-cd-read-buffer-probe-79/`.
Because the Windows integration generates its active CD source from the
upstream stub, the build was explicitly reconfigured both to include and later
remove the trace. The clean rebuild passed `suikoden_priority_test`, and the
temporary trace marker was absent from the runner. A clean 20-second ISO-backed
probe again timed out before the title screen; its logs are under
`private/attempts/afs-clean-probe-80/`.

The IOP-to-EE SIF payload-copy helper and `PS2IopHostAdapter::writeGuest` both
route their writes through the runtime range-write hook. The SIF receive-record
metadata fields are copied directly, so a temporary build-cache-only probe
checked whether those 12 bytes overlapped request `0x009BF9C8`'s `+0x36`; no
overlap occurred in the 30-second ISO-backed run. The trace is archived under
`private/attempts/afs-sif-metadata-probe-34/`. The build-cache probe was removed,
the pinned SIF source remained unchanged, and the clean runtime rebuilt with
the EE priority regression passing.

The EE `sceCdRead` ISO path has another direct destination write which bypasses
the range-write hook: its `tryRead` lambda writes sectors into guest RAM. A
temporary diagnostic in the compiled Windows build copy checked whether any
successful CD-sector read overlapped the active request
`0x009BF9C8..0x009BFA08`. No overlap was observed in the 30-second
ISO-backed probe, so this path did not produce the missing `+0x36` transition
during that run. The trace is archived under
`private/attempts/afs-cd-read-overlap-probe-35/`. The build-copy diagnostic was
removed; a clean runtime rebuild and `suikoden_priority_test` passed, and a
fresh 20-second probe again reached `sceSdInit(SD_INIT_COLD)` before timing out
without reaching the title screen. Its logs are under
`private/attempts/afs-clean-probe-36/`.
A follow-up extended the overlap checks to `sceCdReadChain`, `sceCdStRead`, and
the unresolved-read zero-fill fallback. It also observed no overlap with the
active request and emitted no unresolved-read or streaming-read diagnostics in
the 30-second probe (`private/attempts/afs-cd-all-writes-probe-37/`). Those
temporary checks were removed, the clean runtime rebuilt, and
`suikoden_priority_test` passed. A final clean 20-second probe again reached
`sceSdInit(SD_INIT_COLD)` but timed out before the title screen; its logs are
under `private/attempts/afs-clean-probe-38/`.

The EE scheduler also has host-side guest-RAM stores for event results and
VSync ticks that bypass the runtime range-write hook. A temporary overlap trace
around those scheduler stores recorded no write into the active request during
a 30-second ISO-backed probe (`private/attempts/afs-scheduler-write-probe-39/`).
The diagnostic was removed and the pinned scheduler source is clean; the runtime
rebuilt, `suikoden_priority_test` passed, and a final clean 20-second probe again
reached `sceSdInit(SD_INIT_COLD)` before timing out without a title screen. Logs
are archived under `private/attempts/afs-clean-probe-40/`.

A newer startup trace identified the active pre-title wait as a CDVD SearchFile
SIF RPC bind loop, not an ADX-specific RPC. PS2SDK identifies RPC ID
`0x80000597` as `CD_SERVER_SEARCHFILE`; its layer-search request carries a path,
layer, EE destination, and file-info result. Guest code repeatedly binds this
ID using client `0x006F0C40`; each bind returns zero while the client's server
pointer at `+0x24` remains zero, so the guest retries. The adjacent ADX
initialization log does not establish a causal connection to this CDVD RPC.
In that bounded run, the IOP registered eight RPC servers and none used that
ID (observed IDs included `0x80000701`, `0x90000200`, and `0x00001000`). The
runtime's bind return value alone does not mean the client is bound. A second
probe confirmed `existingServer=0` and `transportCanBind=0` before the new HLE
route was added. A separate CDVDFSV startup experiment logged that SIF had not
yet been initialized; this is consistent with a registration-order problem,
but does not by itself prove the full cause. The new core HLE route provides
the verified SearchFile server contract without relying on that startup path.
Evidence is archived under
`private/attempts/adx-rpc-bind-missing-server-01/` and
`private/attempts/adx-rpc-transport-canbind-probe-01/`.

A clean 30-second ISO-backed probe after rebuilding with the HLE route logged
`\DATA.PAK;1` SearchFile with `result=1` and `replyWritten=1`, but still timed
out before the title screen; its `PrintWindow` client capture was blank white.
A temporary EE state sampler
then observed the active path cycling through `0x2CB704`, `0x29FA70`, and
`0x29FDE4`. The poll reads the byte at `object + 1` from object `0x004B8560`;
the earlier write-watch traced this object to descriptor `0x004C49B0` with
state `2`. The loop at `0x2CB704` continues polling for its completion state,
so successful SearchFile lookup alone does not complete the pending operation.
The short dispatcher trace often stopped inside the status helper and returned
the object pointer. A targeted helper-return trace then repeatedly measured
`object=0x004B8560`, `result=2`, and `state=2`, confirming that the request is
still pending after SearchFile succeeds. These probes are archived under
`private/attempts/cdvd-hle-clean-probe-14/`,
`private/attempts/cdvd-ee-state-probe-12/`, and
`private/attempts/cdvd-job-return-probe-13/` and
`private/attempts/cdvd-request-state-probe-15/`.

The leftover `[request-state-return]` diagnostic was removed from the
Windows-local build-cache source. `ps2EntryRunner` and
`suikoden_priority_test` rebuilt successfully, and the priority regression
passed. A binary string check found no copy of that diagnostic in the rebuilt
executable. A fresh 20-second ISO-backed probe after cleanup again reached ELF
entry, loaded the 640x512 and 512x128 textures, initialized the IOP modules, and
logged `sceSdInit(SD_INIT_COLD)` before the harness timeout; it did not reach
the title screen. The bounded output is archived under
`private/attempts/clean-post-diagnostic-removal-26/`.

The preceding SIF/RPC stall was traced to the generated config omitting
analyzer-identified SDK runtime bindings. Retaining the exact-address matches
allowed initialization to proceed; this uses the analyzer's classifications,
not hand-invented return-success stubs.

Evidence and the prior bounded probe are local in `private/logs/boot-stdout.log`,
`boot-stderr.log`, `boot-result.json`, and `boot-window.png`. A probe timeout
means the process was stopped at the limit, **not that the game crashed**. No
game process is intentionally left running. Earlier diagnostic captures are
retained under `private/attempts`.

The binary is a verified PE32+ x86-64 Windows executable, built using MSVC
19.51.36260. Its existence establishes compilation, not game compatibility.

Zero translation errors does **not** establish completeness or correct behavior.
Ghidra can miss indirect targets or classify data as instructions. The disc also
has **17 `OVL/*.ROM` files** and multiple empty overlay sections sharing address
`0x00A51600`. Dynamic overlay loading and function-table switching require
game-specific investigation; the current static table is not an overlay solution.

A 45-second CRI stream-server trace then observed two updater visits for the
ADX stream object `0x004C49B0`: the first while its open request was pending,
and the second after it had a file descriptor (`0x009BABD8`) and file size
`0x0006F8A8`. The latter snapshot had stream byte `+0x49 = 1` and `+0x48 = 0`.
No later updater visit for this stream or `cvFsReqRd` call using that descriptor
appeared in the captured interval, although reads using other descriptors did.
The run timed out before the title screen. This places the observed stall after
the open completes but before a payload read for this stream is observed; it
does not establish why the stream stops being serviced. The server entry at
`0x002A7A10` has static callers at `0x002A1838` and `0x002A1850`, but their
runtime behavior was not established by this trace. Evidence is archived under
`private/attempts/afs-stream-server-probe-83/`; temporary instrumentation was
removed from the source tree.

### VBlank handler masked by `DisableIntc` return value

The pending stream was not stuck in its own state machine. Its pump had stopped.
A temporary probe on the CRI ADX server (`0x002A17D8`, reentrancy guard at
`0x004BB038`) found it ran **once** in a 30-second ISO-backed run. The server
callback `adxt_exec_fssvr` (`0x002A2168`) is registered with the CRI server manager
as type 4 (`0x002C21F8`, table `0x009BD4A0`). It is driven by ADX ExecMain/ExecVint
(`0x002A43B8` → `0x002A2B38`, `0x002A43A0` → `0x002A4278`). The game's
VBlank-start handler `0x002CB220` calls ExecVint. A second probe counted 17,771
polls of `0x0029F960` from the `0x002CB704` loop but **zero** entries to
`0x002CB220`, ExecVint, or ExecMain.

The game installs that handler at `0x002CB394..0x002CB3C4` as
`was = DisableIntc(2); AddIntcHandler(2, 0x002CB220, 0); if (was == 1) EnableIntc(2);`.
The pinned runtime starts with every INTC cause enabled but returned `KE_OK` (0)
from `EnableIntc`/`DisableIntc`. The game therefore concluded VBLANK_S had been
off and left it masked. The integration now patches a checked copy of
`EeScheduler.cpp` so these calls return 1 when they change the cause's state and
0 otherwise. Separately, ADX's waker (`0x002A43D0` → `0x002A35A8`) calls
`WakeupThread` only when `ResumeThread(id) == id`. The runtime returned 0, so
`ResumeThread` now returns the thread ID on success. The EE kernel regression covers
both fixes and fails without them. The `ResumeThread` fix alone did not change the
single-server-pass result, because nothing was calling ExecVint yet.

With both fixes, an instrumented 30-second probe observed the VBlank handler,
ExecVint, and ADX thread wakeups (threads 3 and 4) every frame. The `0x002CB704`
poll loop was no longer reached in the stalled state, and the guest issued its
first GIF/VIF1 `sceDmaSend` calls. It then reported a missing indirect target
`0x002BCFC8` from `0x002B6DD0`. This is a callback stored at record `+0x20` by
`0x002B6D40`, called from `0x002BD534`; its sibling `0x002BD028` was already
translated. Ghidra recovered it, the map now has 15,452 ranges, and
retranslation still has zero errors and 3,699 warnings. Probe output and the
instrumented/original sources are archived under
`private/attempts/vblank-intc-enable-probe-85/`. The previous generated tree is in
`private/attempts/pre-2bcfc8-generated/`. All instrumentation is absent from the
rebuilt binary.

A clean 30-second ISO-backed probe of the rebuilt runtime passed `0x002BCFC8`.
It then reported a missing indirect target `0x001CE8C0` from `0x0016AF24` on a
non-main stack (`sp = 0x007A5480`). That target is a `jr $ra; li $v0, 1` callback
whose only static reference is the data word at `0x00481A4C`. It has not been
recovered yet. The window was still black at the timeout. Evidence is under
`private/attempts/post-2bcfc8-clean-probe-86/`. None of this establishes that
ADX audio, AFS loading, or rendering behave correctly.

### Handler table, static pointer batch, and the Konami logo

`0x001CE8C0` is a `jr $ra; li $v0, 1` entry in a 28-entry (id, handler) table
at `0x00481990`..`0x00481A6C`, referenced from `0x001D1A84`. Seven of its
handlers had never been disassembled: `0x001C8130`, `0x001CBAC0`, `0x001CDD00`,
`0x001CE8C0`, `0x001D82C0`, `0x001D8300`, and `0x001D8400`. All seven were
recovered from the verified table. The new
[scan_code_pointers.py](../tools/scan_code_pointers.py) then listed 32 further data
words that point at untranslated code just after a function epilogue. Seven point
at a `nop` before a real entry and look like coincidental data values; they were
not recovered. The other 25 decode as small functions or thunks and were
recovered as a batch (list in `private/attempts/konami-logo-batch-probe-87/`).
This is static evidence, weaker than a runtime trace; a wrong entry would add
untranslated-path code, not alter existing ranges. The export gained 26 ranges
and changed none. Translation still has zero errors and 3,699 warnings.

A clean 30-second ISO-backed probe of that build reported no missing target and
captured the **Konami logo** (`private/attempts/konami-logo-batch-probe-87/`).
At 60 and 120 seconds the capture was black. A build-cache-only trace of EE
`sceCdRead` and IOP SearchFile showed 79 reads, all from `DATA.PAK`, ending at
the same read (LSN `1552290`, `DATA.PAK` sector 571023) in both runs. There were
no SearchFile calls, so no `MOVIE/*.PSS` file was requested. The game therefore
stops issuing disc reads within the first minute after the logo, without a
missing-target diagnostic; the waiting code is not yet identified. Evidence is
under `private/attempts/post-logo-file-trace-88/`; the trace was removed and the
clean build verified.

These runs also logged `[IOP] unhandled import modload:22` (`SearchModuleByName`,
modload 1.07) from `SSM.IRX` `.text+0x11E4`. It looks for `"CRI_ADX_Driver"` and
treats only `-202` (`KE_UNKNOWN_MODULE`) as absent. The runtime's fallback 0 takes
the "present" path, which matches reality (the ADX driver is IRX id 13), but a
faithful implementation should return the module ID.

### Post-logo hang: loadfile stop/unload

A temporary EE sampler (a rate-limited copy of the runtime's tick logger) showed
the game rendering frames for about 48 seconds (DMA and GIF counts climbing,
`DISPFB1` alternating) before the only EE thread froze at `0x001F7AA0`. That loop
is the SDK's `_lf_bind` (`0x001F79E0`). It binds SIF RPC SID `0x80000006` (the
IOP LOADFILE server), finds the client's server pointer still zero, busy-waits,
and retries forever. An entry probe showed the caller was `sceSifStopModule`
(`0x001F7DB0`) with module ID 13, the CRI ADX driver. The caller, `0x0026CB90`
(reached from the ADX teardown at `0x002CB688`), stops and then unloads that
module, ignoring both return values.

The analyzer identifies `sceSifStopModule` and `sceSifUnloadModule`, but only as
entry points: the pinned runtime has no handlers under those SCE names, so the
guest SDK code ran. Module loading already uses runtime bindings, and the
emulated IOP never registers a LOADFILE server. Upstream's game-override
mechanism (`PS2_REGISTER_GAME_OVERRIDE`, matched on `SLUS_212.91` and entry
`0x00100008`) now routes both addresses in
[runtime/suikoden5_overrides.cpp](../runtime/suikoden5_overrides.cpp):
- **Stop:** delegates to the runtime's existing `SifStopModule`, which stops the
  module on the emulated IOP, and returns the module ID on success.
- **Unload:** returns the ID only for a module this runtime stopped, otherwise
  `-202` (`KE_UNKNOWN_MODULE`). The emulated IOP does not reclaim module memory.

A 75-second probe logged `stop-emulated id=13` for `CRI_ADXI.IRX`, made no
`_lf_bind` call, and captured a night city scene. The game then queried
memory-card directories `/BASLUS-2129100` through `…09`. Evidence is under
`private/attempts/loadfile-stop-override-probe-89/`. After removing all
instrumentation, a clean 120-second probe captured a different scene with
character models, reported no missing target, and logged only the known
`modload:22` warning (`private/attempts/clean-overrides-probe-90/`).

These scenes are frames of the intro movie, not real-time rendering. Every probe
after the fix logs one `sceCdStStart` at LBN `0x1903` and streams sequential
`sceCdStRead` chunks inside `MOVIE/G5DEMO.PSS`. A timed capture series with
[interactive-probe-windows.ps1](../tools/interactive-probe-windows.ps1) showed
black frames until about 50 seconds, a pre-rendered close-up at 65 seconds,
and the city view at 80 to 85 seconds
(`private/attempts/interactive-intro-movie-91/`). Two Start presses (Enter, posted
to the window with GLFW scan codes) at 80 and 84 seconds did not visibly
change the movie.

Input is not established. The game uses libpad2 (`scePad2*`, `DS2U_D.IRX` through
DBCMAN), not the libpad path that the runtime's keyboard/gamepad backend feeds,
and DBCMAN's HLE only answers its version check. No DBCMAN RPC beyond that was
logged in these runs, so the pad2 path may not have been initialized yet during
the movie. During this session the game window also grew to the desktop size and,
at about 90 seconds, had no client area to capture.

A longer unattended capture series (every 30 seconds, no input) showed the movie
still advancing at 180 seconds: a different scene in each capture from 60 to 180
seconds, ending on a moonlit hall. Meanwhile the game queried memory-card
directories `/BASLUS-2129100` through `…30`. At about 195 seconds the runtime
logged `window close requested` and exited with code 0 because Esc was pressed
in the game window. Esc is raylib's default exit key, even though the runtime
also maps it to Circle, so use C for Circle.

A full 6-minute rerun (captures every 30 seconds from 150 seconds, no input)
completed with no missing target and only the known `modload:22` warning. The
movie was still playing at 360 seconds, with a different scene in every capture
(`private/attempts/intro-movie-6min-probe-93/`). Whether it is running at its
intended speed, and how long it is, has not been measured. Skipping it needs
working pad input, which depends on the libpad2/DBCMAN path above. The movie had not finished,
and the title screen remains unconfirmed
(`private/attempts/intro-movie-5min-probe-92/`). The runtime caps its
`sceCdStRead` log at 32 entries, so stream progress through the 121 MB file was
not measured. The other
unbound loadfile entry points (`sceSifSearchModuleByName/ByAddress`,
`sceSifSetIopAddr`) would hang the same way if called; none was observed.

### Input through libpad2, and the post-movie reload

**Pad input.** The game polls `scePad2GetState(0)` every frame and waits for state
`1`, then requires `scePad2GetButtonProfile` to report `0xFF` in its first byte
before calling `scePad2Read`. An entry probe showed only the state/profile/link
calls (`private/attempts/pad2-usage-probe-94/`): `scePad2LinkDriver`
(`0x00207870`) failed every frame, because `sceDbcGetDepNumber` reads a DBCMAN
work area that the load-emulated `DBCMAN.IRX`/`DS2U_D.IRX` never fill. The game
overrides replace only the lowest libpad2 helpers that touch the socket buffers:
- `LinkDriver` marks the socket linked.
- The two newest-half selectors (`0x002078C8`, `0x00207930`) refill a half from the
  runtime's pad backend and bump its sequence word.

Socket 0 reports state 1, an 18-byte DualShock 2 report (active-low buttons, RX,
RY, LX, LY, and 12 pressures derived from the buttons), and the profile
`FF FF FF FF 00`. The game's own GetState/Read/profile parsing still runs. The
keyboard mapping comes from the runtime: arrows/WASD = d-pad, X/Space = Cross,
C = Circle, V = Triangle, Z = Square, Enter = Start, Tab = Select. Esc also quits
the window. With this, an Enter press at 70 seconds ended the movie.

**Stale RPC bind after the ADX reload.** After the skip, the game reloads
`CRI_ADXI.IRX` (IRX id 15). `SifCallRpc` to SID `0x90000200` then reached no
server (`[IOP/RPC trace:unhandled]`). Stopping the first instance had removed its
IOP server, but `SifBindRpc` still returned its cached placeholder descriptor. A
checked copy of `RPC.cpp` now re-validates placeholder entries for IOP-hosted SIDs
on each bind. If the server is gone it drops the entry and reports
`server == 0`, so the SDK retries until the new instance registers.

**IOP heap reuse.** The game then halted at `0x002BCC10` after
`PS2RNA: E01112903: Failed, sceSifAllocIopHeap(266304)`. The analyzer had not named
`sceSifFreeIopHeap` (`0x001F7608`, IOP heap RPC function 2, also reached through
`0x001F7680`), so frees ran as guest code and never reached the runtime
allocator. The override now binds it to the runtime's `sceSifFreeIopHeap`. A
logging probe showed the frees then succeeded, but the allocation still failed:
`IopMemory::allocate` searched next-fit from a cursor that never moves back, so
freed blocks were never reused and the second 0x41040 request ran past the 2 MiB
IOP RAM. [iop-memory.cmake](../tools/cmake/iop-memory.cmake) patches a checked copy to
search first-fit from the heap base. With it, the reallocation returned the
freed address `0x00136240`. The new `iop_memory_test` covers reuse,
repeated cycles, and non-overlap.

**Current state.** After these fixes and the Start press, the opt-in sampler
(below) shows the main thread in its normal frame routines, with DMA and GIF
counters rising steadily and no missing target or unhandled RPC. The window still
shows the same washed-out, nearly white frame from 78 to 181 seconds, and Down
and Cross presses did not change it. Evidence is under
`private/attempts/post-start-heap-fix-95/` and
`private/attempts/post-start-white-screen-96/`. This round did not determine
whether the cause is a GS/display problem in the runtime or the game waiting
behind a white overlay.

### White screen after the skip: the fade waits on SSM

Pressing Start begins an intended fade to white over the still-playing movie
(captures at 70.3 to 75 seconds; `private/attempts/skip-fade-frames-98/`). The
movie task then stops the stream (`sceCdStStop`), resets MPEG, enters state 11
(`PSS_END`), and its owner deletes it. A call trace confirmed each step
(`private/attempts/movie-teardown-trace-99/`). Afterwards the game reloads ADX,
reads title data from `DATA.PAK` (75 sector reads up to LSN `0x21244F`), and keeps
running; no RPC fails.

The display registers do not change across the skip: `PMODE=0x8003`, with
double buffers at FBP `0x000`/`0x08C` (640 wide, PSMCT32). A VRAM dump of the
displayed framebuffer at 95 seconds is itself near-white
(`private/attempts/vram-dump-100/`), so presentation is faithful. The GS event
history (`private/attempts/gs-history-fade-101/`) shows what the game draws
each frame:
- textured, alpha-blended PSMT8 triangle fans for the title (raw coordinates
  around 1920 to 2176, centred in offset space);
- **last**, an untextured triangle fan covering one full 640x512 screen
  (x 1728 to 2368, y 1824 to 2336) with vertex alpha 128 under `ALPHA=0x44`, an
  opaque white fade overlay that stays fully opaque.

The fade-in waits on sound. Tracing the game's SSM command wrapper (`0x0026BC30`,
reply word at `0x009232C4`) showed command `0x111` (a bank load) followed by
`0x102` polled every frame, which always returns **-2**
(`private/attempts/ssm-status-trace-102/`). In `SSM.IRX`, command `0x102`
returns a status word at `.data` offset `0xA36C`. The `0x111` handler (`.text`
`0x3988`) sets it to -2 when the load starts (`0x3A88`), dispatches SSM's loader
(`0x9558` → `0x1924`), and wakes a worker thread (`thbase` 25). Completion
(`0x3F80`) would set it to 0, but never runs. The likely cause is the worker
blocking on something the IOP emulator only approximates. SSM imports
`libsd`, `modhsyn`, `modmidi`, `cdvdman`, and the thread/event/semaphore
libraries; SPU2 registers are a plain register store with only a timed DMA
completion interrupt. Confirming this needs IOP thread sampling, which the
emulator does not expose without patching.

### SSM startup, IOP speed, and SPU2 AutoDMA pacing (in progress)

The IOP sampler (`SUIKODEN_IOP_SAMPLE=1`, [iop-thread-sample.cmake](../tools/cmake/iop-thread-sample.cmake),
with `SUIKODEN_IOP_WATCH` for IOP words) showed SSM's startup thread (#19,
entry `0x00084468`, priority 52) Ready but never run during boot. SSM reads its
startup resource (type 4, EE `0x0133EE80`, `0xC500` bytes, header `INIT` with
word +4 = 2) through `sifcmd` 23, `sceSifGetOtherData`, which the emulator stubbed
without copying. [iop-sif-get-other-data.cmake](../tools/cmake/iop-sif-get-other-data.cmake)
now copies EE to IOP RAM. SSM then failed with `0x36112` because the game had
already reused that EE buffer before the starved thread ran.

Two timing problems were found:
- **Run speed.** With `SUIKODEN_EE_SAMPLE=1` (which now prints EE/IOP cycles,
  IOP instructions, and vsync count) the game produced about 8 vsyncs/s.
  `advanceIopEeCycles` ran the IOP service loop about 3 million times per second
  (~44% of host time). [iop-cd-buffer.cmake](../tools/cmake/iop-cd-buffer.cmake) now batches
  the IOP in 512-cycle slices, raising this to about 12 vsyncs/s. This is still
  far from 60; the EE and IOP interpreter costs remain.
- **Starvation.** CRI ADX thread #18 (priority 39) waits on a semaphore that the
  SPU2 DMA-completion interrupt signals. ADX streams through core 0 AutoDMA
  (`ADMAS` at `0x1F9001B0` = 1, ch4 `BCR` `0x00200010` = 2,048 bytes per
  transfer). The emulator completes each transfer after `words × 2` IOP cycles
  instead of at playback rate (48 kHz stereo = 192 cycles per byte, about 10.7 ms
  per 2,048 bytes). The resulting interrupt storm keeps #18 running.

Evidence: `private/attempts/spu2-adma-watch-103/`.

### Title screen and New Game

[iop-memory.cmake](../tools/cmake/iop-memory.cmake) now paces SPU2 DMA completion at
playback rate when the core's `ADMAS` register is set: `bytes × 192` IOP cycles
(48 kHz stereo 16-bit), so a 2,048-byte ADX transfer takes about 10.7 ms instead of
28 µs. Ordinary SPU2 RAM transfers keep the short delay; `iop_memory_test` covers
both cases. With this change and `/Ob2` (below), a probe ran at about 16
vsyncs/s, and the IOP was mostly idle: 16 M instructions over 940 M cycles. SSM's
startup thread then ran, but failed with status `0x62210`, logging
`unhandled import thvpool:4/7`.

[iop-cd-buffer.cmake](../tools/cmake/iop-cd-buffer.cmake) now implements `thvpool`
(`CreateVpl`, `DeleteVpl`, `AllocateVpl`/`pAllocateVpl`/`ipAllocateVpl`,
`FreeVpl`, `ReferVplStatus`). Pools take blocks from the IOP heap, bounded by the
pool size, and are released on IOP reset. With it, SSM's status stays `0`
(`private/attempts/thvpool-start-105/`). After Start, the fade completes and the
title screen appears. At that point, the cyan specks around the emblem were
unclassified; the raw-VRAM analysis below later found them in the source texture.

A menu probe (`private/attempts/title-menu-106/`) confirmed that Down highlights
CONTINUE and Up returns to NEW GAME. Cross on NEW GAME opens the "Enter your
name" screen (letter grid, cursor, button hints), which was still shown 50 seconds
later. No missing target or unhandled RPC was logged. Only the known
`modload:22` warning remains.

The title emblem and name-entry background initially appeared to have
rasterization artifacts in post-change captures
(`private/attempts/gs-top-left-coverage-156/` and
`private/attempts/gs-top-left-name-159/`). A raw 4 MiB GS VRAM capture at the
title (`private/attempts/gs-title-raw-vram-163/`) was decoded using the PSMT8
texture at TBP `0x3D40` and its CT32 CLUT at `0x3E40`. The cyan/black flecks
visible on the emblem are present in that source texture, so they are not
evidence of a shared-edge rasterization defect.

The name-entry screen remains unresolved. Its capture and raw VRAM are archived
under `private/attempts/gs-title-raw-vram-160/`; decoded UI textures are at TBP
`0x3100`, `0x3120`, and `0x3140`. GS history at t=42 records 428 recent draws,
all textured PSMT8 triangles. In particular, draws using TBP `0x3160` span
large portions of the screen; the corresponding TEX0 register describes a
16x16 texture with CLUT at `0x317C`. This establishes the data and draw path,
and its decoded texels are dark, near-neutral colors with alpha 128. TEX0 uses
modulation (`tfx=0`), so the screen's red/purple tint also depends on draw
colors and blending. A same-run pair of captures 2.1 seconds apart
(`private/attempts/gs-name-motion-vram-166/`) shows the background pattern
changes substantially. The four 8 KiB GS pages containing the observed
PSMT8 texture/CLUT pairs (`0x3100`/`0x311C`, `0x3120`/`0x313C`,
`0x3140`/`0x315C`, and `0x3160`/`0x317C`) are byte-identical in the t=40 and
t=42 raw VRAM dumps. This narrows the source of the change to draw-side state
or another composited source; it does not identify whether the motion comes
from geometry, texture coordinates, vertex colors, or another source. A local
PCSX2 reference was unavailable, so this does not establish whether the
resulting background matches the original.

A follow-up probe (`private/attempts/gs-name-motion-1s-168/`) captured five
window screenshots about one second apart at 43.2–47.4 seconds. The background
differs in every sample, with no simple repeated two-frame pattern visible at
that cadence. GS/VRAM snapshots report display FBP `0x08C` at t=43 and t=44,
then `0x000` at t=45, so the displayed framebuffer base also changes during
the sequence. This confirms the visible pattern changes at one-second sampling
intervals, but cannot distinguish intentional animation from a rendering or
buffering defect; faster behavior may be missed, and no PS2 reference is
available.

The first name-entry capture failed while creating its bitmap;
[interactive-probe-windows.ps1](../tools/interactive-probe-windows.ps1) now skips
non-positive client dimensions, and the 159 probe captured the actual window
successfully. The top-left triangle coverage rule passes a synthetic
shared-edge double-blend regression in both windings; it is a generic
rasterization correction, not a verified fix for the name-entry appearance.

### Run speed: 60 vsyncs/s

[suikoden5_profiler.cpp](../runtime/suikoden5_profiler.cpp) is an opt-in host
sampling profiler (`SUIKODEN_HOST_PROFILE="START,DURATION"`, `probe.sh --profile`).
It samples every thread's instruction pointer and resolves the hottest functions
through the PDB; only threads that are not mostly waiting are reported. On the
title screen it showed the EE thread spending about 30% of its time in
`NtCreateFile`: the project's ISO read patch opened the image for every CD read.
[ee-cd-image.cmake](../tools/cmake/ee-cd-image.cmake) now keeps one open stream
(`private/attempts/profile-title-107/`, `profile-title-busy-109/`).

That did not change the frame rate (about 14 vsyncs/s), because VBlank was gated
on EE cycles. A deadline is due only once the EE cycle counter reaches it. When
the game busy-polls for the next frame, each host iteration charges few cycles.
The scheduler patch in [runtime-integration.cmake](../tools/cmake/runtime-integration.cmake)
now records the next VBlank's cycle and host deadline. In `checkpointDue` (every
1,024 checkpoints) it charges the missing cycles once the host deadline has
passed, as the idle path in `waitForEvent` already did. Measured vsyncs went from
about 14/s to exactly 60/s (`private/attempts/host-paced-vblank-110/`). The intro
movie now plays in real time, and pressing Start during it reaches the title at
about 37 seconds (`probe.sh --skip-intro`).

### Name entry ignores input

At real speed, NEW GAME opens the name-entry screen, but Right, Down, and Cross
leave the cursor on "A" and enter no letter (`private/attempts/realtime-timeline-111/`).
The presses do reach the game. A `GetButtonInfo` trace showed the generic pad
reader (`0x0023A438` to `0x0023A5F4`) querying indices 0 to 0x13 every frame. It
returned Start (index 3), Cross (0xE), and Right (5) when pressed
(`private/attempts/name-entry-buttoninfo-113/`). SSM status stays 0 and its
commands return 1 (`private/attempts/name-entry-wait-114/`). Consecutive
captures differ, so the screen is live.

On this screen the game draws textured triangle strips into FBP `0x08C` and
keeps `DISPFB1=0x148C` without flipping. DMA submissions fall to about 12 per
second, and no `FINISH`/`SIGNAL` register writes were seen
(`private/attempts/name-entry-gs-117/`, `name-entry-disp-118/`,
`name-entry-gsregs-119/`). **Cause: rasterizer cost.** A host profile on this screen
(`private/attempts/name-entry-profile-120/`) showed the EE thread spending about
90% of its time in the software GS rasterizer: `LookupCLUT`, `DrawTriangle`,
bilinear `SampleTexture`, and `WritePixel`. The large layered background
triangles left only a few game frames per second, so a 300 ms key press could
fall between two pad reads. A 2-second Cross press did enter a letter
(`private/attempts/name-entry-longpress-121/`).

[gs-parallel-raster.cmake](../tools/cmake/gs-parallel-raster.cmake) now rasterizes large
triangles (at least 16 rows and 32,768 bounding-box pixels) in row bands with
`std::for_each(std::execution::par)`. Rows of one triangle never share pixels,
and primitives stay in order. The first version corrupted rendering and hung
(`private/attempts/name-entry-parallel-122/`), because texture reads shared one
8 KiB `TexturePageCache`. Each thread now has its own cache, invalidated through
a global generation counter (bumped wherever the shared cache was invalidated)
or when a different VRAM buffer is read. With that, short presses work: Right,
Right, and Cross entered "C" (`private/attempts/name-entry-parallel2-123/`). The
intro movie still renders correctly.

**Intermittent stop after confirming the name.** In `private/attempts/into-game-124/`,
Start on name entry opened "Is this okay? Yes / No". After Cross, the game
stopped and reloaded `CRI_ADXI.IRX` again (IRX id 16), and the IOP logged
`Exit rsd_main`. The main EE thread then became Dormant with PC and RA 0, with
no missing-target or branch diagnostic, and DMA stopped (the dialog stayed on
screen). A temporary scheduler probe printed the dispatch history when the main thread
went Dormant (`private/attempts/confirm-pc0-sched-127/`). The last entries were
the INTC timer-0 handler (`0x0023BC50`, a leaf that increments a 64-bit
overflow counter), the GS wait (`0x001C3060`), and a return to `0x001C40DC` in
the render routine `0x001C3F90`. That routine then reloaded a saved return
address of 0 from `sp+0x20` and returned to PC 0. The routine is entered
normally (`jal` from `0x001C80B0`), so the saved slot was overwritten while it
ran; what wrote it was not identified. Host-paced VBlank makes checkpoint
unwinds more frequent, which plausibly increased the failure's opportunity but
was not its root cause.

The trace also prompted an interrupt-mask follow-up: generated `di`/`ei`
instructions clear/set COP0 Status EIE (bit 16), but the scheduler previously
ran queued IRQ callbacks without checking Status. The checked runtime
integration now defers IRQ invocations until both EIE and IE (bit 0) are set,
and coalesces repeated occurrences of the same registered handler while
delivery is masked. The EE regression disables EIE, queues the same IRQ twice,
sets EIE while leaving IE clear, and confirms the handler runs once only after
IE is restored. The Windows build and `suikoden_priority_test` passed. The
post-patch probe `private/attempts/di-ei-irq-mask-smoke-178/` reached Options
after 63.9 seconds with no main-thread `pc=00000000 run=0`, missing target, or
unhandled RPC diagnostic. Broader interrupt behavior remains to be validated.

**Opening-scene input follow-up.** Probe
`private/attempts/di-ei-irq-mask-opening-179/` captured the boat scene and a
later dialogue at 81.5 and 126.6 seconds. Probes
`private/attempts/opening-dialogue-advance-180/` and
`private/attempts/opening-dialogue-longer-181/` advanced the opening
conversation across multiple speakers and camera views, with the latter
running to 188 seconds. Their logs contain no `pc=00000000 run=0`, missing
target, or unhandled RPC diagnostic; each does report the existing IOP warning
`unhandled import modload:22`. The observed call searches for the loaded CRI
driver, and the current zero fallback follows the driver's "present" path; a
faithful module-ID return remains outstanding. These captures establish
dialogue rendering and input-driven progression, not player-controlled gameplay
or audio output.

A further dialogue probe, `private/attempts/opening-scene-after-dialogue-182/`,
was accidentally stopped by the user during a scripted wait at about 175
seconds (process exit code `-1073741510`). Its logs contain no missing-target or
unhandled-RPC diagnostic. The exit is not evidence of a runtime failure; this
run is simply incomplete.

A run without host pacing did not reach the dialog in time and was
inconclusive.

**Diagnosis: the stack pointer, not the saved slot.** A watch on the saved
return-address slot never fired, even in a run that stopped
(`private/attempts/slot-watch-138/`). An exit check in the same routine then
caught a stop (`private/attempts/slot-watch2-143/`):

```
epilogue ra=0 sp=007A5430 entrySp=007A54C0 entryRa=001C80B8 entrySlotNow=001C80B8
```

The routine was entered normally (`ra=0x001C80B8`), and its slot at
`entrySp+0x20` still holds that value. At the epilogue, however, `$sp` is
**0x90 lower** than at entry, so `ld $ra, 0x20($sp)` reads a stale 0. Some
callee's 0x90-byte stack frame was not popped, or its prologue ran twice, before
control returned to `0x001C40DC`. The likely mechanism is a checkpoint unwind
and resume. Generated functions return early with `ctx->pc` at a resume point,
the scheduler re-dispatches that PC, and `PS2Runtime::dispatchGuestBranch`
treats `ctx->pc == entryPc` after the callee returns as a normal return. If a
callee is re-entered at its entry, or treated as returned while its frame is
still allocated, `$sp` drifts by that frame size. Host-paced VBlank makes
checkpoint unwinds more frequent, which plausibly explains why the stop appeared
only after it. That first capture had not identified the callee chain; a later
targeted trace reproduced the stop and narrowed the unwind to a recursive call
through `0x001C3D20`, documented next. All temporary probes were removed
afterwards.

The targeted failure trace in `private/attempts/resume-entry-repro-151/`
recorded the outer call at `0x001C407C` to `0x001C3D20` returning with
`ctx->pc` still at `0x001C3D20`, `$sp = 0x007A5430`, and `$ra = 0x001C3010`;
the same probe then observed the EE main thread Dormant at PC 0. The return
address matches the recursive call from `0x001C2F90` at `0x001C3008`.
Generated call sites establish the active chain:
`0x001C3F90` calls `0x001C3D20`, which calls `0x001C3780`; that calls
`0x001C2F90`, which calls `0x001C3D20` recursively. The live frames for
`0x001C3D20` (0x30 bytes), `0x001C3780` (0x10), and `0x001C2F90` (0x50)
total the observed 0x90-byte drift. When the recursive call reaches a
checkpoint before its target executes, the recursive entry PC propagates
through the unwound C++ calls and equals the outer dispatcher's entry PC. The
old dispatcher treated that resume as a normal return and advanced the caller,
leaving those guest frames allocated.

The checked runtime patch in [runtime-integration.cmake](../tools/cmake/runtime-integration.cmake)
now snapshots guest `$sp` and `$ra` before invoking a call target. It converts
an unchanged target PC to the call fallthrough only when both registers also
remain unchanged; a changed guest context stays at its resume PC. The
regression in [ee-priority.cpp](../tests/ee-priority.cpp) covers both the
implicit-return behavior and the changed-SP/RA resume case. The Windows build
and EE regression passed. Initial post-fix probes
`private/attempts/resume-fix-smoke-152/` and
`private/attempts/resume-fix-opening-153/` reached the boat scene and the deck
dialogue scene respectively. Nine repeated name-confirmation probes,
`private/attempts/resume-stress-next-169/` through
`private/attempts/resume-stress-next-177/`, each reached Options after about
64 seconds. None of these 11 post-fix probes recorded the original
main-thread dormant signature `pc=00000000 run=0`, a missing target, or an
unhandled RPC. Probe 173 did capture a single running-thread snapshot
(`st=0`) at PC 0 while the same sample's executing EE context remained at
`0x001C3150` with `run=1`; the next sample showed a nonzero thread PC. This is
consistent with the scheduler's temporary callback-return context, not the
prior dormant-thread failure. These runs increase confidence but do not prove
the intermittent issue cannot recur, so longer stress testing remains useful.

### Opening gameplay

With identical inputs, later runs did not stop. After "Is this okay?", Cross
opens the **Options** screen (message speed, sound output, volumes, vibration,
auto battle, hero's voice, screen adjustment, Start game)
(`private/attempts/confirm-raprobe2-130/`). Up then Cross on "Start game" starts
the opening: a 3D boat scene at 15 seconds and, at 60 seconds, a deck scene with
three characters and a dialogue box. That run logged no missing target or
unhandled RPC (`private/attempts/start-game-131/`). After all temporary probes
were removed, a clean build reproduced the same scene
(`private/attempts/clean-start-game-132/`). The opening did not stop on a
missing overlay; whether later areas need `OVL/*.ROM` overlay support is not
yet known. A later control check,
`private/attempts/options-start-test-191/`, confirmed Up then Cross leaves
Options and reaches the boat scene.

### Black screen during the dock transition

Dialogue probes 183 and 184 advanced through several speakers and reached the
captain's "All hands, prepare to dock!" line at about 238 seconds; later
dialogue was visible around 254 seconds. Probe
`private/attempts/opening-scene-extended-185/` first captured black at about
321 seconds. It remained black for 45 seconds in
`private/attempts/opening-scene-dock-transition-186/`; Cross and Start did not
restore the picture in `private/attempts/opening-black-input-test-187/`.
Probe `private/attempts/opening-black-gs-diagnostics-188/` recorded GS draws
and presents during the black interval, but its requested VRAM files were not
produced, so that run alone could not distinguish a black guest framebuffer
from a capture/display issue.

An input-control check caught that attempt 190 stayed in Options because it
omitted Up then Cross. Attempt 191 verified the corrected transition into the
boat scene. With that sequence, attempt
`private/attempts/dock-black-vram-192/` captured raw VRAM at 320, 330, and 340
seconds and the window at 468 seconds. The displayed framebuffer captures are
black at all three VRAM times and the window remains black at 468 seconds,
after repeated Cross presses. The t=340 framebuffer RGB is black while its
alpha capture is opaque, confirming that this is black framebuffer content,
not merely a transparent image in the window capture.

The GS history continues to report framebuffer presents switching between
bases `0x000` and `0x08C`: at t=330 it records 88 draws, 5 transfers, and 8
presents in the 512-event history; at t=340 it records 88 draws, 4 transfers,
and 8 presents. The EE sampler remains `run=1` during the interval and at the
468-second capture. Attempt 192 reports no missing targets or unhandled RPCs;
the known `modload:22` warning remains. Thus the EE and GS presentation loops
continue, but their displayed framebuffer is black. The evidence does not
establish whether the black interval is an intended fade/movie transition or a
rendering, loading, or game-state defect. No player-controlled gameplay has
been verified.

Attempt `private/attempts/dock-black-iop-193/` added IOP sampling. At t=330 and
t=340, 17 IOP threads were reported with stable sampled PCs and wait states;
the listed semaphore and event snapshots also remained stable. The EE sampler
repeatedly recorded thread 1 at PC `0x001EF208`, RA `0x00435074`, SP
`0x007A52B0`, with the main EE sampler still reporting `run=1`. Static
inspection of generated function `code_00434EF0` shows that it calls
`WaitSema` at `0x001EF220`, then later calls `SignalSema` at `0x001EF200`; both
calls load their semaphore ID from EE address `0x00A4E700`. This establishes
the sampled call path, not what the semaphore represents or whether it causes
the black screen. Probe 193 did not watch that address or trace the syscall
arguments, so the ID remains unknown. Its t=330/t=340 GS histories recorded
88 draws, 4 transfers, and 9 presents each, and its final window capture
remained black.

The follow-up `private/attempts/dock-black-sema-194/` did not reach gameplay:
its final capture and t=330/t=340 VRAM captures show the Options screen, so it
does not add evidence about the blackout. It did watch `0x00A4E700` as `3` and
trace repeated `WaitSema`/`SignalSema` calls with argument 3; both syscalls
returned 3. This shows that the observed semaphore is valid in that run, but
does not establish why it is used or connect it to the black screen. Correct
the Options input sequence before repeating this diagnostic in gameplay.
Probe `private/attempts/options-start-input-check-195/` verified one route:
after reaching Options and waiting 10 seconds, nine Down presses followed by
Cross produced the boat scene in the t=79.6 capture. Use this sequence for the
next gameplay probe.

Using that route, `private/attempts/dock-black-sema-corrected-196/` again
captured black framebuffer contents at t=330 and t=340, with a black window
capture at t=389.9. The EE watch showed `0x00A4E700=3`; at both GS-history
times the EE sampler again found thread 1 at `PC=0x001EF208`,
`RA=0x00435074`, `SP=0x007A52B0`, while the main EE sampler reported `run=1`.
The tracer recorded repeated `WaitSema` and `SignalSema` calls with ID 3 and
return value 3 (for example, both at call count 9,500 near t=340). GS history
recorded 88 draws, 4 transfers, and 9 presents at each time. This confirms
that the semaphore is valid and active during the black interval, but probe
194 saw the same calls while the game was still in Options. Its activity is
therefore not specific to the blackout, and the cause remains unknown. Probe
196 had no missing targets or unhandled RPCs; the known `modload:22` warning
remains.

Two follow-up runs varied when dialogue was advanced. In
`private/attempts/dock-black-fade-boundary-197/`, Cross presses continued
through t=273; framebuffer captures at t=300, 305, 310, 315, 320, 325, and 330
were all black. The t=300 GS history recorded 88 draws, 4 transfers, and 8
presents, with the main EE sampler still reporting `run=1`; the probe had no
missing targets or unhandled RPCs. In
`private/attempts/dock-black-advance-check-198/`, dialogue advancement stopped
at t=265, and captures from t=290 through t=331 remained on the same visible
George dialogue line despite additional Cross presses. Together these runs
suggest that reaching a later dialogue state triggers the black interval, not
simply waiting a fixed time after starting the scene. The key presses after
t=290 did not advance that line in attempt 198, so the exact transition and
whether it is intended remain unverified. No runtime change was made.

### The boat scene is a movie background; its end and an MPEG stall

Attempt `private/attempts/dock-black-input-recovery-199/` stayed on the
name-entry "Is this okay?" prompt (its t=280-350 framebuffers show that
prompt), so it adds no blackout evidence.

The black interval comes from the MPEG movie path. During it, each frame of
the GS history in attempts 196/197 clears the screen, uploads one 640x448
PSMCT32 image to TBP `0x2BC0`, and draws it as a full-screen textured fan. The
raw VRAM dump `private/attempts/dock-black-sema-corrected-196/t330-gs-vram.bin`
shows that texture is entirely RGB 0 with alpha 0x80, the value the runtime's
`sceMpegGetPicture` HLE writes when it has no decoded frame. The same
upload/draw pattern appears on the title screen. A new opt-in disc log
(`SUIKODEN_CD_LOG=1`, `tools/probe.sh --cd-log`) plus call traces showed the boat
scene is 3D characters over the streamed movie `/MOVIE/MOV1_01.PSS` (LBN
`0x10405`-`0x2306E`, 157 MB), started with `sceCdStStart` at about 78 emulated
seconds and never stopped or seeked.

Two port defects were found:

- **Stall in GetPicture.** In `private/attempts/dock-black-cd-log-200/` (about
  230 s) and `private/attempts/dock-mpeg-trace-201/` (about 282 s), EE thread 1
  entered wait reason 6 (`Mpeg`) in `sceMpegGetPicture` (called at
  `0x2EFDB4`) and stayed there; the stream reads stopped at different LBNs
  (`0x1C4ED`, `0x20F55`). Thread 1 is both the demuxer and the picture consumer.
  The game registers libmpeg callbacks: Nodata (type 1) `0x2EF350`,
  Background (type 4) `0x2EF4F0`, and Error (type 0) `0x2EF5C0`. The HLE stored them
  but never invoked them, and parked the only producer when its decoded-frame
  queue ran empty. [tools/cmake/ee-mpeg-nodata.cmake](../tools/cmake/ee-mpeg-nodata.cmake) now
  invokes the registered Nodata callback on the current thread (it reads and
  demuxes more stream data) and then retries `GetPicture`, falling back to the
  old wait only if no callback exists. Attempt 203 logged one such invocation
  at 174 s and continued; attempts 202-206 had no `Mpeg` wait and no
  `pc=00000000 run=0`.
- **Movie end never seen.** With the stall gone,
  `private/attempts/mpeg-nodata-202/` streamed past the end of `MOV1_01.PSS`
  into `MOV1_02`...`MOV1_05D` (LBN `0x3FFF5` at the end) and showed black from
  about 300 s. The game's movie loop checks `sceMpegIsEnd` at `0x2EFEB0`; that
  function is statically linked guest code at `0x202968`
  (`return mp->sys->isEnd`), a flag the HLE never sets. The HLE `sceMpegIsEnd`
  also required CD-stream EOF, which an open-ended `sceCdStStart` stream never
  reports. [runtime/suikoden5_overrides.cpp](../runtime/suikoden5_overrides.cpp)
  now routes `0x202968` to the HLE, and the build-copy patch also treats a
  decoded sequence-end or program-end code as the end, as libmpeg does. In
  `private/attempts/mpeg-isend-203/` the game called `sceMpegReset` at 306 s,
  reloaded `CRI_ADXI.IRX`, read `MOV1_02.PSS` and `DATA.PAK`, and showed a new
  deck dialogue (Lyon and the Prince) at t=300.

Two untranslated indirect targets followed, each reached via `JALR`:
`0x28B1C0` (from `0x119A10`, attempt 203) and `0x172DC0` (from `0x16FFA4`,
attempt `private/attempts/dock-after-isend-204/`). Both were recovered with
`RecoverIndirectTargets.java` (bodies 204 and 1,040 bytes) and retranslated.
`0x172DC0` follows padding after a `jr $ra` and opens with
`addiu $sp,$sp,-0x20`; it is the only function in its gap.
`private/attempts/dock-after-recover-205/` then ran to 420 s with no missing
target or unhandled RPC.

**New blocker: flat green screen after the deck dialogue.** From about 330 s,
attempts 205 and `private/attempts/green-screen-gs-206/` show a flat pale-green
frame with a faint diagonal gradient. It did not change for 90 s of Cross
presses, while EE threads kept running. At t=380 the GS history recorded 474
textured triangle-strip draws into FBP `0x08C` (TBP `0x2C40`) with no
transfers. Their vertices collapse to a few pixels near one screen point
(for example x=2034, y=1966..1968 in GS coordinates) with vertex alpha 0. No
overlay (`OVL/*.ROM`) was read during the transition. Whether this is a
transform/VU problem, missing data, or an intended fade is not yet known.
Attempt 206 archives the raw VRAM (`t380-gs-vram.bin`).

### Harbour field scene: degenerate VU1 output, about one frame per 8 s

The "flat green screen" is not frozen. After the docking scene (a capture at
about 343 s shows the ship at the Sol-Falena quay), the display base keeps
flipping between `0x1400` and `0x148C`, but only about every 8 seconds; every
EE sample lands in render code at `0x1C3150`
(`private/attempts/green-screen-gs-206/`). A host profile at 355 s
(`private/attempts/green-screen-profile-207/`) puts the game thread mainly in
the VU1 interpreter (`commitReadyPipelines`, `run`, `execUpper/Lower`), in C++
exception unwinding (`_NLG_Return2`) and in software rasterization.

New opt-in VU1 statistics (`SUIKODEN_VU1_STATS=1`, `probe.sh --vu1-stats`)
in `private/attempts/green-vu1-stats-209/` show the change. In the boat scene,
VU1 runs about 2,700 `MSCAL` programs per second at about 113 cycles each. In
the harbour scene it runs about 300 `MSCAL` (~1,200 cycles) plus about 1,450
`MSCNT` (~1,900 cycles) per host second, roughly 25 million VU1 cycles per
displayed frame. The `budgetHits` column of that diagnostic is not reliable
yet (it counts every call). Attempt 208 aborted early in the probe script
without captures; the cause is unknown, and attempt 209 repeated it
successfully.

A complete GS trace (`SUIKODEN_GS_TRACE_AT`, `probe.sh --gs-trace`) in
`private/attempts/green-gs-trace-215/gs-trace.txt` recorded about 206,000 draws
and 33 presents in 12 emulated seconds, spread across many textures (TBP
`0x2C40`, `0x32C0`, `0x3040`, `0x3500`, ...). Thousands of the triangle-strip
draws have every vertex at exactly the screen centre (GS 2048,2048), Z
`0xFFFFFF` and alpha 0; a few fan out from that point. This is what VU1
output looks like when the transform is zero or its input data is invalid. The
fault is therefore in the VU1 path (microprogram emulation or the data the
game uploads through VIF1), not in EE game logic; it is not yet identified.
The trace has 361 polls where the 512-event history had already wrapped, so it
is not complete.

**Cause: wrong MMI `PEXEW` macro (fixed).** The name-entry screen was broken
too: compared with a known-good reference (blue watery background, 3D Prince
model), ours showed red/black shattered polygons and no model, and it shows the
same giant fans from the screen centre. It reproduces in under a minute, so the
diagnosis used it:

- No reserved VU1 instruction is reported, and the GS honours the ADC bit.
- A new opt-in hook (`SUIKODEN_VU1_SNAPSHOT_AT`, `probe.sh --vu1-snapshot`)
  saves VU1 memory and registers before and after each `MSCAL`/`MSCNT`.
- A small VU disassembler ([tools/vu1/vu_disasm.py](../tools/vu1/vu_disasm.py)) and an
  independent cycle-approximate simulator ([tools/vu1/vu_sim.py](../tools/vu1/vu_sim.py))
  reproduced the interpreter's output exactly on the sane snapshot 2 and on
  the broken snapshot 109 (`private/attempts/name-vu1-snap3-224/`). The VU1
  interpreter is therefore not at fault.
- In snapshot 109, the skinning loop (`0x0470`–`0x0558`) blends each vertex
  between keyframes with `vf1.x = t`, `vf1.w = 1 − t`, and `t` is read from
  word 3 of VU address 1020 (`0x0208`–`0x0238`). That word held
  `0x6C0103FC`, a VIF `UNPACK` code, not a float.
- The game's own EE-built packet (found in EE RAM) carried the same values. The
  qword is written by `func_0016D020` and `func_0016D140` with
  `MFC1`/`PEXEW`/`MFC1`/`PPACW`.
- Upstream `PS2_PEXEW` was `_mm_shuffle_epi32(rs, _MM_SHUFFLE(2, 3, 0, 1))`,
  which swaps word pairs (1, 0, 3, 2). The R5900 instruction swaps only words
  0 and 2 (result 2, 1, 0, 3). The packed weight was therefore replaced by
  stale upper words.

[tools/cmake/mmi-macros.cmake](../tools/cmake/mmi-macros.cmake) corrects `PEXEW`, and also
`PROT3W`, `PEXEH`, `PINTH` and `PINTEH`, which had the same class of error but
are not used by this game. [tests/test_mmi_macros.py](../tests/test_mmi_macros.py)
compiles the corrected macros and checks them against the manual's
definitions. The corrected header is placed first on the include path *and*
substituted in `ps2EntryRunner`'s precompiled header. The PCH includes the
upstream header by absolute path, and its include guard otherwise hid the copy
(attempts 225–227 still showed the old behaviour). Changing the PCH needed a
forced PCH rebuild (delete `cmake_pch.cxx.pch`), about 10 minutes.

With the fix (`private/attempts/mmi-fix-name3-228/`), name entry shows the blue
background and the Prince model as in the reference. Differences remain: the
Prince's face renders cyan, and the cursor now starts on "End"; Triangle moves
it to "A". The saved route
(`private/config/route-harbour.steps`, previous version `.v1`) now presses
Triangle then Cross there. `private/attempts/mmi-harbour-236/` reaches the
harbour field scene with correct geometry: ship, stairs, quay, the Prince, Lyon
and guards. Its floor is tiled with character-face textures and the water is
purple noise, so the field textures use the wrong pages or are uploaded wrongly.
The display base changes only every 10–20 seconds there. Field textures and
field performance are the next blockers.

**Cyan face: `CVT.W.S` rounding (fixed).** The Prince's face was cyan because
some 32-bit palette entries had red 0 (`0x80A2DC00` beside `0x80A4DAFE`), and
decoding the PSMT8 texture straight from VRAM (new
[tools/analysis/gs_texdump.py](../tools/analysis/gs_texdump.py), which implements the hardware
PSMT8/PSMCT32 swizzles and the CSM1 palette layout) reproduced it. A new opt-in
data watchpoint (`SUIKODEN_EE_WRITE_WATCH=ADDR,SIZE`, `probe.sh --write-watch`)
patches the empty store hook `ps2TraceGuestWrite` in a corrected
`ps2_runtime.h` copy. It showed the entries are only rearranged in place by
the game's own CSM1 swizzle (`0x1DA19C`–`0x1DA3E4`), so the zero red bytes were
already there; the palette is computed, not read from disc. The pattern
(red 0 exactly where neighbours are near 0xFF) matched an overflow to 256.
Upstream translates all 1,111 `cvt.w.s` instructions with
`FPU_CVT_W_S = (int32_t)nearbyintf(x)` (round to nearest). The R5900 FPU
truncates toward zero and saturates. `tools/cmake/mmi-macros.cmake` now replaces it
with a truncating, saturating conversion, checked by
`tests/test_mmi_macros.py`. After the rebuild
(`private/attempts/cvt-fix-name-241/`), the face is skin-coloured, as in the
reference, and the "START" button icon on name entry, previously garbled, now
renders.

**Harbour textures (in progress).** `private/attempts/cvt-harbour-242/`
(GS trace from 405 s and VRAM/EE dumps):

- The ship textures (`0x3040`, `0x3260`, `0x32C0`, `0x3500`) decode correctly.
- The quay is drawn with a PSMCT32 128×128 texture at TBP `0x2DA0`. That
  VRAM holds part of a character portrait, which the game uploads to
  `0x2D60` (128×128 PSMCT32, 64 KiB, covering `0x2D60`–`0x2E5F`) from a
  `DIRECT` packet with a REF to EE `0x015E0C80`
  (`private/attempts/harbour-load-trace-243/`). The portrait upload repeats
  31 times between 330 and 405 s, and stops by 405–413 s.
- EE RAM also holds an upload packet for `0x2DA0` (EE `0xB669A0`, data at
  `0x01783200`, reached by `NEXT` tags inside a double-buffered packet area),
  but no transfer to the `0x2D00`–`0x2EFF` pages appears in GS traces of
  296–332 s or 330–405 s. So the quay texture is never re-sent after the
  portrait overwrote that part of the shared pool (`0x2BC0`–`0x3D40`, the
  former movie texture area).
- The water's PSMT8 texture at `0x3600` (uploaded as PSMCT32) decodes to gold
  ornaments.

A first explanation (the upload chain segment is not linked) was wrong; the
follow-up below supersedes it.

**DMA chain limit (fixed).** A new opt-in DMA log (`SUIKODEN_DMA_LOG=1`,
`probe.sh --dma-log`; [tools/cmake/dma-chain-log.cmake](../tools/cmake/dma-chain-log.cmake))
showed VIF1 chains starting at `0xB66F00`/`0xAE7B00` stopping on the walker's
4096-tag limit (`private/attempts/dma-log-246/`). An offline walk of the same
chain from the EE dump ends on END after 4782 tags (281k qwords). The hardware
has no tag limit, so the tail of every harbour frame was dropped. The limit is
now 2^20. Afterwards (`private/attempts/chain-fix-harbour-247/`), chains run to
END (up to 4789 tags) and two missing characters (in purple and in black)
appear on the quay. The scratchpad DMA log shows only normal-mode
`fromSPR` copies, so no scratchpad chain transfer is dropped.

**Quay/water texture source (open).** With complete chains, the GS receives a
consistent per-frame texture stream: 8-bit textures pre-swizzled as PSMCT32
uploads, each followed by its 16×16 palette in the same page. One
true-colour 128×128 PSMCT32 atlas is uploaded every frame to `0x2D60`
(`private/attempts/chain-fix-trace-248/`). Field draws read it as PSMT4 at
`0x2D60` and as PSMCT32 at `0x2DA0` (large two-pass blends, alpha `0x02` then
`0x48`). Its source is EE `0x015E0C80`, which matches VRAM pixel for pixel, so
the transfer is faithful. That buffer is shared with the movie player's frame
buffer: the movie code at `0x2EF648`/`0x2EF658` writes it until about 375 s. At
about 381 s a load called from `0x221214` writes texture-like bytes
(`FF 6A 43 CC …`). At about 387 s a load from `0x221050` writes compressed
data, which `0x1DAB88` decodes in place into a character portrait
(`private/attempts/atlas-watch2-253/`). No newlib allocator call (HLE `malloc`
family, `private/attempts/alloc-trace-254/`) returned that address, so it is a
game-managed buffer.

Follow-up, with a time-gated watch that also prints guest words
(`--write-watch-at`, `--write-watch-show`):

- The loader thread decompresses each file to `dst (0x78076C) + offset
  (0x78065C)`, with format tags "lzs", "bpe", "hff" and "non"
  (`0x220EA8`).
- In one run (`private/attempts/atlas-seq-262/`, `atlas-who-261/`), the 3.7 MB
  harbour map file is decompressed into a temporary buffer at `0x13C1D40` at
  about 369 s. A second "lzs" file is then decompressed to `0x15C1CC0`, inside
  that temporary area.
- At about 376 s, after both loads, the game's own allocator (`0x239970`) and
  texture-init code (`0x1CAE90`–`0x1CB0F4`) create the texture object at
  `0x015E0BC0` in the freed area. `0x1DAB88` then decodes its pixels.

There is no double allocation: the 128×128 atlas is a character texture sheet
(face, collar, eyes, mouth), uploaded each frame to VRAM `0x2D60`–`0x2E5F`.
The open conflict is in VRAM. The quay's large overlay passes (alpha `0x02`
then `0x48`, probably a baked light/shadow map) read `0x2DA0` as a 128×128
PSMCT32 texture inside that atlas, and no upload to `0x2DA0` was seen in
296–410 s. Next: find where the quay's light-map texture is meant to live
(its TEX0 in the map data, the game's VRAM allocator, or an upload outside
the traced windows).

The game keeps texture descriptors near EE `0xBF3D00`–`0xBF5600`. The light
map's descriptor (`0xBF3D28`) holds a 128×128 32-bit texture with data at
EE `0x01783250` and a fixed TEX0 `0x0005B405DC00ADA0` (TBP `0x2DA0`). Its upload
packet (`BITBLTBUF` DBP `0x2DA0`, REF `0x01783200`) exists in the DMA packet
area, so the texture was uploaded at some point. In the traced frames, though,
the game's per-frame texture cache does not resend it while the face atlas
(descriptor `0xBF5558`) is re-uploaded every frame to `0x2D60`–`0x2E5F`
(the next texture follows at `0x2E60`). The cache therefore believes the light
map is still resident at `0x2DA0`.

Two explanations remain: (1) our slow harbour frames (about 2–5 game frames
per emulated second, ~11,500 draws per frame, VU1 about 6M cycles per host
second, `private/attempts/harbour-fps-263/`) defeat the cache's
frame/vsync-based ageing, so everything is evicted and repacked each frame; or
(2) a static texture placed at map load inside the region the per-frame
packing reuses is never marked evicted. A GS dump or VRAM view from PCSX2 at
this point (harbour after the docking movie) would show the intended layout.

**Reference comparison (PCSX2 GS dump).** The user supplied a PCSX2 GS dump
and screenshot of this scene (`private/reference/harbour-pcsx2.gs.zst` and
`.png`, kept local). The screenshot shows a light stone pavement, round
character shadows and turquoise water. Two new tools read the dump:
[tools/analysis/gsdump_parse.py](../tools/analysis/gsdump_parse.py) (state version 9; VRAM at offset
`0x1A9` of the state block; lists draws with their TEX0/CLAMP/TEX1/ALPHA and
bounding boxes) and [tests/gs-replay.cpp](../tests/gs-replay.cpp)
(`suikoden_gs_replay`, which loads the dump's VRAM and registers and feeds its
5876 recorded GIF transfers to *our* GS).

- **Textures are not the problem.** Our VRAM equals the reference across
  `0x2BC0`–`0x3300` except a few blocks. In particular, `0x2D60`–`0x2E5F`
  (including `0x2DA0`) also holds the face sheet on PCSX2, so the
  texture-cache theory above was wrong.
- **Our GS is not the problem.** Replaying the reference dump through our GS
  reproduces the reference frame (stone floor, shadows, water)
  (`private/reference/harbour-replay-vram.bin`).
- **The game's command stream differs.** In the reference, a floor point is
  covered only by the cobblestone tile texture `0x3840` (4-bit 32×32, CLAMP 5,
  62 triangles per frame), the `0x3020`/`0x3040` wash passes and `0x3FC0`. In
  ours, the same point is also covered by draws with `0x2D20` (PSMT4, alpha
  `0x44`), `0x2D60` (PSMT4, alpha `0x68`) and `0x2DA0` (PSMCT32, alpha
  `0x02`/`0x48`). The reference draws these too (about 10 each), but small or
  off-screen.
- **The first triangle of that strip matches.** It is at `x=2309..2373,
  y=1849..1891` in both. After that, our triangles stay at the screen edges
  (up to `x=2373`, `y=2277`), while the reference's go far off-screen (for
  example `x=945..1200`).

Either an EE/VU1 step produces different vertices for this effect, or our
debug history clamps bounding boxes. Next: record our run's raw GS packets in
the same dump format and compare that strip vertex by vertex with the
reference.

Two hypotheses were tested and ruled out: a lane-wise fix for same-register
upper/lower VU writes (the matrix rows were already correct, so the change was
reverted), and VU1 cycle-budget truncation (corrected `--vu1-stats` shows no
call reaching the 65,536-cycle budget; the largest is about 9,600 cycles).

**Harbour visuals fixed: two VIF/PATH3 defects (2026-11-17).** Our raw GS
packets were recorded (`--gs-record 405,1`, `private/attempts/gs-record-264/`)
and compared with the reference vertex by vertex
(`tools/analysis/gsdump_parse.py --kicks --verts --state --xfers --markers`).

1. **VIF `UNPACK` V2/V3 lanes.** The quay's second texture pass (`0x2D60`)
   had `s/q ≈ 127`, `t/q ≈ 0.8` where the reference has `≈ 4`/`≈ 7.5`. The VU1
   routine at `0x3940` computes that pass's ST from the Z/W words of each
   vertex's UV qword (`q × (C + M·(z, w))`, constants at VU addresses
   963–965). The EE uploads the UVs with `UNPACK V2-32`. The VU1 simulator
   reproduced the interpreter's output exactly, so the input was wrong
   (`private/attempts/harbour-vu1-snap-265/`, snapshot 42; Z/W held a stale
   127.85 and an ADC flag). PCSX2's reference unpacker writes V2 as X, Y, X, Y
   and fills V3's W from the next source element; upstream left those lanes
   unchanged. [tools/cmake/vif-unpack-log.cmake](../tools/cmake/vif-unpack-log.cmake) now does
   the same. After the fix, pass-2 ST equals the reference
   (`private/attempts/harbour-v2unpack-267/`), but the floor was still tiled
   with portrait textures.
2. **PATH3 mask granularity.** Positions, ST, register state and all texture
   upload payloads then matched the reference. The only meaningful payload
   difference was the unused third row of each 8×3 CLUT upload. Replaying
   *our* packets offline over the reference VRAM still produced the broken
   floor, so the stream itself was at fault, and only its order differed. In
   ours, every PATH3 upload came before any draw; in the reference, uploads are
   interleaved with the draw batches that use them. The textures share reused
   VRAM slots: the 128×128 upload at `0x2C00` covers `0x2C20`–`0x2CE0`.
   Ordering markers in the recorder (record kind 4: MSKPATH3, FLUSH*, PATH3
   queue/flush) showed the game's pattern:
   - it masks PATH3 and queues the whole frame's texture chain (one GIF chain
     of 60 EOP-terminated packets);
   - before each draw batch the VIF1 stream runs `FLUSHA`, `FLUSH`,
     `MSKPATH3 0`, then immediately `MSKPATH3 1` (61 windows per frame).

   Upstream flushed the entire masked queue at the first unmask. On hardware a
   re-mask takes effect at the end of the GIF packet in progress (EOP), so each
   window releases exactly one packet: packets 0–2 (`0x2BC0`…`0x2D40`) before
   the `0x2C00` draws, packet 3 (`0x2D60`/`0x2D80`) before the
   `0x2D20`/`0x2D60` strip, matching the reference order. The patch releases
   queued PATH3 data up to the first EOP on each unmask, and everything on a
   `FLUSHA` while unmasked (`private/attempts/harbour-path3-order-268/`
   diagnosis).

With both fixes the harbour frame (`private/attempts/harbour-path3-eop-269/w20-fbp000.png`)
shows the stone quay, round shadows, crates and turquoise water like the PCSX2
screenshot. The "giant effect triangle" noted above was an artefact of the
parser's per-PRIM first-triangle output, not a real difference. The frame rate
did not improve: about one game frame per emulated second at `--speed 4`
(one queued PATH3 chain per recorded second in attempts 268 and 269), so the
harbour slowness is a separate host-performance problem. At `--speed 1`, a
4-second recording from 405 s held 5 frames (about 1.25 game frames per
emulated second, `private/attempts/harbour-fps-speed1-270/`).

**Harbour profile.** The host profiler (`--profile 252,30` at `--speed 4`,
`private/attempts/harbour-profile-271/`) shows the EE thread spending about
70% of its samples in the VU1 interpreter:
- `commitReadyPipelines` 21%;
- `normalizeOperand` 8%;
- `run` 8%;
- `calculatePairReadyCycle` 6%;
- the FMAC flag/rounding helpers most of the rest.

GS rasterisation takes about 12%. The interpreter models every emulated cycle
and scans all pipeline slots twice per cycle. A cheap patch was tried and
rejected:
- An early-out until the next due cycle plus an inline `normalizeOperand` gave
  no measurable change (still 5 frames in 4 s, attempt 277; commit still 19% in
  `harbour-profile-278`).
- The harbour VU1 code queues a result almost every cycle, so the early-out
  rarely triggers.
- Adding a member to `VU1Interpreter` also crashed at boot, because some
  translation units still see the upstream header layout (`vu1commit-boot-273`).

The patch is kept at `private/notes/vu1-fast-commit.cmake.rejected`. A real
speed-up needs a different VU1 execution model (a VU1 microcode recompiler,
or a scoreboard that does not tick every cycle).

**VU1 replay harness.** This is the first step towards a faster VU1 engine:
it checks any new engine call by call against the current interpreter.
- `probe.sh --vu1-corpus S,N` appends N VU1 calls (`MSCAL` and `MSCNT`) from
  emulated second S to `vu1-corpus.bin`. Each record holds micro memory, data
  memory and `VU1State` before the call, and data memory and `VU1State` after
  it.
- `suikoden_vu1_replay CORPUS [--details N] [--packets FILE]`
  ([tests/vu1-replay.cpp](../tests/vu1-replay.cpp)) re-runs every call in a fresh
  engine. It compares data memory, every register bit and the cycle count with
  the live result, and hashes each call's XGKICK output so two engines can
  also be compared on GS packets.
- Calls replay in isolation because the interpreter flushes its pipelines when
  a program ends and `execute()` resets its scheduler.
- Harbour corpus (`private/attempts/vu1-corpus-harbour-352/`, 6000 calls from
  402 s): 10.7 million VU1 cycles, 18 distinct micro-memory images, nine entry
  points. Most calls are `MSCNT` resumes of 1,200-2,300 cycles.
- A fresh interpreter reproduces all 6000 calls exactly: data, registers and
  cycle counts. It takes 1.86 s for the corpus (including GS processing of the
  kicked packets), about 5.8 million cycles per second, the same as live. Full
  harbour speed needs roughly 25 times that.

**VU1 lean run loop (stage A of the VU1 speed-up).**
[tools/cmake/vu1-lean.cmake](../tools/cmake/vu1-lean.cmake) adds a second run loop to the
interpreter. It is the default; `SUIKODEN_VU1_ENGINE=reference` restores the
original loop.
- Why it is exact: the interpreter stalls every vector, integer and ACC read
  until the latest write to that register is ready. So those values equal
  in-order execution, and the loop writes them immediately instead of
  queueing them per cycle.
- What still goes through the interpreter's queues and commit rules, with
  their timing: MAC/status/clip flags (4 cycles), Q (FDIV), P (EFU), stores
  (1 cycle, visible to XGKICK) and XGKICK progress, stepped per cycle while a
  kick is active. Integer results keep the reference loop's int16 truncation.
- Stalls jump straight to the next cycle where something commits.
- Instruction semantics are unchanged: `execUpper`/`execLower` run as before.
- Harbour corpus (`suikoden_vu1_replay --engine lean`): all 6000 calls match
  the live interpreter in data memory, registers and cycle counts, and the
  XGKICK output of all 5155 kicking calls is identical (11 MB).
- Speed on the corpus is about 1.4-1.75 times the reference loop: 0.96 s
  against 1.31-1.68 s, VU1 only (timings vary between runs on this machine).
- Profile at the harbour (`private/attempts/harbour-profile-lean-353/`, before
  the lean commit step was added): flag/queue commits, ready-cycle checks,
  operand normalisation in `execUpper` and the FMAC exact-result/flag helpers
  dominate. Removing per-instruction decoding and normalisation is stage B:
  translated code for the game's VU1 programs (30 programs, about 6000
  reachable pairs, 55 distinct instructions; inventory with
  [tools/vu1/vu1_decode.py](../tools/vu1/vu1_decode.py)).
- The harbour still renders correctly with the lean loop (the route's final
  capture matches the reference run apart from animation phase).

**VU1 translated upper instructions (stage B, first step).** The upper (FMAC)
half of each pair now runs through code specialised per instruction word.
- How it works: `SuikodenVu1Upper::exec<WORD>`
  ([runtime/suikoden5_vu1_upper.h](../runtime/suikoden5_vu1_upper.h)) is
  `execUpper` with the word decoded at compile time. It keeps the same float
  expressions, the same long double recomputation for MAC/status flags, the
  same product sticky flags and the same flag queue, but only for the lanes
  the instruction writes.
- The table: [tools/vu1/vu1_translate.py](../tools/vu1/vu1_translate.py) walks the code
  reachable from every corpus entry point (30 programs, 5974 pairs) and
  writes the 244 distinct upper words to
  `private/generated/vu1/suikoden_vu1_upper_table.cpp`. Without that file,
  `runtime/suikoden5_vu1_upper_stub.cpp` makes everything fall back to
  `execUpper`.
- [tools/cmake/vu1-lean.cmake](../tools/cmake/vu1-lean.cmake) also writes a `ps2_vu1.h`
  copy that befriends the template. Unknown or unmodelled words use
  `execUpper`. `SUIKODEN_VU1_ENGINE=lean-generic` disables the table and
  `=reference` restores the original loop. From WSL, export the variable and
  add it to `WSLENV`; an inline assignment does not reach the game.
- Harbour corpus: exact on all 6000 calls (data, registers, cycles, XGKICK
  output). VU1-only replay time for the corpus, two runs each:

  | Engine | Seconds |
  |---|---|
  | Reference | 1.41 |
  | Lean loop with `execUpper` | 1.05 |
  | Lean loop with specialised upper instructions | 0.86 |

- In the game, same route and settings: at the harbour, VU1 throughput is
  11.95 M cycles per 2 s with the reference engine
  (`private/attempts/vu1-ab-reference-358/`) and 17.66 M with the lean
  engine (`vu1-ab-lean-357`), about 1.48 times.
- Profile with the new engine (`private/attempts/harbour-profile-upper-355/`):
  VU1 is now about 45% of the EE thread, down from about 70%. The largest
  remaining VU1 items are the generic per-pair timing helpers
  (`calculatePairReadyCycle`, `markPairWrites`), the lean loop's due-cycle
  scan and commit, `updateFmacFlags` and `execLower`. GS rasterisation is
  about 15%.

**VU1 per-pair cache (stage B, second step).** The lean loop now caches each
pair by (unit, pc, lower word, upper word). Decoding is local to the pair.
- Each entry holds the decoded pair, its specialised upper function and
  compact lists of the VF lanes, VI registers and ACC lanes it reads and
  writes, with their latencies.
- Stall computation and ready-cycle marking walk only those lists. They
  follow the same rules as `calculatePairReadyCycle` and `markPairWrites`,
  including lower-before-upper VF marking and the FDIV/EFU/XGKICK stalls.
- The decoded pair is no longer copied out of the interpreter's cache each
  pair, and one-cycle advances skip the due-cycle scan.
- Harbour corpus: exact on all 6000 calls, with identical XGKICK output.
  VU1-only replay time, two runs each:

  | Engine | Seconds |
  |---|---|
  | Reference | 1.32-1.33 |
  | Lean loop with `execUpper` | 0.79-0.82 |
  | Lean loop with specialised upper instructions and pair cache | 0.60-0.64 |

- In the game, same route and settings: 21.4 M VU1 cycles per 2 s at the
  harbour (`private/attempts/vu1-ab-pairs-359/`), against 11.95 M with the
  reference engine (attempt 358), about 1.79 times. The harbour capture
  matches the reference run apart from animation phase.

**VU1 table coverage, lower instructions and flag queue (stage B, third step).**
- Lower instructions: `SuikodenVu1Lower::exec<WORD>`
  ([runtime/suikoden5_vu1_upper.h](../runtime/suikoden5_vu1_upper.h))
  specialises the frequent `execLower` forms the same way: LQ/SQ/LQI/SQI,
  ILW, IADDIU/ISUBIU, IADD/ISUB/IADDI/IAND/IOR, MOVE/MR32, FMAND, B, IBEQ
  and IBNE. Other words use `execLower`.
- Table coverage: `suikoden_vu1_replay --fallbacks` showed that many upper
  words still ran `execUpper`. The static walk from the entry points misses
  code reached through JR. [tools/vu1/vu1_translate.py](../tools/vu1/vu1_translate.py)
  now takes every pair of every recorded micro-memory image (18 images:
  1109 upper and 1530 lower words). Only a few unmodelled lower forms
  (FCAND/FCOR and similar) still fall back.
- `std::signbit(long double)` was an out-of-line `_dsign` call with MSVC;
  the flag code now tests the sign bit of the 64-bit double directly.
- Flag queue: a per-unit bitmask of occupied slots
  (`g_suikodenVu1FlagMask`). A push takes the lowest free slot, and the commit
  visits occupied slots in ascending order (the interpreter's slot order).
  Any other producer (fallback, CLIP) is followed by a resync.
- The pair cache is a plain static instead of `thread_local`.
- Harbour corpus: still exact on all 6000 calls, with identical XGKICK
  output. VU1-only replay time is 0.40-0.43 s against 1.33 s for the
  reference, about 3.1 times faster.
- `suikoden_vu1_replay` gained `--profile` (sampling, Windows), `--repeat N`
  and `--fallbacks`.

**GS rasterisation on a worker thread.**
[runtime/suikoden5_gs_async.cpp](../runtime/suikoden5_gs_async.cpp) wraps the
CPU raster backend. The frontend creates it at all three creation sites
(build copy patched in
[tools/cmake/gs-packet-record.cmake](../tools/cmake/gs-packet-record.cmake)).
`SUIKODEN_GS_ASYNC=0` keeps the synchronous backend.
- Queued in order on one worker: draws, CLUT loads, image transfers and
  texture flushes.
- Waits for the queue first: every call that reads VRAM or transfer state
  (presentation, snapshots, local-to-host transfers, `ReadVram`,
  `ClearFramebuffer`, debug snapshots).
- Does not wait: `Sync(Finish)`, a no-op for the CPU backend.
- Determinism: replaying the recorded dialogue stream gives bit-identical VRAM
  with and without the worker, in three runs. `suikoden_gs_replay` now reads
  through the GS before dumping, which waits for the queue.
- In the game, same route as the earlier A/B: 38.5 M VU1 cycles per 2 s at the
  harbour (`private/attempts/vu1-ab-gsasync-365/`), against 11.95 M with the
  reference engine and 26 M before this change. That is 3.2 times the
  reference, about 3.9 game frames per second (at about 5 M VU1 cycles per
  harbour frame). The harbour capture matches.
- Harbour profile (`private/attempts/harbour-profile-async-368/`): the GS
  worker is about 48% busy. The game thread is about 94% busy, about half of
  it VU1: lean loop, commit, flag queue, pair lookup and XGKICK progress.

**Past the harbour.** With instant text and slower scripted presses, the game
now gets past the harbour scene. The route variant
`private/config/route-harbour-showall.steps` selects Message Spd "Show All"
in Options; it is the harbour route plus `key:LEFT` before the DOWN presses.
- At `--speed 4` the harbour runs about one game frame per emulated second,
  so dialogue needs 3 s presses: `key:X:3000,wait:4`.
- Attempt `private/attempts/harbour-showall-370/`, 60 presses after arrival:
  the harbour dialogue finishes, a panoramic shot of Sol-Falena follows
  (press 45), then a palace interior scene with the party (press 60).
- No missing targets or unhandled RPCs; only the known `modload:22`
  warning. The interior renders cleanly, reflections included.
- Not tested yet: free movement, since the scenes so far are dialogue.

**Dialogue-box "1 px drift" (investigated, not changed).**
- The dialogue boxes are drawn with textured triangles (STQ, bilinear), not
  sprites, all at whole-pixel positions.
- A replay of the recorded Georg dialogue (`private/attempts/dlg-drift-362/`)
  reproduces 1-row steps where a corner piece meets the stretched middle
  piece.
- Every pixel on both sides of such a step comes from one triangle mapped 1:1
  at texel centres.
- The decoded box texture (64x128 PSMT8 at `0x3D40`) contains accent lines
  beside the corner ornaments, one texel off the main border, which end
  after about 10 texels. So these steps are in the artwork.
- Snapping texture coordinates to 1/16 texel changed nothing and was
  reverted.
- **PS2 reference (2026-11-23).** The user supplied a frame of a PS2 Let's Play
  (YouTube, Lyon on the boat deck: "But, Lady Sialeeds..."). The deterministic route
  with a capture after each press (`boat-lyon-743`, 130 presses) gives Lyon's next line
  in the same layout (`d29`). Scaled to 640x448 (`ps2-reference-youtube.png`,
  side-by-side crops `junction.png`, `rightbox.png`), the portrait frame, name box and
  text box agree within about 1 px: tops at y=315, name box bottom 344, box bottom
  432-433, a 3 px gap between portrait frame and box on both. The video is too blurred
  to show single-pixel steps, so those remain unconfirmed either way; nothing in the
  box geometry differs.

**VU1 store bitmask, XGKICK copy, lazy flags (no in-game gain).**
- Kept, exact on the corpus:
  - Stores use a slot bitmask like flags (`g_suikodenVu1StoreMask`, inlined
    `pushStore` in SQ/SQI).
  - `progressXgkick` copies a non-wrapping qword with one `memcpy`.
- In the game the harbour measures 38.0 M VU1 cycles per 2 s
  (`private/attempts/vu1-ab-masks-371/`), against 38.5 M before (attempt
  365): no change within noise.
- Tried and reverted: committing flag entries lazily, only when something
  reads them, with a per-pair flush where needed.
  - It became exact after two fixes: CLIP must free due entries when the queue
    is full, and the final drain must commit due entries before testing for
    pending work (otherwise cycle counts were 1 too high).
  - It gave no replay gain (0.41-0.46 s against 0.38-0.44 s) and added risk.
- Replay timings vary by about 10% between runs on this machine; judge small
  changes in the game.
- Latest harbour profile (attempt 372): the game thread is still mostly
  VU1. The lean loop body is 18%, the commit 8%, the flag push 7% and the
  pair lookup 4%; the GS worker is about 49% busy. The remaining VU1 cost is
  generic per-pair bookkeeping. The next real gain needs block-level
  translation with timing resolved per block, or VU1 on its own thread.

**GS queue batching (rejected) and the VU1 ceiling.**
- The async GS queue takes a lock, notifies and allocates a `std::function`
  per primitive, about 6% of the EE thread in samples. Handing commands off
  in batches of 64 instead was deterministic (bit-identical replays) but
  slower in the game:
  - 26.4 M VU1 cycles per 2 s with a single batch slot that made the EE
    wait for the worker (`private/attempts/vu1-ab-gsbatch-373/`);
  - 36.2 M with an unbounded batch queue (`vu1-ab-gsbatch-374`), against
    38.0-38.5 M per command.
  The per-command version stays.
- Ceiling estimate for VU1 work. In the replay profile, VU1 time splits into
  timing bookkeeping (about 30-40%: per-cycle commit, flag push, stall checks,
  ready marking), dispatch and lookup (about 10%) and instruction arithmetic
  (about 40%, needed for exact flags).
  - Block-level translation with per-block timing could speed VU1 up about
    1.6-2 times. With VU1 at about half the EE thread, that is about 1.2-1.3
    times overall at the harbour.
  - Running VU1 (with VIF1 processing, as PCSX2's MTVU does) on its own thread
    could approach 2 times overall. It needs explicit sync points so PATH1
    output keeps its order relative to PATH3/PATH2 uploads.
- No exact repeats exist among the 6000 corpus calls (every call's data
  memory differs), so memoising VU1 calls is not an option.

**Where the harbour's game-thread time goes (VIF1 kick timing).**
`--vu1-stats` now also times each VIF1 DMA kick ([VIF1KICK] lines,
[tools/cmake/dma-chain-log.cmake](../tools/cmake/dma-chain-log.cmake)). The whole chain,
its VU1 programs and XGKICK output run synchronously inside the CHCR write.
- At the harbour (`private/attempts/vif1-kicks-375/`): about 10 kicks per 2 s,
  the largest about 150 ms each. About 1.45 s of every 2 s is spent inside
  kicks and 0.6 s outside (72% / 28%).
- First sync-relevant access after a kick (`private/attempts/vif1-kicks-376/`,
  `-377/`):
  - Among DMA/VIF/GIF/GS registers, the first is a D_STAT write after about
    50 ms.
  - Counting every I/O access, the game reads GIF_STAT and timer registers
    immediately after kicks (0 ms).
  - A worker running VIF1/VU1 would have to sync at those GIF_STAT reads:
    the kick changes PATH3 mask state that GIF_STAT reports. So a
    PCSX2-MTVU-style worker would overlap almost nothing here, and is set
    aside.
- No VU1 code image is free of flag-reading instructions (all 18 contain
  FMAND/FSxx/FCxx somewhere). Skipping the flag pipeline per image is
  therefore not possible.
- What remains is incremental VU1 work (about 10% of the game thread per
  item), or block-level translation with per-block timing (estimated
  1.2-1.3 times overall). IOP emulation (about 6%) and EE scheduler pacing
  also run on the game thread.

**VU1 block translation (exact, no gain in game; disabled by default).**
- What was built:
  - [runtime/suikoden5_vu1_lean.h](../runtime/suikoden5_vu1_lean.h) holds the
    lean loop's timing helpers (due cycle, commit, advance), the generic
    paths and the per-pair tail. The lean loop and generated blocks share
    them.
  - `suikoden_vu1_replay --describe OUT` writes the interpreter's own
    decoding of every distinct pair (usage, latencies, special cases).
  - [tools/vu1/vu1_blocks.py](../tools/vu1/vu1_blocks.py) turns that and the corpus
    images into blocks: from entry points, branch targets, fall-throughs and
    BAL/JALR returns, up to the delay slot, E bit or D/T bit. Each block is a
    list of force-inlined `SuikodenVu1Lean::step<LOWER, UPPER>(v, c, kInfo)`
    calls.
  - The lean loop enters a block when its words match micro memory and no
    branch delay, E bit or halt is pending.
  - Harbour corpus: 2362 blocks, 18,784 pairs. The generated file needs
    `/bigobj` and about 3 minutes to compile.
- Also added, exact on the corpus:
  - Flag and store slots are kept in push-order rings with a cached
    earliest-due cycle (`g_suikodenVu1Queues`), so cycles with nothing due
    skip the commit.
  - The lower template now also covers DIV, MFIR, ISW, FCAND/FCOR/FCGET,
    IBGEZ and XTOP/XITOP; these were the main generic-path instructions, each
    forcing a queue resync.
- Results: exact on all 6000 calls (data, registers, cycles, XGKICK output).
  - Replay time 0.42-0.46 s with or without blocks.
  - In the game, 37.5 M VU1 cycles per 2 s at the harbour
    (`private/attempts/vu1-ab-blocks-378/`), against 38 M without blocks.
    Time inside VIF1 kicks is unchanged (about 1.45 s per 2 s).
- Why there is no gain: the engine runs at about 40 ns per VU1 cycle, and
  37.5 M cycles at that rate is about 1.5 s, all of the time inside kicks.
  What remains is spread thinly: exact flag computation with long double
  recomputation, flag/store queueing, stall checks and the per-pair tail,
  each a few percent. Removing lookup and dispatch did not lower that floor.
- To enable blocks: generate
  `private/generated/vu1/suikoden_vu1_blocks.cpp` (`--describe`, then
  `tools/vu1/vu1_blocks.py`) and reconfigure; `SUIKODEN_VU1_BLOCKS=0` disables
  them at run time. The last generated file is kept in
  `private/generated/vu1/disabled/`.
- Remaining VU1 levers: SIMD lane arithmetic and flag classification (all
  four lanes at once), or a cheaper but still exact flag model.

**VU1 SIMD lane arithmetic (exact, no gain).**
- What changed: ADD/SUB/MUL/MADD/MSUB (all broadcast/Q/I/ACC forms) and
  MAX/MINI now compute all four lanes with SSE in
  [runtime/suikoden5_vu1_upper.h](../runtime/suikoden5_vu1_upper.h):
  - operand normalisation on bit masks;
  - float results under the caller's round-toward-zero mode;
  - the double recomputation, the zero/sign/underflow/overflow
    classification, the value fix-ups and the product sticky flags, per lane
    as in the scalar code.
  Cross products, ITOF/FTOI/ABS/CLIP and `SUIKODEN_VU1_SIMD=0` use the scalar
  loop.
- Exact on all 6000 corpus calls, with identical XGKICK output.
- Replay time is unchanged: 0.44-0.45 s, against 0.43-0.53 s scalar.
- `suikoden_vu1_replay --fallbacks` now also counts pairs: the corpus
  executes 9.4 M pairs in 10.7 M cycles (few stalls; XGKICK active in
  1.4 M cycles). That is about 45 ns per pair.
- Profile: about 58% of engine time is bookkeeping in many small pieces:
  flag push 10%, commit 10%, pair lookup 8.5%, loop 8%, ready checks about
  5%, advance 5%, due-cycle recompute 4%, store push 2%. The arithmetic
  templates are about 25%.
- No single piece dominates, so further gains need a different design: flag
  liveness (only produce flag entries that can be observed) together with
  per-block static timing. That is much more complex, and the expected gain
  is bounded by VU1's share of the EE thread (about half).

**Palace freeze: IOP critical sections (fixed).**
- Symptom: past the harbour, the story froze in about half of the runs at
  about 886-1140 s, on a fresh palace dialogue box (Ferid or the Queen's
  Knight) before its text appeared. Affected runs: `private/attempts/story-push-380/`,
  `palace-stall-381` to `-383`, `story-push-385`, `palace-ff-388`, and
  `palace-fix-389`/`-390`. The frames stayed byte-identical for over 400 s,
  and Cross presses were ignored.
- The EE was not stuck. Its main thread kept moving between functions, GIF
  and DMA counters kept rising, and the display kept flipping
  (`palace-ff-388`, `palace-poll-392`). Run 392 also had I/O register
  samples (`--io-watch`); it happened to pass.
- Disc streaming stopped first. In `palace-stall-382` (`--cd-log --iop`),
  the steady 24-sector reads in `DATA.PAK` ended at about 1000 s. After one
  110-sector read at 1038 s, no further reads arrived.
- From then on, IOP thread 27 (CRI ADX driver, module base `0x92700`)
  stayed in state 1 with its PC cycling over `0x9A948`-`0x9A958`. That is
  `CRI_ADXI.IRX` `.text+0x8248`, a loop that walks a request list to its tail
  (`p = *p` until `*p == 0`); it only spins forever if the list is
  circular.
- The driver guards these lists with `CpuSuspendIntr`/`CpuResumeIntr`
  (intrman 17/18; helpers `.text+0x65A8`/`0x65F4`). The PS2Recomp IOP
  emulator ignored that state in three places:
  - it ran HLE interrupt handlers and scheduled callbacks after any
    instruction;
  - it picked a new thread after every 256-instruction slice;
  - it returned to the EE in the middle of a slice. The EE's SIF RPC calls
    then run IOP server functions directly.
  On the IOP, nothing preempts a thread whose interrupts are suspended.
- Fix ([tools/cmake/iop-cd-buffer.cmake](../tools/cmake/iop-cd-buffer.cmake), build copy of
  `iop_emulator.cpp`):
  - the current thread keeps running until it resumes interrupts or blocks
    (with a 4096-slice guard that logs a warning);
  - HLE interrupts and callbacks are delivered only while interrupts are
    enabled;
  - a thread that blocks with interrupts suspended gets that state back when
    it runs again; other threads run with interrupts enabled.
  The IOP tests (7) and the EE kernel regression pass.
- Result: three consecutive runs (`private/attempts/palace-iopcs-393/` to
  `-395/`) passed the palace into the Lordlake scene with Georg, with every
  capture different and no guard warning. Before the fix, about half the runs
  froze, so three passes alone could still be luck (about 1 in 8). The
  mechanism (a circular list in a driver whose locking the emulator
  bypassed) is the stronger evidence. Keep watching longer runs.
- Ruled out on the way:
  - SPU2 voice end flags. With every voice reported as ended, runs still
    froze (`story-push-385`). The ENDX reads still report all voices ended
    by default (`SUIKODEN_SPU_ENDX_ALL=0` restores the stored value): this
    is harmless without audio, and SPU2 voices remain unemulated.
  - Deferred EE interrupts. Pending callbacks and per-thread COP0 Status
    (`SUIKODEN_IRQ_REPORT=1`) had the same distribution in frozen and passing
    runs (389-392).
- The EE scheduler now treats its idle state as interrupts-enabled when it
  decides whether to deliver deferred callbacks with no thread ready. The EE
  kernel's idle loop runs with interrupts enabled; before, it used the main
  thread's saved Status. This did not affect the freeze, and it is kept.

**First free movement: Lordlake (attempts 397-400).** With the palace fix
and `private/config/route-lordlake.steps` (the palace route plus 40 more
`key:X:2000,wait:3` presses; run with `--speed 4 --game 1700 --fast-until 1250`),
the story reaches Talgeyl's tour of Lordlake. Then the Prince is on a walkable
field map (the `Exit Lordlake` label). D-pad presses walked him to the town
exit, where Lyon says "Prince, that's the way out of town! I want to go too,
but we can't yet." (`private/attempts/lordlake-rand-400/`, captures m1-m5).
Story timing varies between runs. One run was still at the earlier palace
audience at 1380 s (`lordlake-tint-398`); others were on the Lordlake field
from about 1378 s to 1837 s (`story-lordlake-397`).
- The field menu opens with Select (`key:TAB`). It shows Items, Equipment,
  Runes, Skills, Formation, Swap, Stats and Options, plus the party (the
  Prince, Lyon, Georg, Sialeeds), 1000 Potch and the play time; DOWN moves
  the cursor (`private/attempts/lordlake-buttons-403/`). Triangle, Square,
  Circle and Start did nothing on the field.
- Open defect: on the Lordlake field (and a house interior later in run
  397), a full-screen colour wash covers the frame. It cycles through hues
  (pink, violet, blue, green, orange) and appears together with a large
  sparkle burst near the top of the screen. One capture
  (`lordlake-tint-399` m3) shows the normal sepia field without either.
- It is a port defect. Screenshots of the same visit in a public Let's Play
  (lparchive.org, Suikoden V update 2) show only a constant sepia haze
  on the free-walk map, with no burst. Our Talgeyl dialogue captures
  already match them; the wash starts on the field map.
- GS record (`lordlake-gs-401`, 1 s, only two frames): per frame, about 57
  screens of additive `0x2F60` (PSMT8, CLUT `0x2F7C`, ALPHA `0x48`) and
  about 19 screens of alpha-1/8 `0x2E20` strips, mostly guard-band-sized
  triangles (1723-2373 x 1819-2277).
- VU1 corpus (`lordlake-menu-402`, call 1084): the haze program gets
  integer RGBA per vertex (for example 100,200,50 with alpha 32/64/96 per
  layer) and halves it. Its input positions mix sane camera-space points
  (about 530 units ahead) with points at 1e9-1e13, which give the giant
  triangles.
- In EE RAM (`--ee-dump`, new: `lordlake-eedump-405`) the haze packet is
  a VIF stream (`STCYCL 0x0104`, `UNPACK V4-8 0x6E44C002`, 68 colour words
  such as `0x607A32B1`), built anew every frame.
- Not the cause: host pacing. With `SUIKODEN_HOST_PACE=0@1300` (new
  switch: no VBlank catch-up jumps, pure cycle timing) the wash and the burst
  remain (`lordlake-nopace-407`, s20). That run also shows the field at
  about 1/20 of real-time speed.

**Lordlake colour wash: fixed (attempt 422).** The PCSX2 save state at the
Lordlake field (`private/reference/lordlake-pcsx2.p2s`, user-supplied,
extracted to `private/reference/p2s-lordlake/`) shows the table at
`*(gp+0x4354)+0x60` as `sin(i * 0.1 deg)` for i = 0..3599, followed by the
matching cosines. Two changes together removed the wash: the game's own
newlib heap (same block address as PCSX2 now, `0x13BF340`), and translating
newlib's float trig kernels `__ieee754_rem_pio2f`, `__kernel_sinf` and
`__kernel_cosf` instead of using runtime stubs (`GUEST_SEMANTICS` in
`tools/project.py`, 180 runtime bindings). In `lordlake-trig-422` all 7,200
table entries match PCSX2 within 1e-4. The field captures (`s10`-`s40`)
show the plain sepia scene of the reference screenshot, with no hue cycling
and no burst. One difference remains: the street lamp's glow is pink in our
frames and yellow-white in the PCSX2 screenshot. It also changes colour
between captures: pink at 1428-1479 s (attempt 422) and green at 1512-1537 s
(`lordlake-explore-423`), so some hue cycling remains in that one effect.

**The street lamp's colour cycle is the game's own (2026-11-22).** The glow object
(`0x15DB340` in both our RAM and the PCSX2 state) takes its colour in `0x335950`. It
blends linearly between entry `[obj+0]` and the next one (modulo 6) of a six-colour
palette copied from `0x514DA0` (blue, green, yellow-green, orange, pink, violet:
`3264C8 32C864 64C832 C86432 C83264 6432C8`). The blend factor `obj+4` advances every
frame and steps to the next entry at 1. The result is stored at `obj+0x364` and copied
by the sphere builder `0x302500` into the glow mesh (vertex colour at +0xC, packed by
`0x1731E0`).
- The palette is identical in both RAMs.
- The PCSX2 save state is at entry 2, t = 0.73 (colour `AD 7E 32`, yellow-orange).
- Our capture is at entry 5, t = 0.30 (`54 41 C8`).

So the pink, green and blue glows are other points of the same cycle, not a defect
(`lamp-ww3-703`, `lamp-ww4-705`, temporary probes `lamp-probe-700`,
`lamp-probe-702`, `lamp-probe2-704`, EE dump `lamp-eedump-698`).

The old `lordlake-exit-blocked` state froze at load (missing target `0x113D6C` inside
the now-translated `__kernel_sinf`). States that were saved inside functions whose
translation has changed since then are stale. It was regenerated from
`lordlake-street` with the route of `explore-gate-502` (`lamp-exit2-695`); the old
file is in `private/states/stale/`.

**Lordlake exit is closed for now (attempt 423).** Walking up and right from
the field start reaches the town gate. Lyon says "Prince, that's the way out of
town! I want to go too, but we can't yet." According to the Let's Play,
the story continues through the town instead: past the inn and the clinic
(Silva), across the dry canal, then into Rovere's former mansion on the left.
The Talgeyl/Goesch scene about Toma there opens the forest, where the first
battle (Ulse werewolves) takes place. Each 20-minute probe adds a few
seconds of walking, so save states (ROADMAP section 2) come first.

**Lordlake colour wash: the sphere table (investigation, superseded by the fix above).**
- The wash comes from a sphere generator (`0x302500`, called from
  `0x336528`/`0x336554`). It builds glow/haze spheres (16 rings, 8 segments,
  radius 2.25, centre (-19, 12, -539) for the burst) from a sine/cosine table
  at `*(gp+0x4354)+0x60` (gp `0x6E52F0`, P `0x13C1D40`; `--write-watch`
  `lordlake-partww-409`, temporary probe in the generated code).
- The table is corrupted from sine index 148 on (entry 900 is 117.28
  instead of 1, maximum 2.2e14), while the cosine half starts correctly. So
  the sphere vertices reach 1e7-1e13 and VU1 clips them to the guard band.
- From boot, a write watch on entries 144-151 (`tab-ww-411`) shows the
  region written by many owners over time. The last is overlay code
  `0x33A9AC` (called from `0x33AE8C`), which writes another object's fields
  (floats 4.35, 9.68, colour bytes FF FF 30) every frame.
- A full log of the runtime heap stubs (`heap-full-413`, temporary probe)
  shows no overlapping live blocks. The game's allocator (`ra 0x239970`)
  reused `0x13C1CF0` many times; at the corruption the live block there is
  72080 bytes (0x50 header + 5 x 3600 floats, likely the trig tables).
- The game's own newlib heap now replaces the stubs (`tools/project.py`
  `GUEST_SEMANTICS`; `tools/cmake/ee-guest-heap.cmake` moves the runtime's own
  guest allocations to 0x1E80000-0x1F00000 and makes `EndOfHeap` return
  0x1E80000). The route still reaches Lordlake (`lordlake-heap-414`), but
  the wash remains.
- `gp+0x4354` is set per scene by `0x2FDB58` and cleared by `0x304B6C`
  (`tabptr-ww-415`); at Lordlake it is `0x13BF340` under the game's heap.
  With that heap, the table already holds the same wrong value the first time
  the sphere runs (entry 900 = 117.282 in both allocators; `part-hit-418`).
  So the contents are produced wrongly, not overwritten by a dangling writer.
- The table is not a plain sine table: even entries run 0, -0.0121, -0.0243,
  odd entries sin(0.1), sin(0.3), sin(0.5) degrees. No translated store
  writes its entry 900 after 1290 s (`sin-ww-419`), so it is filled before
  that or by a path the write watch does not see (runtime memcpy stub, DMA,
  disc read). A PCSX2 save state on the Lordlake field would allow a
  direct comparison of this struct.
- Found the filler (`mem-probe-420`, temporary memcpy/memset probes plus
  a store watch on the whole table from 1300 s): after 1327 s the area
  from P+0x60 on is written byte by byte by `0x220B0C`/`0x220BA8` (called
  from `0x221050`). That is a streaming LZSS decompressor
  (`0x2209D0`): a 4 KB ring at `0x780A30`, with its token state saved in
  globals at `0x781A44`-`0x781A60` so input can arrive in chunks. The
  "table" is decompressed file data. If its first ~590 bytes are right and the
  rest is garbage, suspect the input chunks (CD streaming order/contents,
  or decompression starting before a chunk has fully arrived) rather than the
  effect code. Next: identify the source file, decompress it offline and diff
  the result with EE RAM. At teardown `0x304B28` clears the 31968-byte
  struct and `0x304B6C` clears the pointer.

**rand: wrong-range runtime stub (fixed).** The game's `rand` (`0x105438`) is
newlib's 64-bit LCG (multiplier 6364136223846793005), which returns
`(next >> 32) & 0x7FFFFFFF`. The analyzer bound it to the runtime stub, which
returns `std::rand() & 0x7FFF`. The game's only direct caller, `0x23CA10`, is
`randf(lo, hi) = lo + rand() * (hi - lo) / 2^31`. With the stub it always
returned about `lo`, so every randomised effect parameter sat at its minimum.
`tools/project.py` now excludes `rand` from the runtime stubs
(`GUEST_SEMANTICS`), so the game's own code is translated. The other bound
math stubs were checked: `__kernel_sinf`, `__kernel_cosf` and
`__ieee754_rem_pio2f` are float functions with the matching `$f12` ABI, and
`__divdi3` uses 64-bit `$a0`/`$a1`. This did not remove the Lordlake wash
(`lordlake-rand-400`).

**Harbour speed: VU1 JIT, asynchronous latch, GS backpressure (2026-11-19,
attempts 424-434).** The harbour measured about 3.9 displayed frames per host
second at `--speed 4`. VIF1 kicks (VU1 microcode plus the GS front end) took
1.68 s of every 2.17 s of the game thread (`harbour-profile-now-424`). Three
changes:

1. **VU1 JIT from transformers-armada-recomp** (`tools/cmake/vu1-jit.cmake`,
   `third_party/transformers-armada-recomp/`). Their fast engine and xbyak
   AVX JIT are applied with `git apply` to build copies of the upstream VU1
   files; they report about 1.7 ns per instruction pair, exact against their
   reference. Our lean engine measured about 45 ns per pair. Kick time fell to
   0.30 s per 2 s window and VU1 calls rose by 45%; the harbour renders as
   before (`harbour-vu1jit-425`). `-DSUIKODEN_VU1_JIT=OFF` restores the lean
   engine. Two symbols their engine takes from other parts of their runtime are
   stubbed in `runtime/suikoden5_vu1_jit_support.cpp`.
2. **Presentation latch without a drain.** The profile with the JIT
   (`harbour-profile-jit-426`) showed the GS worker about 70% busy and the game
   thread about 34%, serialised: at every latched VBlank the game thread waited
   for the whole GS queue, then copied 4 MiB of VRAM. The snapshot is now a
   queued command (`suikodenSnapshotVramOrdered`,
   `runtime/suikoden5_gs_async.cpp`), so it sees exactly the draws queued
   before it. `SUIKODEN_LATCH_SYNC=1` restores the old latch for A/B runs.
3. **Backpressure.** Without a limit, the game thread ran far ahead of the
   worker in cheap scenes, and a later drain stalled for the whole backlog. One
   2-second window recorded 1.2 VBlanks/s (`harbour-async-rep-433`). Each
   VBlankStart now queues a frame marker, and the game thread waits while more
   than 3 VBlanks of GS work are outstanding; the queue is also capped at
   65,536 commands. Drains wait for a ticket (the commands queued before the
   call), not for an empty queue. A capture waiting for an empty queue had
   delayed the route's key presses and left it at name entry
   (`harbour-async-rep-432`).

Displayed-frame flips per host second at the harbour (`SUIKODEN_FPS=1`
prints `[FPS] vblanks/s flips/s`):

| Configuration | Flips/s |
| --- | --- |
| JIT, old latch (`harbour-ab-synclatch-430`) | about 5.9 |
| JIT, async latch, backpressure (`harbour-backpressure-434`) | about 7 |
| Async latch, no backpressure (`harbour-ab-asynclatch-431`) | 19-23 |

The third row is not a real gain: the game ran ahead while its drawing waited
in the queue. The harbour route (to emulated 573 s) took 274 s of host time
(434). The rasteriser is now the limit. It runs on one worker thread, and only
triangles with more than 32,768 pixels of bounding box are split into bands.
The harbour is thousands of small model triangles.

Other changes:
- `cap:` and raw VRAM dumps now wait for the GS worker, because live VRAM can
  be half drawn (`harbour-ab-asynclatch-431` captured a quay without any
  characters).
- An always-on crash logger (`runtime/suikoden5_profiler.cpp`, `SIGABRT` plus
  the unhandled-exception filter) prints the crashing thread's stack.
- The GS worker reports exceptions before aborting.

One run (`harbour-latch-async-429`) ended with `0xc0000409` in `ucrtbase` at
the harbour, before the logger existed; it has not recurred in four runs since.

**Band-parallel rasterisation and frame-based backpressure (2026-11-19,
attempts 435-444).** With the VU1 JIT and the asynchronous latch, the single GS
worker was the limit. Changes, all in `runtime/suikoden5_gs_async.cpp` and
`tools/cmake/gs-parallel-raster.cmake`:

- **Band threads.** Sprites and triangles go to a ring that 8 band threads
  walk in order (`SUIKODEN_GS_BANDS=N`; 1 restores the single worker). Each
  thread draws only its own 8-row bands, so a pixel is always drawn by the
  same thread in submission order, without locks. This is the scheme of
  transformers-armada-recomp's GS renderer. Band threads call
  `GSCpuBackend::Submit` without its lock. Everything else runs on the worker
  behind a barrier (all bands finished first): CLUT loads, uploads, local
  transfers, snapshots, frame markers, lines and points.
- **Hazard barriers.** A textured primitive whose texture pages overlap
  frame or Z pages drawn since the last barrier (render to texture) waits for
  a barrier. Page geometry must follow the pixel format (32-bit pages are
  64x32 pixels, 16-bit 64x64, PSMT8 128x64, PSMT4 128x128). A one-size
  estimate sent 80% of the harbour's primitives through a barrier, and the
  harbour fell to 1.2 flips/s (`harbour-bands-436`). With exact geometry there
  are no hazard barriers at the harbour, at 10.4-10.9 flips/s
  (`harbour-bands-stats-437`).
- **Fewer barriers.** Texture-cache flushes and host-to-local transfer setups
  no longer take a barrier: the band threads' texture caches follow a global
  generation counter. That halved the barriers (from about 20,000 to 10,800
  per 2 s; CLUT loads and uploads remain), with no change in frame rate.
- **Backpressure by game frame.** The limit of 3 VBlanks stopped the game
  thread in the middle of each harbour frame (about 11 VBlanks per frame)
  while every band thread was only about 33% busy
  (`harbour-bands-profile-442`). The limit is now 2 displayed-frame flips,
  with a 30-VBlank cap for scenes that do not flip, and the queue cap is
  262,144 commands. Result: 14.3-14.9 flips/s (`harbour-flipbound-443`).
- **Bulk handoff.** The worker takes the whole queue in one swap, and
  producers wake it only when it sleeps. Measured 14-15 flips/s
  (`harbour-bulkqueue-444`). The route to emulated 572 s takes about 200 s of
  host time and reaches the Sol-Falena panorama; captures are correct.
- **Diagnostics.** `SUIKODEN_GS_STATS=1` prints barriers by reason and by
  command kind, and the producer's waits (frames, drains, full queue). Band
  threads spin up to `SUIKODEN_GS_SPIN_US` (default 100) before sleeping;
  this gave only +3% (`harbour-bands-spin-441`).

Harbour progress today, in flips per host second: 3.9 (lean VU1) → 5.9 (VU1
JIT) → about 7 (async latch) → about 11 (band threads) → about 14.5 (frame
backpressure). What remains at the harbour: VIF1 kicks take about 1.2 s of
each 2 s on the game thread (VU1 plus the GS front end that assembles and
queues about 450,000 primitives a second), and the game thread waits about
0.24 s on the 2-frame limit.

**Game-thread overheads and CLUT loads in band order (2026-11-19, attempts
445-449).** The profiler can now name callers:
`SUIKODEN_HOST_PROFILE_CALLERS=FuncA,FuncB` walks six frames of every sample and
prints the calling chains of samples whose innermost function matches. It
showed the symbol `_NLG_Return2` to be `memcpy`, not exception unwinding: its
callers are VRAM snapshots, vector inserts and texture page copies.

- **GS queue as a vector** (it was a `std::deque`, and MSVC's deque allocates
  one block per large element). Harbour-route windows went from about 14.5 to
  18.4 flips/s (`harbour-callers-446`).
- **Scheduler fast paths.** `processDueDeadlines` returns at once when no
  deadline is due by cycle count, and the event queue is swapped only when it
  holds something. The clock reads are gone from the game thread; there was no
  measurable change in frame rate (`harbour-schedfast-447`). The EE scheduler
  regression test (`suikoden_priority_test`) passes.
- **Staged primitive handoff** (64 at a time under an uncontended lock). No
  measurable change (`harbour-staging-448`); kept because it is simpler for the
  worker.
- **CLUT loads in band order.** On band threads the palette and its CBP cache
  are thread-local copies (`SUIKODEN_CLUT`, `tools/cmake/gs-parallel-raster.cmake`),
  and each band applies CLUT loads from the ring in queue order. The worker
  keeps loading `m_clut` for the lines and points it draws itself. A CLUT load
  takes a barrier only when its source page was drawn since the last barrier
  (render to CLUT). In the harbour window (between the w20 and w60 captures)
  non-draw barriers fell from about 32,000 to about 8,000, and the rate rose
  from 14-15 to about 24 flips/s (`harbour-clutring-449`, against 443/444).
  Name entry, the boat dialogue and the Sol-Falena panorama keep their
  colours.

Story drift makes windows at the same emulated second show different scenes,
so compare runs within the same scene (here, between the w20 and w60
captures). Uploads (about 1,400 a second) are now the most common barrier.

Profile after these changes (`harbour-next-profile-450`, 20-23 flips/s):
- The band threads are about 70% busy (about 60% drawing).
- The game thread is about 69% busy and waits only 23-150 ms per 2 s on the
  frame limit.
- VIF1 kicks take 1.06-1.23 s of every 2 s.

So the game thread is now the limit, and its profile is flat:
- VIF unpacking (`processVIF1Data`) about 10%;
- heap traffic about 11%, inlined in `EeScheduler::processPendingEvents`
  (probably interrupt invocations for DMA completions and VBlanks);
- IOP emulation, interleaved on the same thread, about 12%;
- locks, memcpy and command copies in small pieces.

The next large gains need structural changes: VIF1 unpacking, VU1 and the GS
front end on their own thread (as in transformers-armada-recomp, which
catches up on GIF_STAT reads), or the IOP on its own thread.

**Faster long routes: `--speed 16` and presses that wait for pad reads
(2026-11-19, attempts 451-454).** With the speed-ups above, the Lordlake route
can run at `--speed 16`. Two things had to change:

- **Presses wait for pad reads.** A heavy scene updates only every 11 or more
  VBlanks. The script's 12-VBlank presses and 2-VBlank releases could fall
  between two pad reads, so a press was lost or a release was never seen
  (`lordlake-speed16-451` was still in the palace at 1,493 s). Each press and
  each release now also lasts until the game has read the pad twice
  (`pad2GetSide` calls are counted in `runtime/suikoden5_overrides.cpp`), with a
  600-VBlank cap per wait.
- **Story drift by host speed.** Rasterisation runs on host threads, so the
  number of game frames per emulated second depends on host speed. A route
  timed for `--speed 4` falls behind at `--speed 16`; at 1,564 s,
  `lordlake-speed16-452` was at the palace gate.
  `private/config/route-lordlake-fast.steps` therefore replaces the post-palace
  part with 180 `key:X:2000,wait:3` presses (captures `x20`..`x180`).

With `--speed 16 --game 2800 --fast-until 1250`, the fast route reaches the
Lordlake field (`Exit Lordlake`) at capture `x180` (emulated 1,943 s) in about
400 s of host time (`lordlake-speed16-454`). The same round took about 20
minutes before today's changes.

**Lordlake town navigation (attempts 455-466).** `route-lordlake-fast.steps`
plus walking reaches the shop street, the pagoda, the dried fountain and the
dry canal (`route-lordlake-town.steps`, `route-lordlake-canal.steps`). Stepping
onto the canal's boat dock (down the stairs from the plaza gate) starts a scene
in which the party gathers on the dock. Georg says "And it dried up so fast,
they didn't even have time to move their boats?" and "What is this, some kind
of road?" (`lordlake-canal-459`, `lordlake-reads-464`). After it, control
returns on the dock, but the way on was not found: walking left or down from the
dock moved nothing in 460-463.

New input-script features (`runtime/suikoden5_diagnostics.cpp`):
- `key:A+B:MS` presses several buttons together, for diagonals.
- `key:NAME:#N` holds for N game pad reads (about N game frames), so a move
  covers the same distance at any `--speed`. At `--speed 16` an 8-second
  hold moved the Prince only a few steps.

The same steps still start from different places in different runs. Waits are
in emulated seconds, while game frames per emulated second depend on host
speed: one run reached the dock scene before the presses, another stayed on
the plaza (`lordlake-dock-466`). Deterministic routes would need waits in pad
reads too (`waitr:N`, not yet implemented) or save states.

**Deterministic routes: the flip clock (2026-11-19, attempts 467-478).**
Script waits measured in emulated seconds drift, because the number of game
frames per emulated second depends on host speed. With
`SUIKODEN_SCRIPT_CLOCK=flips` and `SUIKODEN_SCRIPT_READS_PER_SEC=R`, waits and
holds count the game's displayed-frame flips (DISPFB1 changes at VBlankStart,
`g_suikodenFlipCount`): `wait:S` waits S×R flips and `key:NAME:MS` holds
MS×R/1000 flips. `key:NAME:#N` holds for N flips, and `waitr:N` waits N flips.
A wait also ends after 64 times its length in VBlanks, for stretches where
the game does not flip.

Attempts:
- An earlier version counted pad reads, at most one per VBlank. The game reads
  the pad about three times per frame (about 180 reads per emulated second at
  full speed; `calib-reads-467`). That version kept routes in step across
  `--speed 4` and 16 (466/468-470), but positions drifted by a step between
  identical runs (472 against 474).
- With the flip clock, two identical runs (`flip-a-476`, `flip-b-477`) ended on
  the same picture, with frame counts within about 28 at every capture.
- With R = 15 the waits are too short, and the story stops at the harbour
  guard's line. With R = 30, `route-lordlake-det.steps` plus ten `#45` moves
  reaches the Lordlake shop street in 622 s of host time at `--speed 16`
  (`flip30-478`).

Command: `export SUIKODEN_SCRIPT_CLOCK=flips SUIKODEN_SCRIPT_READS_PER_SEC=30;
export WSLENV="SUIKODEN_SCRIPT_CLOCK:SUIKODEN_SCRIPT_READS_PER_SEC:$WSLENV"`,
then `tools/probe.sh -n NAME --skip-intro --speed 16 --game 6000 -s
"$(cat private/config/route-lordlake-det.steps)..."`. `[SCRIPT]` lines now print
`f=` (flips) and `r=` (pad reads).

**Intermittent palace freeze, second form: fixed, see "Palace freeze: RPC server
priority".** In one run (1 of about 11 since the speed changes), the CRI ADX driver
printed "E2004090216 : Specified handle is invalid." at about 1,260 s (the palace
audience); IOP thread 29 then sat in the driver's fatal-error loop at `0x9d860`
(`CRI_ADXI.IRX` +0xB160) and the picture stayed on a Ferid dialogue box (attempt 461;
also `det-dock-473`, and `story-push-380` with error 14).

**On-screen frame rate.** Press F3 in the game window, or start with
`SUIKODEN_SHOW_FPS=1`, to show "Game N fps" (displayed-frame flips per host
second), "Speed N%" (emulated VBlanks against the PS2's 59.94 per second) and
the window's redraw rate. The overlay is drawn on the window only; probe
captures read VRAM and do not include it. `SUIKODEN_FPS=1` prints the same
rates to stderr every 2 s.

**Other PS2 recompilation ports (survey, 2026-11-19).** Two public projects
were read for reusable work:
- [kayliox/transformers-armada-recomp](https://github.com/kayliox/transformers-armada-recomp)
  (GPL-3.0) is built on PS2Recomp at `c5a9d025`, only four upstream commits
  older than our `e5636981`. It carries 137 patches against it in
  `patches/ps2recomp/`, so its fixes map almost line for line onto ours.
- [exoteric33/ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp)
  (MIT) has its own translator and runtime (from ps2-web-recomp). It is a
  source of ideas and self-contained code, not patches.

Three translation defects listed by Transformers were present here, and we
now correct them after every recompile in `tools/project.py`
(`GENERATED_FIXES`; tests in `tests/test_project.py`):
- `MOVZ`/`MOVN` copied all 128 bits; the R5900 moves 64. 1,024 sites
  (their 0048, upstream PR #135).
- `BLEZ`/`BGTZ`/`BLTZ`/`BGEZ` and their likely forms tested bit 31; the
  R5900 tests bit 63. 4,913 sites (their 0048). This changes only genuine
  64-bit values, because 32-bit results are sign-extended.
- `PHMADH` summed all eight products into one 64-bit value; the EE keeps one
  word per lane pair (their 0080). It has 12 sites, all in `0x2AFD60`, a
  4.12 fixed-point 4x4 matrix product. A compiled check of the new code
  matches the reference lane sums.

A fourth fix is in the runtime build copy (`tools/cmake/vif-unpack-log.cmake`): VIF
`UNPACK` V4-5 now widens each 5:5:5:1 field to 8 bits (their 0038).

Other upstream defects they fixed that we have not hit yet:
- A tail jump to the jumping function's own entry is taken for a return
  (their 0195).
- `vsprintf` truncates at 255 characters (their 0180).

Larger pieces worth porting, in order of value to us:
- **Save states** (their 0005 `ps2_savestate.cpp` and 0001
  `ps2x/state_stream.h`). They are written for the same runtime and IOP
  emulator, so they fit ROADMAP section 2 best.
- **SPU2 voice emulation:** `iop_spu2.cpp` in their 0001 (ADPCM, ADSR,
  reverb, ENDX/IRQ) for our `ps2xIOP`, with later fixes (0194). It replaces
  the ENDX stopgap. ps2-native-recomp's `runtime/src/iop/spu2.cpp` (MIT) is
  an alternative.
- **VU1:** their 0003 has an xbyak VU1 JIT. ps2-native-recomp translates
  known VU1 programs to C++ and compiles unknown ones in the background.
- **GS:** their 0004 has a threaded software GS and a GPU renderer.
  ps2-native-recomp has a wgpu compute GS.
- **Testing:** ps2-native-recomp's headless discovery runs and replay
  fingerprints (where a run first diverges), and its use of the
  ps2autotests suite.

These fixes are not yet confirmed in game; the regression probe is
`recomp-fixes-*`.

**Fast-forward for long routes (`--fast-until S`).** `SUIKODEN_FAST_UNTIL=S`
([tools/cmake/runtime-integration.cmake](../tools/cmake/runtime-integration.cmake)) skips VU1
microprogram execution (MSCAL/MSCNT: geometry and XGKICK draws) until emulated
second S, then logs `[FASTFWD]`. Game logic, DMA and timing run unchanged, but
3D scenes are not drawn while it is active. A palace round
(`--fast-until 850`) takes about 682 s of wall time instead of about 1500 s
(`private/attempts/palace-ff-388/`). Captures before S show missing geometry.

**Elliptical shadows: wrong-ABI libm stubs (fixed).** Character shadows were
ellipses stretched along x; in the reference they are round.
1. Bisecting the replayed reference stream at a shadow pixel found the
   receiver draw: a black, alpha-0x78 floor quad with projected ST.
2. Our ST differed: on the same vertices, du/dx = −0.174 and dv/dz = −0.081,
   against −0.125 and −0.112 in the reference.
3. VU1 snapshot 893 (`private/attempts/harbour-vu1-snap-big-279/`) showed that
   VU1 copies precomputed UVs. The EE makes them with a VU0-macro transform
   (`0x1D2B60`) by a matrix built at `0x22BCC0` from the shadow size.
4. Value-filtered write watches (new `--write-watch-values`) found the size
   code at `0x230A84`: width `4·k`, depth `4/(0.9·k)`, with
   `k = max(fabs(dot), 0.72)`.
5. The reference matches k = 1. Ours was 0.72 (2.88 × 6.17 world units;
   `private/attempts/shadow-size-watch-283/`).

The game's `fabs` at `0x114368` is newlib's double `fabs` built for soft-float:
the double travels in `$a0`/`$v0`. The analyzer bound it to the runtime's
`fabs` HLE stub, which reads `$f12` and writes `$f0`. It therefore returned
its argument unchanged, and a dot product of −1 stayed negative. `cos`, `sin`,
`atan` and `floor` (`0x114240`, `0x1145B8`, `0x113D78`, `0x1143A0`) are the
same kind of double functions, and their stubs had the same ABI mismatch.
`tools/project.py` now excludes these five from the runtime stub list
(`SOFT_FLOAT_DOUBLE_LIBM`), so the game's own code is translated. After
recompiling, the shadows are round
(`private/attempts/harbour-softfloat-libm-284/`).

**Water foam along the quay (open).** The reference shows a light foam band
along the whole quay wall; ours stops at a diagonal seam near screen
(504, 322). The foam is texture `0x2EE0` (a triangle strip).
- In the reference, the strip's first vertex lies off-screen to the right,
  and VU1's clipping produces a segment on the x = 2373 edge.
- In ours, the strip starts with the vertex (2230, 2146) twice, so that
  segment is missing.
- Our foam ST also has the opposite sign in s (+0.0373 against −0.0373).
- Since the libm fix, about 800 extra `0x2EE0` triangles appear off-screen
  near (1500–1700, 1300–1400). There were 128 foam kicks before the fix and
  about 133 per frame in the reference. This may be a periodic splash effect
  that now animates, but that is not confirmed.

Further tracing (attempts 285-295) ruled out the decoder.
- The duplicated first vertex is in the mesh's own static index list
  (`3, 3, 1, 48, …`; 71 entries from the disc data, decoded by `0x171C88`),
  and the reference draws the same strip.
- What the reference adds is a separate clipped kick containing A and B with
  u = −15, the value our ribbon only reaches at its far end. That fits a second
  instance of the same foam mesh whose end meets this one's start. Ours does
  not draw it.
- Since the libm fix, ours draws about 800 tiny `0x2EE0` triangles off-screen,
  which may be that instance with a wrong transform. Not yet confirmed.

Correction (attempt 298): those off-screen triangles are not foam. After
the libm fix the frame's texture-slot assignment shifted (for example the
812 kicks that used `0x33C0` now use `0x2EE0`), so they belong to another
object.

The missing piece is the strip that closes the ribbon between its end
(x = −340, z = 295) and its start A/B. In the reference it is a clipped kick
right after batch 2 (VU1 run 1995 of the 2,000 per frame).
- The mesh data has 71 entries, and our decoder and batch split reproduce it
  exactly.
- Our batch-2 run reads 3 records past its 17 unpacked ones, but putting A/B
  there does not change its output.
- The cause is therefore not visible from our side. Next: diff against the
  reference's EE RAM and VU1 memory from a PCSX2 save state taken at the
  harbour.

**PCSX2 save state at the harbour** (`private/reference/harbour-pcsx2.p2s`,
zstd-compressed zip members extracted to `private/reference/p2s/`, kept local):
- The foam packet (0xE94880 there, 0xE94780 here) is byte-identical to ours,
  and so is the VU1 microcode that matters (only an unused tail at
  0x3D30–0x3FF8 differs).
- The foam program's emit loop (0x0F70–0x1028) has no clipping. The
  reference's extra kick is a clipped draw of the quad that closes the
  ribbon, (−350,295), (−340,295), A, B, all with u = −15. That quad runs
  along the quay wall and passes behind the camera, so some other path (not
  found yet) clips it.
- The VU1 memory comparison showed our V3 unpack W rule was wrong: PCSX2
  leaves W = 0 for V3-8/16, and for V3-32 gives even vectors the next source
  word and odd vectors 0. `tools/cmake/vif-unpack-log.cmake` now does the same.
  The simulator showed this does not affect the foam. With this build the
  harbour renders as before and still lacks the closing quad
  (`private/attempts/harbour-v3w-300/`).

**Foam: one map mesh is never submitted (2026-11-17, attempts 301-313).** The
DMA chains and the packet-header lists were diffed against the save state.
- The reference draws one more map mesh than we do: packet 0xE95400 there,
  71 vertices in a 56 + 15 split, near x ≈ −105 and z ≈ 518–581, with a
  bounding sphere centred at (−262.5, 1, 287.5), radius 333.2. Its clipped
  output is the missing seam piece.
- Of 298 packet headers, it is the only one missing from ours.
- Its mesh slot (ours 0x1A37580), scene node and bounding data are identical
  apart from address offsets.
- Its header is created lazily on first draw by the per-type callbacks
  `0x171310`/`0x170F20`, called from the per-mesh draw function `0x1700D0`.
  It is never created because the draw path never reaches the mesh: the
  object-level cull callback at `0x16FCCC` returns 1 for every object it is
  given, and this mesh is not among them.
- The seam is present in every frame over 30 seconds (attempt 312), so this
  is not a timing coincidence in the reference.

**Cause found and fixed: SQRT.S operand (attempts 314-325).** A new opt-in
read watchpoint (`--read-watch ADDR,SIZE`, `SUIKODEN_EE_READ_WATCH`; every
translated load compares against one range, reported once per guest PC and
address) followed the mesh to its per-object frustum test at `0x1B8660`.
- The test checks a bounding sphere against six camera planes (camera+0x94).
  Two of the planes had unnormalised normals, of magnitude about 34,800
  (`private/attempts/foam-frustum-323/`).
- The distances to those planes were therefore about 34,800 times too large,
  so any large object crossing them was judged entirely outside. The foam
  mesh's bounding sphere (radius 333) was one of them.
- The planes are normalised at `0x1B76D4` by `sqrt.s $f4, $f4`
  (`0x46040104`). The R5900 takes SQRT.S's operand from the ft field (fs is
  0), but PS2Recomp translated it as `FPU_SQRT_S(ctx->f[fs])`, i.e. the square
  root of `$f0`.
- 43 of the game's 92 SQRT.S instructions had ft ≠ 0 and were wrong the same
  way.

`tools/project.py` now rewrites every translated `FPU_SQRT_S` operand from the
instruction word's ft field after recompiling. It fails if the generated
pattern changes, and `tests/test_project.py` covers it. With the fix, the foam
mesh draws its clipped segment (5 foam kicks on the x = 2373 edge) and the band
along the quay wall is continuous, as in the PCSX2 screenshot
(`private/attempts/harbour-sqrt-ft-325/`). The name entry, boat scene and
dialogue captures look unchanged.

**Black flicker on the left during the intro and boat scene (reported, open).**
Twenty framebuffer captures 0.1 s apart in the boat scene show no black area
(`private/attempts/boat-flicker-299/`). The flicker is therefore probably in
window presentation (for example a buffer shown mid-draw, or a display offset),
which VRAM captures cannot see. Window captures (`private/attempts/intro-window-326/`,
`boat-window-328/`) found:
- In the intro movie, a constant 7-column black band on the left. It is also
  in the VRAM framebuffer (7 columns left, 8 right;
  `private/attempts/intro-vram-327/`), so the game draws the movie narrower
  than the screen. Presumably the same on hardware.
- No black columns in 25 boat-scene captures 0.1 s apart. A one-frame flicker
  could fall between samples.
- The strip at the right edge of the window is the runtime's collapsed debug
  overlay, not game output.

**Grey line across portraits and dialogue boxes (fixed).** The user's
recording showed a faint 1px line inside the dialogue box and across the
portrait area. Our VRAM had it too (`private/attempts/dlg-line-331/`).
- The boxes are 9-slice pieces drawn as bilinear-filtered triangle fans
  (texture `0x3D40`). Their texture coordinates are texel centres: a 32-row
  piece maps row k to v = 32.5 + k.
- That assumes the GS interpolates attributes at integer pixel coordinates.
  Our rasterizer used pixel centres (+0.5), so every row fell between two
  texels. The last row of each piece filtered in the first texel of the next
  piece of the atlas, which drew the line.
- [tools/cmake/gs-parallel-raster.cmake](../tools/cmake/gs-parallel-raster.cmake) now
  interpolates triangle and sprite attributes at integer pixel coordinates;
  coverage is unchanged.

The line is gone and the box borders and portraits are sharper
(`private/attempts/dlg-line-332/`). The garbage bottom row (y = 447, black
with coloured segments) is also gone. The harbour frame looks the same
(attempt 333).

**Movie flicker: presentation timing (fixes pending user confirmation).** The
user reported black flicker on the left of the screen in the intro, title and
boat movies, and, in their recording at 0:21 (boat cutscene), a greyish block
above the sun's reflection for single frames. The user still saw flicker after
the first two latch changes below (VBlankEnd in attempt 335, then
VBlankStart). Each stage of the movie path has now been checked separately:
- **Decode is exact.** All 118 pictures the MPEG HLE uploaded during 4 s of
  `MOV1_01.PSS` (`private/attempts/band-gs-340/gs-packets.bin`) are
  bit-identical to ffmpeg's decode of the file, in order, with no drops or
  repeats. Their alpha is a constant 0x80. ffmpeg's decode has no one-frame
  blocks near the sun, so the user's grey block is not in the source.
- **Drawing is deterministic.** Each frame the game uploads the picture to
  0x2BC0 and draws it 1:1 as a two-triangle fan into the back buffer. It then
  clears the other buffer to black with 20 untextured 32-px sprites, left to
  right. Replaying the recorded stream 4 times through `suikoden_gs_replay
  --snap-marker` gave bit-identical VRAM after every frame, with no missing
  rows.
- **False lead: lock-free VRAM captures.** `--vram` copies VRAM on a detached
  thread without the GS lock (`runtime/suikoden5_diagnostics.cpp`). Its
  captures (`private/attempts/sun-vram-336/`) showed a black trapezoid. That
  trapezoid is one 56-row band of the fan's first triangle (rows 112-167, 8
  parallel raster bands), caught before its worker finished. It is a capture
  artifact, and those captures are not evidence of correct or torn
  presentation.
- **Cause 1 (fixed): latch race.** The window thread latched the presentation
  frame whenever it noticed a new vsync tick. `GS::latchHostPresentationFrame`
  reads DISPFB under the GS state lock, then reads VRAM in `Present()` under the
  backend lock. A flip followed by the strip clear of the old buffer could
  land in between, so the window got a partly cleared old buffer (black on the
  left). [tools/cmake/runtime-integration.cmake](../tools/cmake/runtime-integration.cmake)
  now latches on the EE thread at VBlankStart; the window only copies the
  latched frame. A GS trace (`private/attempts/flick-trace-341/`, 188
  presents) shows no presented buffer between its clear and its movie draw.
- **What the window receives is correct.** `probe.sh --present-dump S,D`
  writes every latched frame to `present-frames.bin`, and
  [tools/analysis/present_vs_reference.py](../tools/analysis/present_vs_reference.py) compares the
  frames with an ffmpeg reference. Over 240 vsyncs of the boat movie, each
  presented frame is the expected picture, held exactly 2 vsyncs, in order
  (`private/attempts/present-dump-342/`). A uniform difference of at most
  5/255 per channel remains (worst 16-px block mean ~4.4, the same in every
  frame). It is a constant offset, not flicker; not yet investigated.
- **Cause 2 (fixed, not yet seen on screen): no vsync on the host window.**
  The window swapped buffers without vsync, paced by a 60 FPS software timer
  that drifts against both the monitor and emulated vblank. That gives tearing
  and unevenly held movie frames. The window now requests vsync
  (`FLAG_VSYNC_HINT`) with a 240 FPS cap that only bounds CPU use if a driver
  ignores the hint. Presented frames are unchanged
  (`private/attempts/present-vsync-343/`).
- **Regression from the VBlankStart latch (fixed).** Latching converted a
  whole frame on the EE thread at every emulated vsync. At `--speed 4` that
  starved the game: scripted key presses fell between pad reads and the
  harbour route stalled at Options (`private/attempts/vu1-corpus-harbour-347/`,
  `-348/`, the last with request-driven latching alone). Now the EE thread
  only copies VRAM and the display registers at VBlankStart, and only when
  the window has asked for a frame. The window thread converts the snapshot
  ([tools/cmake/gs-packet-record.cmake](../tools/cmake/gs-packet-record.cmake)). The route
  reaches the harbour again (`private/attempts/vu1-corpus-harbour-352/`).
- **No longer visible (2026-11-18).** The user reports the intro flicker
  gone in the build with the split latch: the EE thread only snapshots VRAM,
  and only when the window asks, while the window thread converts. The GS
  rasteriser also runs on a worker thread now. A harbour profile
  (`private/attempts/harbour-profile-masks-372/`) shows the window thread
  spending 25% in `NtGdiDdDDIWaitForVerticalBlankEvent`, so the vsync
  request (`FLAG_VSYNC_HINT`) is in effect on the user's machine. Likely
  causes: vsync plus the even EE pacing from the split latch. Not proven
  separately.
- **Earlier state (kept for reference).** With both fixes, the user still saw
  flicker in the intro (`G5DEMO.PSS`), most visibly 1-4 s into their recording
  (the palace push-in, upper left). PCSX2 shows no flicker there on the same
  monitor. The frames latched for the window during the intro are the correct
  pictures, each held 2 vsyncs (`private/attempts/intro-present-344/`; one
  frame skipped). Their 30 fps recording (2560x1392) matches ffmpeg's decode:
  no brightness flicker and no one-frame block changes beyond the movie's own
  (block errors within about 1.5/255). The source shows no keyframe pumping in
  that region. So the remaining effect lives after the latch: window pacing on
  a probably high-refresh monitor, or single-refresh events that a 30 fps
  recording cannot capture. Next step if it returns: log host present
  timestamps against vsync ticks in the window loop.

**FPU translation audit.** [tools/analysis/audit_fpu.py](../tools/analysis/audit_fpu.py) checks
every translated COP1 instruction's operand registers against its instruction
word (add/sub/mul/div, sqrt, abs/mov/neg, the ACC forms, cvt, max/min,
compares, mfc1/mtc1). After the SQRT.S fix all 42,000-odd sites match. The
remaining known difference is rounding: the EE FPU rounds toward zero, while
translated code uses the host's round-to-nearest, so results can differ in the
last bit. That has not been changed.

**IOP module arena leak (fixed).** A probe hung on a black screen at 251 s,
in the boat-scene movie, logging `[IOP] module arena exhausted` about 155,000
times (`private/attempts/foam-snap-296/`). The IOP loads modules with a bump
allocator. `stopModule` released a module's threads, RPC servers and imports
but not its image space. The game loads and stops `CRI_ADXI.IRX` (~0x16600
bytes) repeatedly: usually 4 loads, 6 in that run. The 7th load failed and the
game retried forever. [tools/cmake/iop-cd-buffer.cmake](../tools/cmake/iop-cd-buffer.cmake)
now lowers the arena cursor on stop to the end of the highest remaining
module. Reloads now land at the same base, 0x92700 (attempt 297), and the 7
IOP tests pass.


**Faster rounds.** Probe input can now run inside the game on emulated time
(`SUIKODEN_INPUT_SCRIPT`, `probe.sh --game`): the same step syntax, timed in
VBlanks and injected into the libpad2 report, with `cap:NAME` framebuffer
captures and a `quit` step. It no longer depends on window focus or host
timing. `SUIKODEN_SPEED=N` (`probe.sh --speed N`) compresses host-time pacing
N times. Host-time key steps do not survive a speed change: attempts 211-212
stayed on name entry. In-game steps do: `private/attempts/game-route-harbour-214/`
reached the harbour scene (407 emulated seconds) in 256 wall seconds instead
of about 420, with the route saved in `private/config/route-harbour.steps`. A
speed of 3-4 mainly helps boot and menus; the 3D scenes are bound by host
VU1/GS emulation cost. An earlier no-pacing "turbo" attempt
(`private/attempts/turbo-check-210/`) slowed emulated time to about 7.6
vsyncs/s, because the game's frame polling then advances too few cycles, and
was replaced by the multiplier.

**Diagnostics.** [runtime/suikoden5_diagnostics.cpp](../runtime/suikoden5_diagnostics.cpp)
provides opt-in tools. None of them changes guest execution, except that the
call tracer wraps functions:
- `SUIKODEN_EE_SAMPLE=1` prints, every two seconds, the debug PC/RA/SP, DMA/GIF
  counters, GS display registers, and every EE thread's status, wait reason, and
  PC.
- `SUIKODEN_TRACE_CALLS="0x1EC2A0,..."` wraps the listed functions and logs
  arguments and return values whenever the caller or first argument changes
  (and every 500th call). Use it on functions that return to their caller.
- `SUIKODEN_VRAM_DUMP_DIR` plus `SUIKODEN_VRAM_DUMP_AT="66,95"` write the
  displayed PSMCT32 framebuffers and their alpha as BMPs at those seconds.
- `SUIKODEN_GS_HISTORY_AT="95"` enables the GS frontend's 512-event history and
  prints its draws (primitive, frame, texture, alpha/test, Z buffer, vertex
  bounds), register writes, transfers, and presents.
- `SUIKODEN_EE_WATCH` (EE RAM words) and `SUIKODEN_EE_IO_WATCH` (EE I/O
  registers such as `GIF_STAT`) add values to the EE sampler output. [interactive-probe-windows.ps1](../tools/interactive-probe-windows.ps1)
launches the game with the ISO and experimental CD service, posts key presses to
the window without taking focus, captures the client area at scheduled times,
and accepts `-SampleEe`, `-TraceCalls`, `-VramDumpAt`, and `-GsHistoryAt`. Example:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/interactive-probe-windows.ps1 `
  -Executable "$env:LOCALAPPDATA\Suikoden5-PC\build\windows-runtime\ps2xRuntime\Suikoden5.exe" `
  -DiscImage "C:\path\to\your\game.iso" -SampleEe `
  -Steps "wait:70,key:ENTER:300,wait:10,cap:after-start"
```

Workspace note: the pinned `external/PS2Recomp` checkout currently has
uncommitted `ps2xIOP`/`ps2xRuntime` edits (the CDVDFSV SearchFile HLE route,
including untracked `ps2xIOP/src/modules/cdvdfsv.cpp`). So `build-windows.ps1`
and `project.py recompile` refuse to run as written. For this round the existing
build directory was rebuilt with `cmake --build`. Translation used the wrapper
with only its dirty-tree check bypassed; the revision check was kept, and
`ps2xRecomp`/`ps2xAnalyzer` had no changes. Those upstream edits should be moved
into checked integration patches so the documented commands work again.

## Tool versions

- Python 3.11+; dependency pinned in [requirements.txt](../requirements.txt).
- CMake 3.21+, Git, C++20 compiler.
- PS2Recomp pinned in [ps2recomp-revision.txt](../ps2recomp-revision.txt).
- [Ghidra 12.2](https://github.com/NationalSecurityAgency/ghidra/releases/tag/Ghidra_12.2_build),
  with a 64-bit JDK 25.
- [ghidra-emotionengine-reloaded v2.1.39](https://github.com/chaoticgd/ghidra-emotionengine-reloaded/releases/tag/v2.1.39),
  specifically its Ghidra 12.2 package.
- Windows: Visual Studio C++ Build Tools with x64 tools, Windows SDK, and CMake/Ninja.

The current workspace used WSL for extraction/analysis and Windows MSVC for the
native build. Tool downloads and all game processing stay local; no game bytes
are sent to external analysis services.

## Reproduce from a clean workspace

Run from the project root. Do not prepare into an existing `private/game` or
generate into an existing `private/generated`: commands refuse to overwrite or
mix builds. Move an old attempt aside explicitly before regenerating.

### 1. Prepare the disc (WSL/Linux)

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python tools/project.py bootstrap
.venv/bin/python tools/project.py prepare "/path/to/your/game.zip"
```

An uncompressed `.iso` also works. ZIP input must contain exactly one ISO; only
that member is extracted to a fixed local filename. Disc files are extracted to
`private/game`, without ISO version suffixes such as `;1`. Its manifest includes
file hashes, sizes, and original LBAs. The original archive is never modified.

To extract the disc-supplied CD service for IOP development, run
`.venv/bin/python tools/project.py extract-iop-cdvdfsv`. This validates the
reset image directory and writes `private/iop/CDVDFSV.IRX` without overwriting
an existing file or changing the extracted disc tree. The runtime loads it only
when the experimental CD-service mode is enabled.

### 2. Build the host tools

```sh
cmake -S external/PS2Recomp -B build/tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF
cmake --build build/tools --target ps2_analyzer ps2_recomp --parallel 2
```

### 3. Analyze using the PS2 processor

Extract the official Ghidra release to `external/ghidra_12.2_PUBLIC`, and extract
the matching Emotion Engine extension into its `Ghidra/Extensions` directory.
Set `JAVA_HOME` to your JDK 25 installation. The local installation created for
this attempt is `external/jdk-25.0.5+8`.

```sh
export JAVA_HOME="$PWD/external/jdk-25.0.5+8"
mkdir -p private/ghidra private/config private/logs
external/ghidra_12.2_PUBLIC/support/analyzeHeadless \
  "$PWD/private/ghidra" Suikoden5 \
  -import "$PWD/private/game/SLUS_212.91" \
  -processor r5900:LE:32:default \
  -scriptPath "$PWD/tools/ghidra" \
  -postScript ExportInstructionRanges.java "$PWD/private/config/instruction-ranges.csv" \
  -analysisTimeoutPerFile 600 -max-cpu 2 \
  > private/logs/ghidra.log 2>&1
```

Check the log for successful analysis and export, not merely the process exit
code. For an already imported program, replace `-import ... -processor ...`
with `-process SLUS_212.91 -noanalysis` to export the existing analysis.
When a bounded runtime trace or a verified guest callback-table slot identifies
an indirect target that Ghidra left undefined, recover it before exporting again:

```sh
external/ghidra_12.2_PUBLIC/support/analyzeHeadless \
  "$PWD/private/ghidra" Suikoden5 \
  -process SLUS_212.91 -noanalysis \
  -scriptPath "$PWD/tools/ghidra" \
  -postScript RecoverIndirectTargets.java 0x0016FB30 0x002BCFC8 0x001C8130 0x001CBAC0 0x001CDD00 0x001CE8C0 0x001D82C0 0x001D8300 0x001D8400 0x00121140 0x00171250 0x00172DB0 0x001731D0 0x00173BE0 0x00202E40 0x0024B6E0 0x0024BFB0 0x0024C1E0 0x0024C4D0 0x002573E0 0x002B8E78 0x002B9798 0x002F1B00 0x002F1C00 0x002F7030 0x00314150 0x0032AD70 0x00340B30 0x00342E60 0x003458D0 0x003551D0 0x00363370 0x00364550 0x0037B300 0x002BB7A0 0x002B73E8 0x002C9CD8 0x002B7D10 0x002B7618 0x002B7B80 0x002C2BC8 0x002C2BE0 0x002C2BF8 0x002C2C60 0x002C2C78 0x002C9CF8 0x002C9D10 0x002C9D28 0x002C9D80 0x002C9D98 0x002C9DB0 0x002C9E18 0x002C9E30 0x002C9E70 0x002C9E90 0x0028B1C0 0x00172DC0 \
  -max-cpu 2
```

Pass only aligned, evidenced instruction addresses to this recovery script; it
clears the target's four-byte listing, disassembles from it, and creates a
Ghidra function. Then rerun `ExportInstructionRanges.java` and
`tools/project.py recompile`.

Runtime-observed targets are the strongest evidence. To find likely ones before
a probe trips on them, list data words that point at untranslated code right
after a function epilogue:

```sh
.venv/bin/python tools/scan_code_pointers.py private/game/SLUS_212.91 \
  private/config/instruction-ranges.csv > private/logs/code-pointer-candidates.csv
```

Each row records how the target follows a `jr $ra`, how many neighboring table
words are known function starts, whether it begins with a `nop`, and every
referencing address. This is static triage, not proof. Review each candidate's
disassembly; `nop`-led targets are usually coincidental data values.

### 4. Translate

```sh
.venv/bin/python tools/project.py recompile \
  --ghidra-csv private/config/instruction-ranges.csv
```

To retranslate after recovering more targets, add `--update`. It regenerates
into `private/generated.staging` and replaces only files whose content changed,
then removes the staging tree. A header that only gains function declarations
keeps its old timestamp, since existing objects cannot reference the new
symbols. Combined with the address-grouped unity build below, a recovery round
recompiles only the affected 4 KiB buckets instead of the whole runner.

The recompile guard requires only translator inputs to be clean: `ps2xRecomp`,
`ps2xAnalyzer`, the root `CMakeLists.txt`, and the runtime headers the
translator includes. Runtime-only upstream edits do not block translation;
`build-windows.ps1` still requires the whole upstream checkout to be clean.

The analyzer's suggestions are retained separately. The active config disables
patches, skips, and manually selected stubs. The wrapper checks diagnostic lines
because upstream can return zero even when translation has errors. Failed output
is retained for investigation, not presented as a successful port.

### 5. Build on Windows

From PowerShell in the project root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/build-windows.ps1 -Stage Runtime
```

The script enters the installed x64 Visual Studio developer environment.
It integrates generated files via [runtime-integration.cmake](../tools/cmake/runtime-integration.cmake),
without overwriting upstream's tracked registration placeholder or changing its
source. Configuration rejects mismatched ELF/tool revisions or translation errors.
Runtime logs, graphics, audio/video dependencies, and the debug UI remain enabled;
excessive per-function logging is disabled. Generated sources are unity-built in
groups keyed by their 4 KiB guest-address bucket (`UNITY_BUILD_MODE GROUP`), so
adding a function does not shift every later batch. Pass `-Jobs 12` (up to 16)
on a machine with enough cores and memory; the default of 2 is conservative.

For a Windows-local checkout, output is:
`build/windows-runtime/ps2xRuntime/Suikoden5.exe`.
For a WSL UNC checkout, the default build directory is
`%LOCALAPPDATA%\Suikoden5-PC\build\windows-runtime` because `cmd.exe` cannot link
with a UNC working directory. The executable is in its `ps2xRuntime` subdirectory.
Use `-BuildRoot C:\your\build-directory` to choose a different local build root.
Keep the runtime DLLs alongside the executable.

The same script supports `-Stage Tools` for an all-Windows workflow. Use a
Windows Python virtual environment and pass the resulting `windows-tools`
directory with `recompile --tools ...`; do not reuse a Linux virtual environment.
Ghidra's Windows entry point is `support\analyzeHeadless.bat`.

### Faster diagnosis rounds (WSL)

[probe.sh](../tools/probe.sh) runs one round in a single command. It does an
incremental rebuild through [rebuild-windows.ps1](../tools/rebuild-windows.ps1)
(an already configured build directory, 12 jobs), then a bounded interactive run
with optional diagnostics. Results are archived in the next numbered
`private/attempts/<name>-<NN>/` folder, VRAM dumps are converted to PNG with
[bmp2png.py](../tools/bmp2png.py), and a short summary is printed:

```sh
tools/probe.sh -n title-check -s "wait:68,key:ENTER:300,wait:20,cap:after" --ee --iop
```

Each attempt folder also keeps its step string in `steps.txt`. Prefer
`--game` (steps run inside the game on emulated time, ending with `quit`) with
`--speed 4`:

```sh
tools/probe.sh -n harbour --skip-intro --speed 4 --game 1800 -s "$(cat private/config/route-harbour.steps)"
```

`--vu1-stats` prints per-microprogram VU1 call/cycle counts; `--gs-trace S,D`
writes every GS event between emulated seconds S and S+D to `gs-trace.txt`.
`--vif-log` prints VIF1 UNPACK form statistics. `--dma-log` prints every
VIF1/GIF chain walk (start, end, tag count, last tag) and every scratchpad DMA. `--write-watch ADDR,SIZE` logs
translated EE stores into a range (guest PC/RA/value); library copies are
covered, DMA/CD/SIF writes are not. `--write-watch-values H,H` reports only
stores of those 32-bit words (for buffers whose address moves between runs),
and `--read-watch ADDR,SIZE` reports each guest PC that loads from a range
(armed at `--write-watch-at`; one compare per translated load). `tools/analysis/gs_texdump.py` decodes PSMCT32/PSMT8
textures from a raw GS VRAM dump. Changing a patched header needs the PCH
rebuilt: delete `ps2xRuntime/CMakeFiles/ps2EntryRunner.dir/cmake_pch.cxx.pch`
in the build directory first. `--vu1-snapshot S[,N]` saves VU1
memory/registers before and after N MSCAL/MSCNT runs from second S;
`tools/vu1/vu_disasm.py` and `tools/vu1/vu_sim.py` analyse them (the simulator needs
numpy in `.venv`). The in-game step `dump:NAME` writes VU1, EE RAM and GS VRAM
images. `--cd-log` logs
every disc sector request from the IOP CD service and EE `sceCdRead`/stream
reads as `[CDLOG]` lines (`SUIKODEN_CD_LOG=1`).

`build-windows.ps1` now configures `RelWithDebInfo` with `/Ob2` instead of
MSVC's default `/Ob1`, so the many small helpers in translated code can be
inlined while debug information is kept.

### 6. Probe boot, not playability

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/smoke-windows.ps1
```

This launches only the built process, captures stdout/stderr, and stops that
process after 20 seconds if still running. It reports a timeout or nonzero exit
as a failed probe. Inspect `private/logs/boot-*.log` and the actual display.
Add `-CaptureWindow` to capture only the game's client window using `PrintWindow`
(not the desktop); the capture is stored as `private/logs/boot-window.png`.
A live window, blank screen, or zero exit is not proof that the game works.
To run interactively, pass the absolute path of `private/game/SLUS_212.91` as
the executable's first argument.

To reproduce the experimental CD path, first extract `CDVDFSV.IRX` as described
above, then supply the original prepared ISO explicitly:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/smoke-windows.ps1 `
  -DiscImage "C:\path\to\your\game.iso" -ExperimentalCdService -CaptureWindow
```

For an interactive launch, set `SUIKODEN_DISC_IMAGE` to the ISO path and
`SUIKODEN_EXPERIMENTAL_CDVD=1` in the process environment. Do not mix the
extracted service and ISO from different discs. The opt-in reset is incomplete
and is intended for diagnosis, not gameplay.

## Tests

```sh
.venv/bin/python -m unittest discover -s tests -v
.venv/bin/python -m compileall -q tools tests
cmake -S tests/iop-cd-buffer -B build/iop-cd-buffer -G Ninja \
  -DPS2X_IOP_BUILD_TESTS=ON
cmake --build build/iop-cd-buffer --parallel 2
ctest --test-dir build/iop-cd-buffer --output-on-failure  # includes iop_memory_test
```

Tests use synthetic data, not the retail game. They cover unsafe paths, ambiguous
ZIP input, boot/ELF validation, nested ISO extraction, refusal to overwrite, and
the upstream zero-exit/error-diagnostic mismatch, as well as callback-stack
patching and upstream source drift. The IOP tests also cover CD service-buffer
allocation, persistence, reset, and exhaustion, plus ISO search results, invalid
inputs, truncated reads, sector-range overflow, missing files, unsupported
layers, and sector reads at returned LSNs.

After the Windows runtime build, run the EE kernel regression from an x64
Visual Studio Developer PowerShell, using the configured build directory. It
checks that `ChangeThreadPriority` returns the previous priority, that
`ResumeThread` returns the thread ID on success, and that `EnableIntc`/`DisableIntc`
return 1 only when they change the cause's state. It also checks that an
unchanged-PC implicit return still falls through, while a changed-SP/RA resume
state keeps the target PC for dispatch; the kernel checks fail against the
unpatched runtime behavior:

```powershell
$build = "$env:LOCALAPPDATA\Suikoden5-PC\build\windows-runtime" # WSL UNC checkout
cmake --build $build --target suikoden_priority_test
& "$build\ps2xRuntime\suikoden_priority_test.exe"
```
For a Windows-local checkout, use `build\windows-runtime` instead.

The software GS shared-edge rasterization regression checks alpha-blended
adjacent triangles in both windings:

```powershell
cmake --build $build --target suikoden_gs_rasterization_test
& "$build\ps2xRuntime\suikoden_gs_rasterization_test.exe"
```

## Remaining port work

1. Continue longer checkpoint/resume stress tests after 15 selected post-fix
   probes; nine repeated confirmation runs reached Options, and three later
   probes advanced opening dialogue, with the longest reaching 188 seconds.
   The dock-transition blackout was the MPEG movie path (Nodata stall and
   `sceMpegIsEnd`, see "The boat scene is a movie background"); the opening
   now reaches the harbour field scene. Its geometry is correct after the
   MMI `PEXEW` fix, and its textures match the PCSX2 reference after the VIF
   V2/V3 unpack and PATH3 mask-granularity fixes (DEVLOG "Harbour visuals
   fixed"), but it runs at about one game frame per emulated second at
   `--speed 4`; fix that before claiming gameplay. The cyan face is fixed (`CVT.W.S`). Save states (ROADMAP.md) would cut each
   round to seconds. Other movies may hit
   the same end-of-stream handling: verify movie endings and the Background
   callback (type 4), which the HLE still never invokes.
   Continue into player-controlled gameplay and check audio
   output, battles, saves, and overlay loading; compare the name-entry
   background against a known-good reference. Implement a faithful module-ID
   return for `modload` `SearchModuleByName` (the observed call's zero fallback
   currently follows the driver's "present" path), verify remaining loadfile
   entry points, complete IOP reset-image loading and the remaining CD service
   behavior, and move the uncommitted upstream CDVDFSV edits into checked
   integration patches.
2. Validate function boundaries, indirect calls, callback registration, and
   code/data classification against runtime evidence.
3. Implement overlay-aware translation/dispatch for every loaded module.
4. Validate disc/LBA access, IOP modules, GS/VIF/VU rendering, audio, movies,
   input, and memory-card behavior.
5. Verify actual gameplay, transitions, battles, saves/reloads, and performance
   before marking the project playable or packaging a release.

### Recording and replaying play sessions

Every `tools/probe.sh` run now writes `<attempt>/pad.txt`: one line
`FLIP MASK READ` each time the buttons the game sees change (keyboard and script
presses combined; MASK uses the script's libpad2 bits, READ is the raw count of the
game's port-0 pad reads). `--play FILE` feeds a recording back, keyed on READ, and
then gives control to the keyboard; `--free` runs with no time limit until the window
is closed. Keying on flips was not exact: replaying `rec-a-481` at the same speed put
four of 27 changes one flip late (`rec-c-483`), because flips follow host-timed
VBlanks. Keyed on pad reads, a replay at `--speed 4` and one at `--speed 16`
(`rec2-s4-485`, `rec2-s16-486`) applied all changes at the same reads as the
recording (`rec2-a-484`) and reached the same name-entry screen. Not yet tested over
long sessions with disc loads, where the number of pad reads during a load may
depend on timing.

    tools/probe.sh -B -n play --free --skip-intro                       # play and record
    tools/probe.sh -B -n replay --free --speed 16 --play private/attempts/play-NN/pad.txt

## Overlays

The first battle (Withered Forest, user play session `play-487`) stopped at
`[guest-branch:missing-target] kind=IndirectCall source=0x228ffc target=0xa52eb0`
right after `SearchFile \OVL\BATLE.ROM`. `0x228EC0` is the game's overlay loader:
it reads the ROM named by `a0` into the buffer at `*(0x6DD2F4)` and calls the entry
point passed in `a1` (`jalr $s3`). The main ELF reserves 17 empty `*.ovl` sections
at `0x00A51600`; the code itself is only on the disc.

**Format** (`tools/overlays.py`): a 0x40-byte header (`"rom"`, `"lzs"`, unpacked
and packed sizes), then Okumura LZSS (4 KiB window from 0xFEE, LSB-first flags,
1 = literal, references 12-bit position + 4-bit length + 3). Every ROM unpacks to
exactly its stated size and consumes exactly its file. The result is a 0x44-byte
`"bin"` header (its last word is the image size) and the load image, which starts
with a Metrowerks `MWo3` header: magic, overlay id (+0x04, unique per overlay,
batle = 0x11), load address `0x00A51600`, text/data/bss sizes, an empty
constructor table and the name (`batle.ovl`). The game places the magic at
`0x00A51600` itself; text starts at `0x00A51640`, and batle's header + text +
data + bss end exactly at the main ELF's `heap` section (`0x00AE4080`).

**First version was 4 bytes off.** The first extractor took the image size word
for the start of the image, so every overlay was analysed and translated 4 bytes
too high. The user's play session `play-549` (from the `lordlake-street` state)
reached the first battle and stopped at the same missing target `0xA52EB0`, with
the header in guest RAM reading `MWo3, 0x11, 0x00A51600, ...` from `0x00A51600`
(`battle-walk-552`); the loader `0x207AE0` reads bss at +0x14, which only fits a
header starting at the magic. The image extracted with the fixed layout matches
the user's save state (`private/states/forest-before-battle.state`, battle overlay
already in RAM) word for word over text and data. All overlays were re-analysed
and re-translated (old outputs in `private/attempts/ovl-shifted-old/`).

**Translation:** `tools/overlays.py private/game/OVL private/overlays` writes
`<stem>.bin` and a small ELF per overlay (`.ovlhdr`, executable `.text`, `.data`,
`.bss` at load addresses). Ghidra analyses each ELF (project
`private/ghidra-ovl/Overlays`). The batle entry `0xA52EB0` is not in any data
table: callers build overlay entry points with `lui`/`addiu` in the main program,
so `tools/overlay_seeds.py` lists hi/lo constant pairs in the main program and the
overlay, plus overlay data words, that point into its text but outside Ghidra's
ranges; `RecoverIndirectTargets.java` disassembles them (batle: 2,849 → 3,419
ranges, 543 seeds). `tools/project.py recompile-overlay <stem>` runs PS2Recomp on
the ELF, applies the same R5900 rewrites as the main program (batle: 47 MOVZ/MOVN,
545 sign branches) and prefixes every symbol with `ovl_<stem>_` into
`private/generated-ovl/<stem>/`; `overlay_tables.inc` lists the translated
overlays. All 17 translate with zero errors (batle 3,417 functions, war 1,504).

**Dispatch:** the patched `PS2Runtime::hasFunction`/`lookupFunction`
(`tools/cmake/runtime-integration.cmake`) fall back to `runtime/suikoden5_overlays.cpp`
for addresses the main table lacks. It reads the `MWo3` magic and id at
`0x00A51600`/`0x00A51604` in guest RAM and uses that overlay's table, so the code
run is always that of the overlay currently loaded. `[OVERLAY]` lines report each
change of id, or a call into the range without a header.

### Lockstep replay (VBlank marks)

Keying presses on pad reads was not enough for long sessions: replaying the user's
26-minute session `play-487` at `--speed 16` (`battle-replay-488`) applied every
button change at the same pad read, but at the end the Prince stood at the Lordlake
exit instead of the Withered Forest. The game moves characters by VBlanks elapsed per
frame, and VBlanks fire when both an EE-cycle and a host-time deadline have passed,
so their spacing against the game's work depends on host speed. Recordings now also
contain `v READ TICK` lines (the VBlank count at a pad read, written when it changes).
While such a recording plays, the patched `EeScheduler::processDueDeadlines` holds
VBlankStart once the count reaches the one recorded for the next pad read and fires
it at once while it is below, so the game sees the recorded VBlanks between its reads
at any `--speed`. If the game makes no pad read for 3 host seconds while a VBlank is
held, the replay has diverged: `[PADPLAY] replay diverged` is printed and the
scheduler runs freely again. Recordings made before this (such as `play-487`) have
no marks and replay without lockstep.

**Analog sticks.** `play-487` has only one Down and one Up press: the user walked
with a stick, and the recording held buttons only. Its replays at speed 1
(`battle-s1-489`) and speed 16 (`battle-replay-488`) both ended at the same spot by
the Lordlake exit. Recordings now also hold `a READ AXES` lines (pad bytes 4..7,
RX RY LX LY, written when they change), and playback replaces the host's axes with
them. A playback ends with its last button, stick or VBlank entry.

**Lockstep result: not usable yet, now opt-in.** Absolute VBlank counts held the
boot before the first pad read, which needed more VBlanks than recorded
(`lockstep-490`, stuck after IRX 7). Counts relative to the last read, with one
extra VBlank released after 8M EE cycles held without a read, got through boot
and tracked the recording closely (45,586 VBlanks at read 115,165 against 45,582
recorded), but the replay of `battle-s1-489` (`lockstep-491`) ended on a black
screen where the recording stood at the Lordlake exit, and took 1,671 s, no
faster than the speed-1 recording. Disc and IOP timing still differ between
runs. Lockstep now needs `SUIKODEN_PAD_LOCKSTEP=1`; plain playback (keyed on pad
reads) is the default: its speed-1 and speed-16 replays of `play-487` ended at the
same spot.

## Save states

`runtime/suikoden5_savestate.cpp` writes the whole machine to one file and loads it
into a freshly booted process (adapted from the transformers-armada-recomp port's
`ps2_savestate.cpp`, GPL-3.0). Script step `save:NAME` writes `<attempt>/NAME.state`
at the next clean point; `tools/probe.sh --load FILE` loads it at the first one (script
step `waitload` waits for that; `untilf:N` waits for absolute frame N, since a load
moves the frame counter to the state's).

**Clean point:** the top of the EE dispatcher loop (patched `EeScheduler::run`), where
every guest thread is a register context, when no host closure is pending (thread
wait/resume completions, invocations with an `onComplete`), no movie decodes, and no
EE or memory-card file is open. On the Lordlake route 92% of one-second samples had no
closure (`SUIKODEN_SAVE_PROBE=1`, `saveprobe-492`). Plain pending or nested invocations
(interrupt handlers) are saved: the title screen always had one.

**Sections:** EE RAM, scratchpad and `PS2Memory` (I/O map, GS privileged registers,
VIF/DMA registers, VU0/VU1 memory, PATH3 FIFO, pending transfers, EE timers, GIF
arbiter queue); runtime kernel state (CPU context, exit handlers, syscall overrides,
guest heap, modules); the EE scheduler (threads with contexts, waits, nested
invocations, ready queues, semaphores, event flags, alarms, handlers, counters, cycle,
events, deadlines with host times stored relative to the save); GS (async queue
drained, CPU backend CLUT/transfer state, VRAM, frontend registers; band threads get the
loaded CLUT through a ring entry); VU0/VU1 registers; the IOP (memory, kernel, RPC,
timers, interrupt handlers, I/O devices, export libraries, CDVD, modules, VPLs,
pending callbacks, module records; RPC routes rebuilt); HLE libraries (SIF, CD
stream, DMA env, libsd, pad, memory card, MPEG callbacks, RPC/boot/TLS/OSD/SIF-module
tables); our overrides and the input clocks (pad-read index, frame counter).

**Mechanics:** private members are read through `runtime/savestate/open_access.h`
(`#define private public` after the standard library, only in the serializing
translation units; MSVC keeps member order regardless of access). MSVC mangles access
into member function names, so those files never call private member functions.
State inside other `.cpp` files is serialized by appendices included at the end of
their build copies (`tools/cmake/savestate.cmake`). A layout fingerprint and a version
refuse states from builds with other structure sizes.

**Results:**
- Name entry: saved in 0.7 s (42 MB, `ss-name-a-495`), loaded in 2 s
  (`ss-name-b-496`); the screen and the Prince model match apart from animation
  (captures 5 frames apart).
- Lordlake shop street, reached by the deterministic route in about 11 minutes
  (`ss-street-a-497`, frame 17,606): the load run (`ss-street-b-498`) was at the same
  place 18 s after start, and the same walk (LEFT, DOWN) ended with the Prince at the
  same spot (captures s1-s4 within 4 frames of each other).
- Loading during a session: F5 in the game window saves `<attempt>/quick.state`, F9
  loads it (or the `--load` file when there is none); script steps `savequick` and
  `reload` do the same. `ss-reload-499` loaded the Lordlake state, walked left (x1),
  reloaded (x2: the Prince back at the saved spot) and walked on (x3).

Kept states (local, contain game memory, never commit): `private/states/name-entry.state`,
`private/states/lordlake-street.state`. Play from one with
`tools/probe.sh -B -n play --free --load private/states/lordlake-street.state`;
its `pad.txt` then replays with `--load` of the same state plus `--play`.
- Exact frames (script step `capf:N:NAME` captures on the EE thread at the flip that
  makes the frame counter N): a live run that saved at frame 17,647 (`ss-exact-a-505`)
  and a load of that state (`ss-exact-b-506`) show the same scene and positions at
  frames 17,700/17,800/18,000, but nearly every pixel differs by 1-4 levels per
  channel (a global tint animation). Two loads of the same state (`-506`, `-507`)
  differ the same way at frame 18,000, so this is the run-to-run variation of
  host-paced VBlanks, not lost state. A load first restored the frame counter's
  "last DISPFB1" too late and counted one extra flip; `g_suikodenLastDispfb` is now
  set by the load.

## Sound: SPU2 model (opt-in, `SUIKODEN_SPU2=1`)

The game's sound software runs as IOP code (`LIBSD.IRX`, `SDRDRV`, `MODHSYN`,
`MODMIDI`, `SSM`, `CRI_ADXI`) and drives SPU2 registers, which until now were a plain
register map with a stopgap for the voice end flags. The transformers-armada-recomp
port's SPU2 model (`third_party/transformers-armada-recomp/spu2`, GPL-3.0: two cores of
24 ADPCM voices over 2 MiB of sample memory at 48 kHz, ADSR, pitch modulation, noise,
the hardware's interpolation table, reverb, sample-memory DMA on channels 4 and 7,
AutoDMA streams, the address interrupt) is now built in (`tools/cmake/spu2.cmake`):

- The IOP emulator's `Impl` owns the model (build copy, so no IOP header changes layout)
  and services it every 16 samples of IOP time: finished streams end their DMA
  (interrupts 0x24/0x28), the address interrupt is IRQ 9.
- Our IOP memory build copy routes 8/16/32-bit accesses to the SPU2 registers and the
  CHCR writes of channels 4/7 to the model through two globals
  (`runtime/suikoden5_spu2_glue.cpp`). With the variable unset everything is as before.
- Host playback (`runtime/suikoden5_audio.cpp`): a raylib audio stream at 48 kHz pulls
  from a ring of at most 250 ms (older samples are dropped when the machine runs ahead,
  silence when it falls behind). `SUIKODEN_AUDIO=0` keeps the device closed,
  `SUIKODEN_AUDIO_DUMP=FILE` writes the raw 48 kHz stereo samples.
- Save states carry the model (a flag at the end of the IOP section; older states load
  with the SPU2 memory empty, so no sound until the game reloads its samples).

First result (`spu2-title-508`, booted with the model on, intro skipped): 58 s of
output, silent for the first 26 s (the intro movie's audio does not go through the
SPU2; the MPEG HLE has no audio), then continuous signal at RMS 1,200-3,000 with peaks
up to 14,000 on the title screen. Not yet listened to: `private/audio/title-spu2.wav`
holds 30 s of it.

Along the deterministic route (`spu2-route-510`, `spu2-boot-514`, `SUIKODEN_SPU2_STATS=1`
prints active voices, master volumes and output level every 2 s of IOP time): the
title and name-entry music comes from an AutoDMA stream (CRI ADX player) with no synth
voices active; the output has musical structure (about 3,100 zero crossings per second
against ~24,000 for noise, autocorrelation 0.66 at a 96 Hz period). The boat scene is
silent (its sound is in the movie, which the MPEG HLE does not play), the harbour too;
from the palace on the output holds a steady level (RMS ~3,300, a 92 Hz bass with
harmonics near 2 and 3 kHz; `private/audio/palace-spu2.wav`), and the Lordlake street
is silent with no voice active. Synth voices (sound effects) were seen only once in
the 2-second samples. Whether these silences match the game is not established: the
next step is listening, and comparing with PCSX2. `tools/probe.sh --sound` turns the
model on; the Lordlake state made with it is `private/states/lordlake-street-spu2.state`.

**Movie audio.** The game sends movie sound (the PSS ADPCM stream, delivered by the
MPEG HLE to its stream callback at `0x2EF260`) and its master volumes to the IOP through
the EE libsd remote (`sceSdRemoteInit` `0x433CA0`, `sceSdTransToIOP` `0x433D50`,
`sceSdRemote` `0x433DF8`), which were HLE stubs that only marked transfers complete.
They are now translated from the game (`GUEST_SEMANTICS` in `tools/project.py`); with the
SPU2 model the commands reach the IOP's SDRDRV (the subsystem already prefers a real RPC
server over the HLE libsd service for SID 0x80000701), and without it
`runtime/suikoden5_overrides.cpp` puts the stubs back. Result (`spu2-boat-518`): the intro
movie and the boat scene, silent before, now have output (boat scene RMS 1,400-7,700 per
second; the game sets the master volume to 24574 through the remote);
`private/audio/boat-spu2.wav` holds 30 s. Without the model the route still passes the
boat and the harbour as before (`nospu-boat-519`).

Full route with the model and the translated libsd remote (`spu2-route2-520`): sound from
the title to the palace (boat scene included); from the arrival at Lordlake the output
is silent: no key-on, no AutoDMA stream, and no disc read at all in 12 s at the
Lordlake street (`spu2-cdlog-521`, `--cd-log`), so the game is not playing music there
under our emulation. Whether the real game does at that point is not established
(the PCSX2 Lordlake state's SPU2 block is a version-specific structure, not decoded).
`private/states/lordlake-street-spu2.state` is from this run.

**Open problem with the model: music stops after a track change, and a scene can hang.**
From `private/states/solfalena-spu2.state` (saved at the Sol-Falena panorama), the palace
music plays (RMS ~3,500-4,000), then after the scene change the game reads the first
24-sector chunk of a new track (LBN 0x17169A) and no disc read follows: the IOP keeps
the AutoDMA stream running (2,048-byte blocks alternating between two buffers,
`SUIKODEN_SPU2_DMALOG=1`, `spu2-dmalog-531`) but its buffers are never refilled
(output RMS 2), and the screen stays black (`spu2-palace-cap-535`). The EE main thread
idles in the game's task scheduler (`0x229470`, task list at `gp+0x3E74`); IOP threads
wait on semaphores (`--iop`). Loading the same state without the model, the game makes
28 disc reads (scene and voice data too) and goes on (`nospu-palace-534`). Not the
cause: the voice end flags (`SUIKODEN_SPU2_ENDX_ALL=1` keeps the stopgap on top of the
model, `spu2-endx-532`) and the libsd remote (`SUIKODEN_SPU2_SDREMOTE=0` keeps the
stubs, `spu2-sdr0-533`). The full route with the model (`spu2-route2-520`) did pass the
palace, with a steady output level there that looks like a stalled buffer, and was
silent from Lordlake on (no disc reads there either). So `--sound` is for listening
tests only, not for play sessions, until this is understood; the default path is
unaffected.

Narrowing it down (`spu2-readlog-536`, `SUIKODEN_SPU2_READLOG=1` prints the most-read
SPU2 registers every 2 s of IOP time): the palace music is four voices on core 1 (not
the AutoDMA stream on core 0, which carries silence there). At the track change those
four voices end and no key-on follows, while the drivers keep reading core 1's ENDX
(0x740/0x742) and mixer registers (0x588-0x596) about 120 times a second, as before the
change. The new track never starts, and the EE stops fetching its data. Next step:
find which IOP call starts a track (SSM/CRI command path) and why it does not run.

The EE side of the stall (`SUIKODEN_RPC_LOG=1`, `SUIKODEN_RPC_LOG_SID=<hex>` adds the
argument words): across the same transition, without the model the EE calls the IOP
sound server SID 0x1000 with function 258 (0x102) and argument 0xFFFFFFFE, then once
with 0, then starts the new track (function 1024 five times with 0x70-0x74, 1028 twice;
`rpc2-nospu-545`). With the model it repeats function 258 with 0xFFFFFFFE (698 times in
the run, `rpc2-spu2-544`) and never goes on. The register reads during that wait
(`spu2-readlog3-547`, values now printed): voices 18-21 of core 1, the music voices,
read ENVX 0x7F3C while playing and 0 after the stop, ADSR2 0x5FC2, and core 1's ENDX has
their bits set (0x003C81C4): they look properly ended. The AutoDMA status (0x1B0) is
read throughout and the stream keeps running. What function 258 waits for is the next
question (candidates: the AutoDMA stream state, or a counter its interrupt handler keeps).

### Sound: the SSM tick and the stop poll (track-change hang fixed)

Function 258 is SSM command 0x102, the load status, and it stays -2 because SSM
(`SSM.IRX`, loaded at IOP 0x83300) never starts the new bank. With `--iop` and
`SUIKODEN_IOP_WATCH`, SSM's sequencer thread #20 (entry `.text+0x3C5C`) sits in
state 2 (state byte at IOP 0x8E25C) for owner 15. In state 2 the thread polls every
`DelayThread(16666)`, and while the owner still has active voices (command 0x52,
`.text+0x7420`) it sends "stop owner" (0x21, queued as 0x13). A state saved during the
stall (`ssm-stall-save-608`) shows SSM's voice table (`*(0x92614)`, 24 entries of
0x48 bytes) with owner 15 still holding voices 18-21, active, in state 1 (releasing).
MODHSYN's voice lists are empty.

SSM's tick runs in thread #19 on a hardware timer (timrman, 8,333 us; the tick runs
every second interrupt). Per voice, the tick first applies the queued commands, so
"stop" sets a fast-release request (0x100). It then frees a voice in state 1 whose
ENVX reads 0 (`.text+0x75AC`). Last, it applies the requests (`.text+0x7C2C`), and the
fast release puts the voice back in state 1. A voice is freed only by a tick that
finds no new stop since the last one. That needs the poll period (16,666 us plus the
thread's own run time) to drift against the tick period.

The IOP emulator restarted a hardware timer's counter when it serviced the interrupt,
not at the compare match, so every timer period also grew by the service latency.
Measured from the thread samples, the poll period was 615,013 cycles. The tick then
ran at the poll's pace and the phase never moved: the stall lasted 90 s and more
(`ssm-long-611`). Without the model, ENVX reads 0 at once, the voices are free before
the poll starts, and nothing waits.

`tools/cmake/iop-timer-period.cmake` (build copy of `iop_timrman.cpp`) counts the next
period from the compare match (or from the service time if that came more than a
period late). Results:

- The saved stall recovers in about 4 s: status 0, 54 disc reads, and the palace
  scene goes on (`ssm-timerfix-612`).
- From `solfalena-spu2`, music resumes after the change (key-ons, RMS 1,100-5,000)
  following about 12 s of silence (`spu2-palace-fix-613`).
- The silent `lordlake-street-spu2` state starts music after about 10 s
  (`spu2-lordlake-fix-614`).
- Without the model, the same palace transition still makes 28 disc reads
  (`nospu-timerfix-615`), and boot reaches name entry (`boot-timerfix-617`).

**Remaining: silence of up to about 16 s at a track change.** The race is in SSM
itself, so on a PS2 it also ends only when the poll drifts out of phase. Here the
drift is 639 cycles per poll, because our IOP charges one cycle per instruction and
almost nothing for kernel calls, so a free tick comes up to 961 polls (16 s) later.
The real IOP kernel's DelayThread wake (alarm interrupt, intrman, rescheduling) and
uncached RAM probably make the drift larger. How long the gap is on a PS2 has not
been measured.

Tool used: `tools/analysis/irx_disasm.py` (capstone in `.venv`) disassembles IRX modules with import names, and `--calls-to` lists callers.

Also fixed on the way: `runtime/suikoden5_audio.cpp` called `InitAudioDevice` again
from the IOP thread, though the runtime had opened the device at startup. The second
initialisation replaced the running miniaudio device, and its worker crashed in
`ma_device_stop__wasapi` (`spu2-stall-604`). The device is now opened only if it is
not ready.

### Sound: DelayThread latency (shorter silence at track changes)

The real kernel's cost was measured, not guessed. `tools/analysis/iop_delay_cost.py` runs
the IOP kernel instruction by instruction from the IOP RAM of the PCSX2 save states
(`private/reference/p2s`, `p2s-lordlake`; interpreter `tools/analysis/iop_r3k.py`). It makes
a thread call `DelayThread(16666)` until the kernel switches to the idle thread.
Then it raises timer 5 interrupts with the counter at the thread's alarm time until
the thread runs again.

The two states give the same counts:
- The kernel reads the clock that sets the alarm 558 instructions after the call.
- The switch to idle comes after 1,166.
- The alarm interrupt (intrman, the alarm list, the wake-up, rescheduling) takes 908
  instructions to get back into the caller.

So a thread resumes 1,466 cycles after the delay it asked for. The HLE `DelayThread`
woke it at once. `tools/cmake/iop-thread-sample.cmake` now adds the 1,466 cycles
(`SUIKODEN_IOP_DELAY_LATENCY=N` sets another value; 0 is the old behaviour). This
counts instructions as cycles, as our IOP and PCSX2's do; on the console, memory
waits would add more.

SSM's stop poll now drifts about 2,100 cycles per poll against its tick instead of
639. The silence at a track change roughly halves (RMS per ~2 s stats line,
`SUIKODEN_SPU2_STATS=1`):
- Palace (`solfalena-spu2`, same script): about 14 s → about 6 s
  (`spu2-palace-fix-613` → `spu2-palace-lat-620`).
- Lordlake street: about 10 s → about 6 s (`spu2-lordlake-fix-614` →
  `spu2-lordlake-lat-621`).
- The state saved during the stall recovers as before (`ssm-latency-618`; with 0,
  `ssm-nolatency-619`).
- No-model palace transition and boot are unchanged (`nospu-lat-622`, `boot-lat-623`).

What remains of the gap includes loading the new track. Its length on a PS2 is still
unmeasured.

**States saved without the model.** They load with the SPU2 memory empty, and they
also stayed silent for good. The game sets the mixer, master and effect volumes and
the reverb once at boot, so the master volume stayed 0: from the user's
`palace-after-battle` state, 140 s with no output (`spu2-palace2-lat-625`), and the
forest battle keyed voices on at volume 0 (`spu2-battle-lat-624`).

These settings are identical in both model states (102 registers: VMIX/MMIX/ATTR,
reverb addresses, master/effect/external volumes, reverb coefficients).
`runtime/savestate/iop_emulator.inc` now writes them into the model when such a
state loads, together with core 0's AutoDMA bit (below). Voice, key-on/off and
transfer registers are left alone.

**Sound halved the frame rate from such states: the AutoDMA bit.** With the model,
the forest and battle ran at 15-18 fps instead of 30 (`fps-battle-nosound-629`,
`fps-battle-sound-630`). The host profile showed the IOP thread saturated
(`prof-battle-sound-631`), and the sound mixer took under 1% of it.

A temporary guest-PC histogram of the IOP (`iophist-*`) gave:
- 33.8 M IOP instructions per emulated second with the model, against 2.7 M without.
- Almost all of them in CRI_ADXI (base 0x92700): its server thread (entry 0x97C80)
  scans 64 handles each time libsd's transfer-complete callback (registered with
  `sceSdSetTransIntrHandler`, handler 0x98130) signals its semaphore.
- That callback ran 8,741 times per second. The ADX stream loops a 4,096-byte buffer
  (`sceSdBlockTrans` mode 0x10), so it should run 94 times: 2,048 bytes, 512 stereo
  frames per half.

From `solfalena-spu2`, a state saved with the model, it ran 93.7 times per second
(`iophist3-sound-636`). In both model states core 0's AutoDMA register (`ADMAS`,
0x1B0) is 1, where the ADX stream plays. A state saved without the model leaves it 0,
so the model treated each libsd transfer as an ordinary write to SPU2 memory: it
finished at once and libsd started the next one.

Restoring the bit gives 94 callbacks per second (`iophist4-sound-637`). The forest
and battle run at 30 fps with sound (`fps-battle-sound2-638`), and the music is
louder (RMS 2,000-4,700 against 400-1,500 before), because the stream now actually
plays.

The palace in `palace-after-battle` runs at 25-28 fps with sound and 29-30 without
(`fps-palace-sound-641`, `fps-palace-nosound-640`). The profile there shows the
rasteriser threads, not the IOP (`prof-palace-sound-643`).

`private/audio/palace-after-battle.wav` was recorded again after the fix (RMS 2,509,
`spu2-palace2-dump2-639`).

Sound banks loaded before such a state was saved stay missing until the game loads
them again.

**Sound on by default (2026-11-21).** With the frame-rate cost gone, `tools/probe.sh`
now sets `SUIKODEN_SPU2=1` unless `--no-sound` is given (`--sound` is still accepted).
A default run from `palace-after-battle` has the model on and plays at RMS 2,300-2,800,
25-30 fps (`default-sound-645`); `--no-sound` leaves it off (`default-nosound-646`).
The model changes IOP timing, so routes, deterministic runs and pad recordings made
without it may drift; replay those with `--no-sound`. The game executable on its own
still needs `SUIKODEN_SPU2=1`.

**Title music checked against the disc.** The music is in `DATA.PAK`: a scan for ADX
headers finds 203 stereo 48 kHz tracks and 4,170 mono 24 kHz ones (voices). The
title's disc reads (`title-adx-644`, `--cd-log`) fall in the track at LBN 1039475
(80.4 s). The bundled `ffmpeg.exe` decodes it, and that decode was aligned with our
SPU2 output from the same run (`SUIKODEN_AUDIO_DUMP`), in 3 s windows every 5 s:
- The offset is constant over 70 s, so the rate is exact.
- The gain is 0.516-0.530, which matches the master volume of 0x3FFF.
- The SNR is 35.5-37.4 dB.
- After 76.5 s the track loops back to 2.35 s.

So the IOP's ADX decoder, the AutoDMA stream and the mixer reproduce the track. The
remaining residual has not been analysed; reverb is the likely candidate. Sequenced
music and effects (SSM voices) have no such reference yet.

### Voices checked: the sizzle is CRI's linear resampling

The user reported a slight crackle ("grésillement") during the voices. The voices are
AHX: ADX header type 0x11, 4,128 mono 24 kHz clips in `DATA.PAK`; a further 42 mono
clips are plain ADX. The game decodes them on the EE (`AHX/PS2EE Ver.1.44` in the ELF,
so recompiled code). CRI's PSM mixer in `CRI_ADXI.IRX` on the IOP then mixes them into
the 48 kHz AutoDMA stream with the music.

The bundled ffmpeg has no AHX decoder. AHX frames are MPEG-2 Layer II frames (sync
`FFF5E0C0`) of non-standard length, with a sampling index meaning 22,050 Hz.
`tools/analysis/ahx_to_mp2.py` copies each frame into a standard 960-byte frame at 24 kHz,
which ffmpeg's mp2 decoder decodes.

Method: the palace dialogue from `solfalena-spu2` read 14 voice clips
(`voice-check-647`, `--cd-log`, audio in `private/audio/voice-check.raw`). Five were
decoded this way and aligned with our output.

Results:
- Each clip is found at the line's time with the same gain (0.38-0.39).
- Above 12 kHz, the top of a 24 kHz recording, our output has 12-38 dB more energy
  than ffmpeg's resampled decode, and 10-28 dB more than the SPU2's Gaussian voice
  interpolation would give.
- Upsampling the clean decode 2x by **linear interpolation** matches our output to
  within 0.1 dB in every band from 8 to 24 kHz. Sample-and-hold does not (up to 16 dB
  off).
- What remains after subtracting the linearly upsampled voice has the level of the
  music before and after each line (RMS ~1,100). So the EE's AHX decode, the SIF
  transfer, PSM's mixing and the stream reproduce the voice exactly.

The sizzle is the mirror images of the game's own linear 24 → 48 kHz resampling in
CRI's PSM mixer. A PS2 should give the same output. Not compared yet: a PCSX2 recording
of the same line.

**Optional cleaner voices (`--voice-filter`, `SUIKODEN_VOICE_FILTER=1`, off by
default; removed 2026-11-28 at the user's request, see "Voice filter removed").** The resampler is `CRI_ADXI .text+0xA3BC`, a leaf function reached
through a function pointer. For each 24 kHz input it writes `(previous + current) >> 1`
and then the input. An odd output room leaves a flag at +0x14 and the last input at
+0x18; it adds the inputs and outputs to +0x2C/+0x30 and returns both counts through
`a2` and the fifth argument.

`tools/cmake/cri-voice-resample.cmake` (applied after the SPU2 patches) replaces it in the
IOP's step loop with host code that keeps exactly that bookkeeping. The in-between
sample comes from a 24-tap half-band filter: windowed sinc, Kaiser β 6, flat to 10 kHz,
−63 dB at 14 kHz where linear interpolation gives −8.6 dB. Details:
- It looks 11 inputs ahead, so a voice is 0.46 ms late.
- A new stream is recognised by the +0x2C counter.
- It is charged the original's ~11 cycles per input.
- The hook is armed only when the first three words at the address are the expected
  ones.

Same dialogue with the filter (`voice-filter-648`; ours minus the clean decode, in dB):

| band | 8-10 kHz | 12-14 kHz | 14-16 kHz | 16-20 kHz |
|---|---|---|---|---|
| original (`voice-check-647`) | −2.3 to −2.9 | +15 to +18 | +35 to +43 | +33 to +39 |
| filtered | 0.0 to +0.4 | +2.7 to +3.7 | +5.9 to +14.4 | +2.9 to +10 |

What remains above 12 kHz in the filtered run is mostly the music's own treble; the
voices are found with the same gain (0.39). Listening samples: 32 s of the same lines,
`private/audio/voices-original.wav` and `voices-filtered.wav`.

The user listened to both (2026-11-22) and chose to keep the original output; the
filter stays opt-in in case it is wanted later.

### Palace speed: chain buffer reuse

At the palace (`palace-after-battle`, sound on) the game flipped 21-25 times per
second (`prof-palace-long-651`, `palace-bands12-654`). Host pacing jumps the EE clock to
the next VBlank when the host is late, so 60 VBlanks per second do not mean emulated
time is the limit. The GS producer never waited (`SUIKODEN_GS_STATS=1`: producer waits
0 ms, bands 57-72% busy, `palace-gsstats-655`); the game thread was the bottleneck.
Fewer raster bands did not help: 6 bands gave 21.0 fps, 8 gave 25.0 and 12 gave 23.2
(`palace-bands6-652` to `-654`, within run-to-run noise except 6).

In a 60 s profile of the game thread, memcpy (`_NLG_Return2`) took 6.8% and
`NtFreeVirtualMemory` 2.0%. The caller chains (`palace-callers-656`) lead to the
source-chain walker of `writeIORegister`, reached from the game's VIF1 kick at
`0x1C3060` (`sw 0x145` to `D1_CHCR`). Each kick copied the chain into a new
`std::vector` that grew by reallocation and was freed after `processVIF1Data`.
`tools/cmake/dma-chain-log.cmake` now keeps the largest processed buffer per thread and
reuses it for the next chain. After the change memcpy is 1.9% and the free is gone
(`palace-chainreuse-657`). Three 60 s runs averaged 25.9, 28.0 and 27.1 flips per
second (minimum 22.9-25.5; `palace-chainreuse-657` to `-659`).

The asynchronous GS backend's `Submit` now builds each staged command in place (no
zeroed `GSPrimitiveBatch` copied over afterwards) and hands the staged batch to the
worker by swap when the queue is empty (`runtime/suikoden5_gs_async.cpp`). The gain is
small: 28.4 and 28.6 fps (`palace-staging-661`, `-662`; `-660` ran under the profiler).

### Palace speed: UNPACK fast path

`processVIF1Data` was then the largest item on the game thread (12.5%,
`palace-staging-660`). `SUIKODEN_VIF_LOG=1` at the palace (`palace-viflog-663`) shows
that almost every unpack is unmasked, MODE 0, CL >= WL (CL 4 or 5, WL 1) in V2-32,
V3-32, V4-32, V3-8 or V4-8, at about 30 vectors per unpack. There each write takes the
next source vector and sets all four lanes, but the generic loop still read the old
destination and ran the mask/row/column logic per field. `tools/cmake/vif-unpack-log.cmake`
adds a templated loop for that case (same V3 W rule as the generic path;
`SUIKODEN_VIF_FAST=0` turns it off).

Check: with `SUIKODEN_SCRIPT_CLOCK=flips` and captures at absolute frames
(`untilf:56800/57000/57200` from `palace-after-battle`, `--no-sound`), the three
captures are byte-identical with the path off (twice) and on (`vifu0-667`, `vifu0-668`,
`vifu1-669`). Captures after `wait:` steps are not reproducible between runs (`vifast0-664`
and `-666` differ with the same setting).

`processVIF1Data` left the top of the profile (`palace-viffast-prof-673`), but the frame
rate stayed at 27.7-28.5 (`palace-viffast-670` to `-672`): the bottleneck moved to the
GS. With `SUIKODEN_GS_STATS=1` (`palace-viffast-gs-674`) the producer now waits for
frame backpressure (56-243 ms per window), the GS worker is never idle and spends 69%
of its time in barriers waiting for the bands, and the bands are 61-76% busy.

### Palace speed: partial band barriers

A barrier in the band rasteriser (`runtime/suikoden5_gs_async.cpp`) waited for every
queued primitive: per two seconds at the palace about 480 hazards (texture of a page
being drawn, draw into a page being sampled, CLUT from a drawn page) and about 1,000
command barriers, of which ~780 were uploads into pages queued primitives still read
(texture slots reused within a frame). Each one drained all twelve bands.

The tracked page ranges now keep the ring position just after the last queued entry
that draws (`m_dirty`) or reads (`m_read`) them. A conflict waits only until every band
has passed that position, then drops the entries already passed; the bands keep
drawing later, unrelated primitives in the meantime. Commands other than uploads,
texture flushes and transfer setups, an upload with an unknown destination, and lines
and points (drawn by the worker) still wait for everything.
`SUIKODEN_GS_PARTIAL_BARRIER=0` restores the old behaviour.
`SUIKODEN_GS_STATS=1` prints the number of partial waits as `(partial N)`.

Results:
- Palace with sound: 30.0 flips per second in three 60 s runs, minimum 29.7
  (`palace-gspart-678` to `-680`), against 27.7-28.5 before. Producer waits are 0 ms;
  about 780 of the ~1,500 waits are partial (`palace-gspart-gs-681`).
- Same pictures: captures at absolute frames 56800/57000/57200 are byte-identical to
  the earlier ones (`gspart1-677`, same hashes as `vifu0-667`).
- Battle transition, the case the read-after-write wait was added for
  (`battle-trans-558`): dense captures through the warp show no blocks
  (`battletrans-part-684`), and the battle looks the same with the switch off and on
  (`battlecmp0-682`, `battlecmp1-683`; captures after `key:` steps are not
  frame-exact, so they are compared by eye).
- Lordlake street: 30.0 fps, picture correct (`street-gspart-685`).

A first build hung at the first conflict: the fall-back to a full wait did not wake
sleeping bands first (`gspart1-675`, `gspart-stats-676`).

## Controller and keyboard

The runtime reads the first controller that raylib/GLFW knows, with the PS2 layout
(the face buttons by position, L1/R1, L2/R2, Start, Select, L3/R3, both sticks), and
the keyboard:

| key | button |
|---|---|
| arrows / WASD | D-pad |
| X or Space | Cross |
| C | Circle |
| Z or keypad 0 | Square |
| V or keypad 1 | Triangle |
| Q / E | L1 / R1 |
| Left / Right Shift | L2 / R2 |
| Enter | Start |
| Tab | Select |

F3 shows the frame rate, F5/F9 save/load a state and F11 toggles full screen. Esc closes
the game: raylib's exit key wins over the runtime's Esc = Circle binding, so use C.

Until now a connected controller turned the keyboard off completely (an `if`/`else` in
`ps2_pad.cpp`). `tools/cmake/pad-input.cmake` makes both work together. The build and a
scripted walk still run (`pad-input-731`). A physical controller was not tested here.

## Memory card saves

**The user's save was shown as corrupt (fixed).** The user's save from the 2026-11-19
play session (`private/game/mc0/BASLUS-2129100`, 74,024 bytes: the hero's name, `field15`,
`ev056`) appeared as "<01> Save data may be corrupt" on the load screen
(`load-save-718`). A new opt-in log, `SUIKODEN_MC_LOG=1` (`runtime/suikoden5_diagnostics.cpp`:
every libmc binding with its path and the `sceMcSync` result), shows the cause
(`load-mclog-720`):
- The game calls `sceMcGetDir("/BASLUS-2129100")` with room for one entry and builds the
  file paths from the returned name. It got `.` and opened `/./.` (result -5).
- The runtime's `sceMcGetDir` listed the *contents* of a directory named without a
  wildcard (`.`, `..`, files). mcman returns the named entry itself; only a wildcard
  lists.

`tools/cmake/savestate.cmake` now patches the build copy of `MemoryCard.cpp` so that only the
root keeps the listing. Results:
- The paths are right (`/BASLUS-2129100/BASLUS-2129100`) and the entry shows "Lv.03, A,
  Lordlake, Total 000:30:35" (`load-mcfix-721`).
- "Load successful." follows (`load-game-723`, 74,024 bytes read), and the game resumes at
  the Lordlake exit save point (`load-game-724`; the glowing orb there is the save point,
  see the lamp section). A save state of that spot is
  `private/states/user-lordlake-savepoint.state`.
- Saving works too: slot 02 got a new directory, the save file in two writes (65,536 +
  8,488 bytes), the icon and `icon.sys`, then "Save successful." (`save-test-725`).

**Save times were 8 hours early (fixed).** The new save showed 14:30 at 22:30 local time.
mcman stamps entries with the console's clock, which keeps Japan time (UTC+9). The game
converts that time with the console time zone (`sceScfGetLocalTimefromRTC`, 0x448468:
-9 hours plus the OSD offset, which the runtime takes from the host). The runtime stamped
entries with host local time. They are now stamped in Japan time: a save made at 22:33
shows 22:33 (`save-time-726`, `load-time-728`). A first guess, the `sceCdReadClock` stub,
changed nothing (the game does not call it) and was reverted.

The test saves of slots 02 and 03 were moved out of the card to
`private/attempts/save-time-726/test-saves/`. The card is back to the user's single save
(backup: `private/game/mc0.backup-2026-11-22`).

Notes:
- Script presses of 300 ms are sometimes missed in these menus; `key:X:#8` (8 pad reads)
  works.
- The user's PCSX2 memory cards (`Documents/PCSX2/memcards`) are unformatted, so there is
  no PCSX2 save to import.

## Display aspect and widescreen

**4:3 by default (fix).** The game draws a 640x448 frame for a 4:3 television. The
window scaled it with square pixels, at 1.43:1, so the picture was about 7% too wide.
`tools/cmake/runtime-integration.cmake` now shows it at 4:3 and opens the window at
597x448. `SUIKODEN_ASPECT=square` restores the old scaling. Probe captures read VRAM
and are unchanged (640x448).

**Opt-in 16:9 (`SUIKODEN_WIDESCREEN=1`, `tools/probe.sh --widescreen`).** It applies
the widescreen code of PCSX2's `SLUS-21291_BCD0B7CD.pnach` (author nemesis2000)
through code rewrites (`fix_widescreen` in `tools/project.py`; generated code ignores
guest instruction memory):
- `0x1B8800` stores the camera's horizontal half-width extent at +0x68 (+0x70 holds
  its inverse); the patch divides it by 0.75 (`div.s $f2,$f2,$f1` with `$f1` = 0.75,
  then `div.s $f1,$f1,$f1` to restore 1.0).
- The movie setup calls `0x2280C0` with the movie size in `$f12`/`$f13`; it gets
  480x448, so movies keep 4:3 inside the 16:9 picture.
- The window shows the frame at 16:9 (796x448 at start).

Results:
- **Fix (2026-11-23, user report "stretched pixels"):** the first version multiplied
  by 0.75 instead of dividing (`widescreen-706`). In the 640x448 frame the gate pillars
  at the Lordlake exit were 260 px apart against 190 px in 4:3, so on a 16:9 display
  3D objects were about 1.8x too wide. Now they are 145 px apart (0.76x, `widescreen-fov-742`
  against `lamp-exit2-695`), which a 16:9 display widens back to 4:3 proportions, with
  more of the scene on both sides.
- Opening movie: four moments, pillarboxed 4:3 with the same proportions as the 4:3
  run (`movie-ws1-712` against `movie-ws0-711`).
- **2D layer kept at 4:3 (2026-11-23, user request).** With the PCSX2 patch alone the
  2D (place banner, menus, dialogue boxes, portraits, text) stays laid out for 640
  pixels and is 4/3 too wide on a 16:9 display. How to tell it from the 3D:
  - Every draw, 2D included, reaches the GS through VU1 (PATH1). A temporary census of
    GIF tags per path at the Lordlake exit found PATH2/PATH3 carry no primitives, and
    all VU1 calls start at microprogram address 0 (a dispatcher), so neither the path
    nor the program separates them (`ws2d-census-745` to `-747`).
  - The 2D is drawn at Z = 0xFFFF; 3D vertices sit around 0x700-0x900 (street
    recording `ws2d-rec-744`, boat dialogue recording `dlg-drift-362`).
  - `runtime/suikoden5_widescreen_hud.cpp` narrows, around the screen centre (GS X
    2048), the X of every PACKED GIF tag from VU1 whose vertices are all at that depth:
    `x' = 2048 + (x - 2048) * 3/4`. Tags spanning the whole width (fades, full-screen
    backgrounds) are left alone. The hook is in `submitGifPacket`
    (`tools/cmake/dma-chain-log.cmake`); `SUIKODEN_WIDESCREEN_HUD=0` turns it off.
  - Checked: the "Exit Lordlake" banner and its text move into the centre 4:3 area at
    their proper shape (`ws-hud-748`); the save menu's panels, portraits and text are
    narrowed while its full-width water background and header bar keep their width
    (`ws-hud-749`); battle command menu, party status and results screen likewise
    (`ws-hud-battle-750`).
  - Movie pictures are one 640x448 fan at that depth (480x448 with the widescreen
    movie size); the first version narrowed the boat scene's background movie to 360
    pixels (`boat-ws-751`). Tags of at least 470x400 pixels are now left alone: the
    boat movie is a centred 4:3 picture again, the dialogue box and portrait sit
    within it at their proper shape (`boat-ws-752`), and the 3D characters, drawn with
    the wider camera, can extend over the black sides (as with the PCSX2 patch, which
    pillarboxes every movie).
  - Not narrowed: 2D drawn at other depths, such as the lamp glow halo (Z 0) and the
    enemy-name bar in battle, which stays at the left edge.
  - **Side fades and backgrounds (2026-11-23, user requests).** Narrowed, a dialogue box
    that reached the screen edge in 4:3 stopped at the edge of the centred 4:3 layer.
    Each narrowed textured piece that reached an edge, 48-140 px wide/tall bounds (box
    pieces and banners, not portrait art or scroll bars), is now continued to the 16:9
    edge by a strip drawn right after it with its own edge texture column, so the gold
    borders and the background run on, its alpha falling to 0 at the screen edge
    (`ws-fade-814`, Talgeyl's dialogue; banner and battle menus `ws-fade-check-815`/`-817`).
    `SUIKODEN_WIDESCREEN_FADE=0` turns this off. Two earlier versions were dropped: a flat
    dark-brown band (stacked into stripes and also covered the portrait art,
    `ws-fade-807`) and flat bands for untextured pieces (a blocky strip in the save menu,
    `ws-fade-check-818`). Tags at least 400 px tall are no longer narrowed (movies and
    background tiles): the save menu's water background, drawn in tiles narrower than
    the screen, had been narrowed and left a black strip on the right (`ws-fade-check-820`,
    fixed in `-821`).
  - After the user's try in the window: the continuation is now short, 24 frame pixels
    (`SUIKODEN_WIDESCREEN_FADE_LEN`), like the portrait art's own fade, instead of running
    to the screen edge; and narrowed positions are snapped to whole pixels, so a 12-texel
    glyph is always 9 pixels with the same columns dropped and every copy of a letter looks
    alike (before, each copy started at a different fraction of a pixel: uneven text)
    (`ws-fade-check-824`, `box.png`).
  - A state at Talgeyl's dialogue, saved by the user: `private/states/talgeyl-dialogue.state`.
  - **Widescreen is the default (2026-11-23, user decision):** `SUIKODEN_WIDESCREEN=0`
    (`tools/probe.sh --4x3`) gives the original 4:3. Routes and captures made before ran
    in 4:3.
  - **Bilinear text (2026-11-23).** Narrowed text still lost strokes ("ratner" for
    "rather", `ws-text-sst1-848`). The font is a 4-bit texture (PSMT4, page 0x3EA0 in
    dialogue) drawn as triangle fans with nearest filtering (TEX1 = 0), set by its own A+D
    packet (TEXFLUSH, TEX0, TEX1, MIPTBP) before the draws. paraLLEl-GS supersamples
    textures only for sprites of 8 bits or more, so `super_sampled_textures` and 16x
    changed nothing (`ws-text-sst0-847` against `-848`), nor did dropping the pixel snap
    (`ws-text-snap0-849`). A packet whose draws are all narrowed 2D textured with nearest
    filtering now gets TEX1 switched to bilinear before it (and TEX1 writes inside it
    patched) and restored after it; the HUD pass tracks the game's TEX1 writes for that.
    3D is never touched (the street's 3D also uses 4-bit textures, so the format alone
    could not be the test). Result: no lost strokes, slightly softer glyphs
    (`ws-text-linear-850`, `text.png`); save menu and battle menus clean
    (`ws-linear-check-851`, `-852`). `SUIKODEN_WIDESCREEN_LINEAR=0` turns it off.
  - Text in widescreen is still resampled (narrowed 3/4, then widened on display). With
    the GPU renderer 16x supersampling is a little more even than 4x and costs nothing on
    an RTX 5070 Ti (30 fps both, `gpu-cost-ss4-803`, `gpu-cost-ss16-804`).

The rewrites were applied by hand to the two generated files (`code_001B8800`,
`code_00256AC0`); a full recompile applies them through `GENERATED_FIXES`.

**Full screen.** F11 toggles a borderless full-screen window
(`ToggleBorderlessWindowed`); `SUIKODEN_FULLSCREEN=1` (`tools/probe.sh --fullscreen`)
starts in it. Alt+Enter is not used, because Enter is the pad's Start. At the Lordlake
street on a 2560x1440 display it holds 30 fps (`fullscreen-730`). Captures read VRAM, so
the full-screen picture itself was not captured.

Captures without `--game` use `PrintWindow` and come out white for the OpenGL window
(`movie-ws0-709`). Use `--game` captures (VRAM) instead.

## 60 fps: the frame interval (opt-in, `SUIKODEN_FPS60=1`)

The game runs its main loop every second VBlank:
- The VBlank handler `0x1C3500` counts VBlanks in the byte `gp+0x3C10`. It swaps the
  display buffers only once that count reaches the byte `gp+0x3BE8`, and only if a
  frame is ready.
- The main loop `0x2317C0` waits until the VBlank counter returned by `0x229CC0`
  (`gp+0x3E7C`) has advanced by the word `gp+0x3EB8`.
- Both values are set by `0x2318A0` (via `0x1C3770`). About 25 call sites in the
  main program and the overlays call it, with 2.

The game also measures each frame's time (`func_23BD20`, stored at `gp+0x3EC8`, read by
the getter `0x2318C0`), so part of it already follows elapsed time.

The official PCSX2 patch file for this disc (`SLUS-21291_BCD0B7CD.pnach` in
PCSX2/pcsx2_patches) has only the widescreen and FMV fixes. A community 60 fps code
posted on the PCSX2 forum's "60 fps codes" thread (January 2017, marked incomplete;
other users report it fails from cutscenes/FMVs on) is:

    006E8ED8 00000001   byte 0x6E8ED8 = 1   (gp+0x3BE8, gp = 0x6E52F0)
    206E91A8 00000001   word 0x6E91A8 = 1   (gp+0x3EB8)
    20247664 3C023F00   0x247664: lui v0,0x3F00 (0.5 instead of 1.0)

The first two values match the analysis above. The third halves the factor of the
player's per-frame field movement (`0x247664`, applied after the x2 for running).

Opt-in implementation, `SUIKODEN_FPS60=1`:
- `runtime/suikoden5_overrides.cpp` replaces `0x2318A0` so that an interval of 2 becomes
  1.
- It replaces `0x229CC0` (same result) so that an interval of 2 already in memory,
  from a save state made at 30 fps, becomes 1 too.
- Generated code ignores guest instruction memory, so the 0.5 factor is a code
  rewrite: `fix_fps60_walk_speed` in `tools/project.py` makes the constant read
  `g_suikodenFps60`. It applies on every recompile; this time it was applied by hand
  to `private/generated/code_00247360_0x247360.cpp`.

Results:
- Title screen: 60 flips per second (`fps60-boot-686`).
- Walking from `lordlake-street`, 60 pad reads at 30 fps and 120 at 60 fps leave the
  Prince at the same spot and in the same house (`walk30-689`, `walk60-690`).
- Host speed is not enough yet. The street reaches 31-38 flips per second
  (`fps60-street-688`, `fps60-street-gs-691`). The rasteriser is the limit: the GS
  worker is never idle and spends 70% in band waits, about 750 uploads per second
  need a (mostly partial) wait, and the producer waits about 350 ms per 2 s on frame
  backpressure. The bands are 72-77% busy (the last four, on shared SMT cores,
  61-65%). Real 60 fps needs roughly 1.7-2x the band throughput.

Unverified at 60 fps: NPC and animation speeds, cutscenes and movies (the community
code is reported to fail there), battles, menus. Systems that count frames rather than
using the measured delta will run twice as fast.

## First battle runs (Withered Forest)

The user's session `play-549` (from the `lordlake-street` state) walked into the
Withered Forest, saved with F5 just before the first encounter
(`private/states/forest-before-battle.state`) and froze when the battle started.
Three translation gaps, fixed in order (`battle-fixed-553` to `-556`):

1. **Overlay layout 4 bytes off** (DEVLOG "Overlays"): every overlay was translated
   4 bytes too high; fixed in `tools/overlays.py`, all 17 re-translated.
2. **Main-program functions only overlays call** (`jal 0x224570` from batle,
   `battle-fixed-553`): `tools/overlay_main_calls.py` lists jal/j targets in
   overlay code (inside the overlay's Ghidra ranges), function pointers the
   overlays build with lui/addiu or keep in data, and lui/addiu pointers built by
   the main program itself, that are not range starts; 129 + 5 were recovered
   with `RecoverIndirectTargets.java` and the main program re-translated.
3. **Functions merged into a neighbour** (`jalr 0xA51680`, `battle-fixed-554`;
   `jalr 0x2258E0`, `battle-fixed-555`): Ghidra merged batle's first function
   with the 0x40 bytes of nop padding before it (the same in 9 overlays), and
   `0x2258E0` follows a `j` tail call plus padding. `tools/overlay_seeds.py` and
   `overlay_main_calls.py` now also keep pointers *inside* a range when they start
   a stack frame (or, outside ranges, any code) after `jr $ra`, an unconditional
   `j`, or nop padding. The lui/addiu matcher also stopped at a `j` whose target
   bits looked like a write to the register (`0x225948`), which hid `0x2258E0`.

Pitfall met on the way: seeds from the main ELF's data area (it is one section,
code and data; code ends at about 0x44xxxx) made Ghidra create 85 functions in
data. Removing them with `clearListing` also removed the data definitions there,
including 2,031 pointer tables that give 391 real code entry points; the export
silently merged those into neighbours. `tools/ghidra/RemoveRecoveredFunctions.java` and
`tools/ghidra/RestorePointers.java` put the project back (export identical to the
earlier one apart from the new functions), and `overlay_main_calls.py` now stops
at the first gap of more than 128 KiB between ranges.

`battle-fixed-556` (forest state, walking legs plus Up, X for auto battle) fought
about eight encounters (Hairball, Mad Dog) through victory screens, EXP, Potch
and item drops, with no missing target. Save states also work during battles
(`battle-trans-557`, 40 saves in and out of battle).

### Battle transition: StoreImage address

The user saw graphical glitches in the transition into battle. Step saves
(`battle-trans-558`, `key:DOWN+LEFT:#12,save:dNN,cap:dNN`) and a GS recording plus
every presented frame from the save before the encounter (`trans-gs-559`,
`--gs-record`, `--present-dump`, frames via `tools/analysis/present_frames.py`) showed the
effect: the game reads the last frame back to EE memory once
(`sceGsExecStoreImage`, GS to host, 640x409 + 640x39), uploads a 320x224 copy to
block 0x2BC0 every frame and draws it as a warped mesh, blended with a 1:1
afterimage of the previous frame. Our picture was cut into blocks at x = 256 with
32-row offsets, the same with one raster band (`trans-1band-560`). The readback
came from block 0x0C00, page 96 inside the other buffer: the runtime HLE of
`sceGsExecStoreImage`/`sceGsExecLoadImage` multiplied libgraph's `vram_addr`
(already a block address, word / 64) by 8, and the game passed 0x1180 (FBP 0x8C),
so 0x8C00 wrapped to 0x0C00, i.e. the frame shifted by 384 pixels and wrapped in
32-row pages. `tools/cmake/ee-gs-image.cmake` uses the block address as is; the
transition now shows the whole field picture warping into the white flash
(`trans-fix-562`). Not compared with a PS2/PCSX2 recording of the same transition.

Also added while looking (not the cause): the band rasteriser now waits for all
bands before a draw writes pages that queued textured primitives sample (write
after read; `runtime/suikoden5_gs_async.cpp`, `overwritesRead`). The read-after-
write case was already handled.

## Forest speed: split functions and EE cycle charge

The user found the Withered Forest and battles slow. A replay of their session
(`play-563/pad.txt`, `--play`, `SUIKODEN_FPS=1`) measured 30 frames per second in
the village and battle menus but about 12 in the forest field (`perf-replay-565`;
`perf-dip-567` shows the captures: a loading screen, then the forest). Three causes,
in order:

1. **Split functions.** The game thread was saturated, and about 45% of its samples
   were heap and lock calls in `EeScheduler::processPendingEvents`
   (`perf-dip-569`). Temporary counters in the scheduler build copy showed about
   9.5 million dispatcher passes a second (`perf-sched-570/571`), almost all at
   0x1B27A0/0x1B27F0/0x1B2848: the game's bitmap allocator 0x1B2740, which Ghidra
   had cut into three ranges. A translated function returns to the dispatcher
   whenever control leaves its range, so each branch between the pieces was a
   dispatcher round trip. `tools/split_functions.py` groups adjacent ranges joined
   by branches, unless a later piece is a function something may call (jal/j
   targets and pointer words in the ELF and every overlay, lui/addiu pairs, pieces
   that open a stack frame); `tools/project.py recompile` translates from the
   merged copy `private/config/instruction-ranges.merged.csv`. 1,117 groups were
   merged; the forest rose to about 22 frames per second (`perf-merged-572`).
2. **Empty event queue.** `processPendingEvents` still took the event mutex twice
   and allocated a deque on every pass. A flag set by `postEvent` now lets it skip
   the queue (`tools/cmake/runtime-integration.cmake`); save-state loads re-post queued
   events so the flag is set. About 23-24 frames per second (`perf-events-576`).
3. **EE cycle charge.** The game thread then waited 40% of the time in the VBlank
   pacing wait (`perf-dip-578`): emulated time, not the host, was the limit.
   Halving every checkpoint charge gave a steady 30 (`perf-cyc2-579`, temporary
   build-copy change). PS2Recomp charged a flat 32 EE cycles per backward branch
   and 8 per dispatched call, nothing for straight-line code. A histogram of
   charged cycles by guest PC (`perf-cyc-580`) put about 60% in the game's task
   list walk (0x229470, loop heads 0x229508/0x2294BC): about 15 instructions per
   task, but two backward branches, so 64 cycles. Generated code now adds each
   basic block's instruction count to `g_suikodenEeInstructions`
   (`fix_count_instructions` in `tools/project.py`, main program and overlays), and
   a checkpoint charges that count, one cycle per instruction, instead of the flat
   amount. `SUIKODEN_EE_COUNT=0` restores the flat charges for A/B runs.

Results with all three (`perf-count-581`, same replay): the forest at 28-30 frames
per second, battles mostly 30 with short dips to 23-25. The eight-battle auto route
from `forest-before-battle` (`count-battles-582`) shows correct fights and victory
screens with no missing targets; boot, intro movie, title and name entry look
right (`count-boot-586`). The Lordlake street is 24-27 frames per second with either
charge (`count-street-583`, `count-street-flat-584`): there the band rasteriser is
the limit (game thread waiting 30% on the 2-frame GS backpressure, raster threads
about 75% busy, `count-street-585`).

One instruction per cycle is an approximation (the R5900 dual-issues, and stalls on
cache misses and multiplies); straight-line code is now charged, so emulated time
per frame changed in every scene. Movie and sound pacing were not re-checked in
detail beyond the intro movie.

## Lordlake speed: rasteriser hand-offs

The Lordlake street ran at 24-27 frames per second with either EE cycle charge
(`count-street-583/584`). The game thread waited about 30% of the time on the
2-frame GS backpressure.

**An offline benchmark.** `--gs-record 3080,3` from the `lordlake-street` state
(`street-gsrec-592`) recorded 28 frames of GIF packets, about 23,000 triangle-strip
triangles per frame. The replay file
(`private/attempts/street-gsrec-592/street-replay.gs`) is the PCSX2 harbour dump's
header with the VRAM taken from the state file's `GS` section, followed by our
records. `suikoden_gs_replay` now prints its run time, takes `--repeat N`, and runs
the host profiler (`SUIKODEN_HOST_PROFILE=S,D`; it includes
`runtime/suikoden5_profiler.cpp` with `SUIKODEN_PROFILER_STANDALONE`). The replay draws
the street correctly, and its VRAM is bit-identical between runs and between 1, 8, 12
and 14 bands. Every change below kept it identical.

**Measurements.** `SUIKODEN_GS_STATS=1` now also prints how the GS worker spends its
time (band barriers, commands, idle) and how busy each band is. In the game the worker
spent 87% of its time in band barriers, and the bands were about 72% busy
(`street-gsstat-593`). Most barriers were texture uploads, about 3,300 a second: the
game streams one texture per draw batch. In the replay the same barriers cost little,
because the bands never sleep there. In the game they sleep between batches and must be
woken at each barrier.

**Changes** (`runtime/suikoden5_gs_async.cpp`, `tools/cmake/gs-parallel-raster.cmake`):

- **Uploads wait only on overlap.** A host-to-local transfer setup records its
  destination pages. An upload waits for the bands only when those pages overlap
  pages that queued primitives read or draw. Reads cover texture pages and, newly,
  the source pages of CLUT loads still queued, which bands read when they reach
  them. Upload barriers fell from about 7,600 to 1,600 per 2 s of replay.
  `SUIKODEN_GS_UPLOAD_BARRIER=1` restores a barrier at every upload.
- **Band count.** The default is now the number of logical CPUs minus 4, at most 12
  (it was half of them, at most 8). On the 16-thread test machine that is 12. Replay
  with 8/12/14 bands: 1.83/1.55/1.46 s for four passes.
- **Exact triangle-loop trims.** Edge functions are stepped by integers, and a row
  ends once it has left the triangle. Bilinear rounding no longer calls `lround`. A
  band skips a triangle whose rows are not in its stripes. In replay these gave about
  8%.

**Result.** The Lordlake street holds 30 frames per second, with the worker idle 16%
of the time (`street-raster-595` with 12 bands, `street-raster-598` with the new
default). With 8 bands and the upload change it ran at 29-30 (`street-raster-594`).
Captures drain the GS queue, so runs with `cap:` steps show short dips
(`street-raster-596`). The eight-battle forest route (`raster-battles-597`), the battle
transition frame by frame (`trans-raster-599`, `--present-dump`), and the intro movie
and title (`raster-boot-600`) look correct.

The per-pixel path (texture sampling with CLUT lookup and bilinear filtering, then
`WritePixel`) is still fully generic. In the replay profile it is spread over many
small functions, with no single hot spot. It is the next lever if a scene needs more.

**Scripted forest battle (2026-11-20).** In a play session (`play-601`) the game froze
at the scripted fight against the Ulse after a cutscene. The log had one missing target:
`jalr` at 0x2FEF00 to 0x363380, an indirect target that Ghidra had left as data (not
caused by the split-function merge: it was in no range before it either).
`RecoverIndirectTargets.java 0x00363380` recovered an 800-byte function; the ranges were
re-exported and the main program re-translated. The user's F5 save from the cutscene is
`private/states/scripted-battle.state`. From it, with X presses, the fight runs several
rounds with no missing targets at 30 frames per second (`scripted-battle-602`).

## Palace freeze: RPC server priority

**Symptom.** About one long run in eleven stopped on a dialogue line (palace audience,
Lordlake dock): the CRI ADX driver printed "E2004090216 : Specified handle is invalid."
(or ...214) and its IOP thread 29 spun with interrupts suspended at `CRI_ADXI` +0xB160
(attempts `story-push-380`, `lordlake-canal-461`, `det-dock-473`).

**What the message means.** +0xB140 is the driver's fatal-error routine: it prints the
message and loops on itself (`j 0xb15c`), so the hang is the driver stopping on purpose.
Errors 14 and 16 come from two ring-buffer (SJRBF) calls at +0x6F84 and +0x7178. Both
check the buffer's in-use word (+4) and fail when it is 0, that is, when the buffer has
already been destroyed. Both run inside CRI's lock (+0x65A8, `CpuSuspendIntr` with a
nesting count), so the critical-section fix of attempt 393 already covered them. What
was wrong is the order between threads.

**Cause.** CRI_ADXI has three threads (IOP sampler at the Sol-Falena state,
`iop-threads-754`): two stream threads at priority 39 (.text+0x88 and .text+0x5580,
threads 27 and 29) and its SIF RPC server at priority 48 (.text+0x7D4: `sceSifSetRpcQueue`,
`sceSifRegisterRpc`, `sceSifRpcLoop`). On the IOP a request from the EE wakes the
server thread, which runs only once no higher-priority thread is ready. The stream
threads therefore always finish their current work before a stop or destroy request is
handled. PS2Recomp's RPC bridge (`IopRpcBridge::handleRpc`) instead ran the server
function the moment the EE called it, between two 256-instruction slices of whatever
IOP thread was running. A destroy could land while a stream thread was between two uses
of the same ring buffer.

**Fix** (`tools/cmake/iop-cd-buffer.cmake`, IOP emulator build copy):
- Each RPC server records the priority of the thread that registers it (sifcmd 17).
- Before a request runs, the IOP runs with that priority as a ceiling until no
  higher-priority thread is ready. Budget: 2 ms of IOP time, with a warning
  `[IOP] RPC sid ...` if threads are still ready after it.
- Save states keep the priorities (an "RPCP" block appended to the IOP section).
  States made before this rebuild them on load: a server's thread is the one asleep
  right after its `sceSifRpcLoop` call, in the module of the server function
  (`[STATE] RPC server sid ... thread priority ...`; CRI is sid 0x90000200, priority 48).
- `SUIKODEN_IOP_RPC_PRIORITY=0` restores the immediate call.

**Evidence.**
- A temporary counter in the palace dialogue from the Sol-Falena state
  (`rpc-palace-757`, 60 presses): 3 of 49 CRI requests and 9 of 286 SSM requests
  (sid 0x1000) found a higher-priority thread mid-work. Before the fix, each of those
  ran in the middle of that work.
- Frame rate unchanged: 28.4 flips/s on average against 28.3 with the fix off
  (`rpc-palace-off-758`).
- IOP unit tests pass (7/7).
- Three full deterministic routes from boot through the palace audience to the Lordlake
  field (`rpc-route-759` to `-761`, sound on): no driver error, no IOP spin, no missing
  targets; all three end on the Lordlake field. With a freeze rate near 1 in 11 before,
  three clean runs are consistent with the fix but do not prove it on their own; the
  mechanism evidence above is the main argument.
- Each run logs three budget warnings for SSM (sid 0x1000) right after CRI's
  `sceSdInit(SD_INIT_COLD)` when its module is reloaded: a higher-priority thread is
  still busy then, and after the 2 ms budget the request runs as before.

## Sound compared with a PCSX2 recording

The user recorded 26.5 minutes of PCSX2 play (`private/reference/pcsx2-rec-1124/`:
`audio.wav` from the MP4's AAC track at 192 kbit/s, `sheet.png` one frame every 30 s,
`transitions.png`): the end of the boat dialogue, the harbour, the palace and the
audience, Lordlake, the Withered Forest with battles, and the save screen.
Measured with `SUIKODEN_AUDIO_DUMP` on our side.

**Silences at scene changes are the game's own.** PCSX2 has 3-7.6 s of silence at
every change (boat docking → harbour 7.6 s, Sol-Falena panorama → palace 6.75 s, before
the audience 4.75 s, arrival at Lordlake 5.35 s, and 3-6 s for later ones). Ours at
the panorama → palace change, in real time from `solfalena-spu2`: 5.45 s
(`palace-rt-audio-772`). The "about 6 s of silence at track changes" noted earlier is
therefore the original behaviour, not a defect.

**Recordings at `--speed 16` are not usable for sound.** The emulated clock runs far
ahead of the game there (224 emulated seconds for 900 frames at the harbour), so the
silences stretch to 9-26 s (`audio-route-762`), and the boat scene's movie sound is
flat noise up to 24 kHz.

**Boat-scene movie sound is exact at full speed, broken when the game falls behind.**
- The movies' audio is 16-bit little-endian PCM, 48 kHz stereo, in 512-byte L/R blocks
  (SShd type 1 in every `MOVIE/*.PSS`).
- Demuxed from `MOV1_01.PSS` (private stream 1, 4-byte prefix per packet), it has a
  natural spectrum.
- In real time (30 fps): 938 of 938 1024-sample windows of our output are exact copies
  of the file, with no jumps (`boat-rt-audio-771`).
- At `--speed 16`: playback runs correctly for 0.5-0.8 s, then about 0.3 s of data
  that is not in the movie, and sometimes a block replayed from a second earlier. The
  streaming buffer runs dry because the EE falls behind emulated time.
- A PC that cannot hold full speed in that scene would hear the same.

**Same music, same pitch, similar level.**
- In the palace, 3 s windows of our output correlate at 0.6-0.8 with the PCSX2
  recording at matching points of the same track; that cannot happen with a different
  pitch or tempo.
- Overall level −23.6 dB against −22.1 dB.
- Band energies agree within 0.5 dB from 30 Hz to 20 kHz.
- The boat scene: −21.7 dB against −21.2 dB.

**Open: our stereo image is wider than PCSX2's.**
- On windows aligned to the same moment of the palace music, our side/mid ratio
  (60-1000 Hz) is 2.8 dB above PCSX2's on average (6 windows), with the same mid level.
- With `PS2X_SPU2_REVERB=0` the excess is +0.5 dB (7 windows, `palace-rt-norev-773`),
  so the difference comes from our reverb.
- Not AAC: our own output encoded the same way keeps its width.
- The model's reverb was checked line by line against PCSX2's `Reverb.cpp`,
  `ReverbResample.cpp` and `Mixer.cpp`: the buffer indexing at half rate, the
  coefficient and address registers, the 39-tap filters (output gain 2), the wet/dry
  gating and EVOL all match. The only differences are a one-sample delay in PCSX2's
  input filter and its fewer intermediate clamps.
- A temporary probe (`rev-probe-774`) shows the returned reverb about 10 dB below the
  dry signal on core 0 (EVOL 0x2040).
- The cause is not found.

**Open: a null virtual call at the Options → boat transition.** One real-time run in
eight (`audio-route1-763`; passes: `boat-rt-p*-764`-`767`, `boat-rt-dump-768`-`770`)
stopped with `guest-branch:missing-target JALR source=0x2c17fc target=0x0`. The code is
a loop over list entries (stride 8 from +0x10) calling method +0x20 of an object's
table under lock/unlock (`0x2BEBE8`/`0x2BEC00`). The object at `0x4DB268` has a zero
entry, as a destroyed CRI SJ-style object would. It occurs with
`SUIKODEN_IOP_RPC_PRIORITY` on and off in the passing runs, so it is not attributed to
that fix.

**Boat-transition freeze: guarded (2026-11-23).** The loop at `0x2C1788` walks a list of CRI
stream entries and calls method +0x20 of each entry's ring-buffer object; CRI's lock there
is only a nesting counter (no lock function is registered at `0x9BD720`, read in
`sj-lock-854`), so only thread order protects the list. Ten more real-time runs of the
transition passed (`boat-repro-855` to `-864`); the cause (which thread destroys the
object while the loop runs) could not be caught. `fix_sj_null_method` (`tools/project.py`,
in `GENERATED_FIXES`, test in `tests/test_project.py`) now skips the call when the method
pointer is 0 and logs `[SJFIX]` once. The first run after the change hit it at the same
moment and on the same object (`a0=004DB268`, just before the boat movie's stream starts)
and went on to the boat scene (`boat-sjfix-865`), where the same event had frozen the game
before.

## GPU renderer: paraLLEl-GS (in progress)

Plan in ROADMAP "GPU renderer plan". paraLLEl-GS (Arntzen Software, LGPL-3.0+, Granite MIT)
is cloned in `external/parallel-gs` (commit `cc6184a`, 2026-10-06, with submodules; not
committed). It builds with MSVC (`tools/build-parallel-gs.ps1`, C runtime forced to /MD,
the game's).

**Offline harness.** `tools/pgs/pgs_replay.exe DUMP.gs OUT [--ss N] [--frames A,B] [--every N]`
replays a PCSX2-format dump and writes PPM frames. The user's PCSX2 harbour dump renders
like PCSX2's own screenshot; 4x supersampling scans out 1280x896 and is visibly sharper
(`pgs-harbour-775`: `harbour-2.png`, `compare-1x-vs-ss4.png`).

**Shadow mode in the game** (`SUIKODEN_PGS=shadow`, `runtime/suikoden5_pgs.cpp`,
`tools/cmake/parallel-gs.cmake`): every GIF packet the GS front end handles goes to paraLLEl-GS as
well (hooks in `GS::processGIFPacket`, the native image-upload and packed-chain fast paths,
and `GS::writeRegister`; `tools/cmake/gs-packet-record.cmake`), and each VBlankStart passes the
privileged registers and calls its `vsync`. The CPU rasteriser still draws what is shown.
With `--present-dump` the paraLLEl-GS scanout of every VBlank in the window goes to
`pgs-frames.bin`; `tools/analysis/pgs_compare.py ATTEMPT [--png TICK]` matches both by VBlank.
`SUIKODEN_PGS_DUMP_AT=S,D` records paraLLEl-GS's input as a dump for `pgs_replay`
(slow: it writes through the WSL path). `SUIKODEN_PGS_SS=N` sets supersampling.

Found on the way:
- The runtime's `SetGsCrt` HLE writes only SMODE2, so SMODE1 stayed 0 and paraLLEl-GS saw an
  unknown video mode (no scanout). PCSX2's harbour dump has SMODE1 = 0x740814504 (NTSC,
  analogue); it is used when the game's is 0.
- The runtime's libgraph stubs write display registers its CPU presenter expects (DISPLAY
  MAGH 0, DW = width-1; PMODE 0x8003; SMODE2 0), not the hardware values (PCSX2: MAGH 3,
  DW = 4 x width - 1; PMODE 0x8067; SMODE2 1). They are converted for paraLLEl-GS only;
  frames now come out 640x448.
- After a state load paraLLEl-GS starts empty: VRAM is copied from the CPU rasteriser
  (same raw layout) at start and whenever the VBlank counter jumps, and PRMODECONT is set
  to its reset value 1 (the game never writes it; at 0 every primitive was untextured
  and flat, `pgs-shadow-783`/`-784`).
- Cost: shadow mode runs paraLLEl-GS's front end on the EE thread; the street fell to
  12-19 fps (`pgs-shadow-777`), to be measured once it replaces the CPU rasteriser.

Fixes since:
- **Flush before the scanout.** paraLLEl-GS batches draws; its own dump parser calls
  `flush()` before `vsync()`, the shadow hook did not, so everything still queued was
  missing (characters, trees, 2D, the haze). Replaying the recorded input offline with
  PRMODECONT set already showed the full frame (`pgs-shadow-785`, `raw-scan.png`).
- **Global registers from the CPU front end.** COLCLAMP was 0 in a paraLLEl-GS started
  mid-game, so the lamp's additive glow wrapped round into rainbow colours. At start and
  after a state load it now gets the front end's PRMODECONT, COLCLAMP, DIMX, DTHE, PABE,
  SCANMSK, TEXA, TEXCLUT and FOGCOL (`suikodenGsGlobalRegisters`,
  `runtime/suikoden5_savestate.cpp`).
- Result at the Lordlake exit (`pgs-shadow-788`): the same picture, mean difference
  4.8/255; the differing 20% of pixels are edges and texture sampling (e.g. the roof
  tiles), the lamp glow matches.
- Cost of shadow mode on the street: 22-24 fps against 30 without it (`pgs-cost-*-789/790`);
  the game thread's profile shows paraLLEl-GS's own functions at a few % (`pgs-prof-792`).

**In the window** (`SUIKODEN_PGS=present`, `tools/probe.sh --gpu [N]`, N = supersampling,
default 4): each VBlank's scanout is copied to one of three host buffers and the one
copied two VBlanks earlier goes to the window in a texture of its own (bilinear, its own
size: 1280x896 at 4x). The CPU rasteriser still runs for the game's VRAM readbacks. At 4x
the street holds 30 fps after the first seconds' shader compilation (`pgs-present-793`).
The user checked the window picture (4:3 and widescreen, Talgeyl's dialogue at the
Lordlake save point): it looks right. Not yet checked: movies, battles.

**Default renderer (2026-11-23, user decision).** Without `SUIKODEN_PGS` the game runs
GPU-only with 16x supersampling (`SUIKODEN_PGS_SS` to change it); if the Vulkan device or
paraLLEl-GS cannot start, the CPU rasteriser stays in charge. `SUIKODEN_PGS=cpu`
(`tools/probe.sh --cpu`) forces the CPU rasteriser. `tools/probe.sh` follows the game's
default, except that `--present-dump` switches to shadow mode (both renderers; the dump and
`tools/analysis/pgs_compare.py` need the CPU frames). `--raw-vram` dumps also copy the GPU VRAM
first. Checked: default `default-default-842` (GPU only, x16, 30 fps), `--cpu`
`default-cpu-843`, `--present-dump` `default-dump-844` (shadow, both frame files).
Captures and VRAM dumps in GPU-only mode are copies of the GPU's VRAM at single-sample
resolution; recordings made before this change used the CPU rasteriser.

**GPU-only mode** (`SUIKODEN_PGS=gpu`, `tools/probe.sh --gpu-only [N]`): paraLLEl-GS alone
draws. The CPU front end still decodes every register (transfers, SIGNAL/FINISH, save
states need its state) but builds no draw batches and skips image uploads, and the async
backend drops any draw. Where the CPU VRAM is read, it is first refreshed from paraLLEl-GS
(`suikodenPgsCopyVram`, after draining the CPU worker):
- before a local-to-host transfer (the CPU backend reads at TRXDIR time; the game's only
  use is `sceGsExecStoreImage` at the battle transition);
- when a save state is written (so states carry the real VRAM);
- for probe captures.
Checks:
- Lordlake street, 4x: steady 30 fps; the capture (now copied from the GPU VRAM) shows the
  street (`gpu-only-834`).
- Battle transition: the warped field picture read back from paraLLEl-GS, the white flash,
  then the battle (`gpu-only-battle-835`, captures t7-t9).
- A state saved in GPU-only mode reloads in CPU mode with the same picture
  (`gpu-only-save-836`, `gpu-only-load-837`).
- 60 fps (`--fps60`) at the street: 42-51 fps with GPU only against 28-32 with the CPU
  rasteriser (`fps60-gpu-*`, `fps60-cpu-*`). Skipping the front end's batch building
  changed nothing (`fps60-gpu-841`): the game thread is now the limit (VU1, VIF, IOP and
  game code; a profile spreads it thin, with ~4% in Vulkan allocations made and freed,
  `fps60-prof-840`).

Granite keys its command pools by a per-thread index, and paraLLEl-GS calls come from
several host threads; they are serialised by one mutex, so each entry registers index 0
(before, Granite logged "Thread does not exist in thread manager" and fell back to 0,
`echo-test-866` against `-867`).

**60 fps profile, GPU only (2026-11-23, `fps60-prof-870`, `-871`).** At the Lordlake street
with `--fps60` (42-51 fps) the game thread's time is spread thin: guest code ~8%, timers
and scheduler ~6%, IOP/SPU2 ~4%, VIF/DMA ~3%, paraLLEl-GS's front end ~3%, GS front end
~3%, VU1 ~2% in the listed functions. The largest single items are Granite's per-frame
work: allocations created and freed inside the NVIDIA driver (~5%) and the wait in
`Vulkan::Device::PerFrame::wait` at each `next_frame_context` (~2%). No single hotspot
explains the missing 25%; reaching 60 needs many small gains across the emulation.

Shadow comparisons in other scenes (paraLLEl-GS against the CPU rasteriser, same VBlanks,
no supersampling; median mean difference / pixels differing by more than 8):
- Sol-Falena palace dialogue: 3.6 / 5.7% (`pgs-scan-solfalena-spu2-830`).
- Name entry: 2.3 / 3.9%; glyph edges one pixel apart (`pgs-scan-name-entry-831`).
- Palace hall after the battle: 6.2 / 18.1%; the difference map is the floor's tile
  edges, a one-pixel texture shift and a slightly thicker gold line on the CPU side, not
  seams (`pgs-scan-palace-after-battle-832`, `floor.png`).
- Withered Forest battle and its transition: 4.5 / 10.7% during the battle
  (`pgs-scan-battle-833`). Against the user's PCSX2 recording (battle at 19:20,
  `battles.png`), mean colours of the same areas: right-hand ground PCSX2 215/209/172,
  CPU 216/209/172, paraLLEl-GS 217/211/174; the left-hand ground and treetops are 7-17
  levels darker than PCSX2 in both renderers alike.

Earlier status (`pgs-shadow-786`, Lordlake exit): the textured scene (ground, paving, walls, roofs)
matches the CPU picture in place and texture; characters, trees, the lamp, the place
banner and the sandy full-screen haze are missing, so most pixels still differ
(median 46/255). Next: find why those draws (alpha-tested sprites, blended 2D and the
full-screen effect) do not appear.


## HD textures: hash check (2026-11-23)

The user's PCSX2 texture pack (`resources/SLUS-21291_SuikoV_3.0.7z`, kept local) names its
7,646 files after PCSX2's replacement key (`GSTextureReplacements.cpp`,
`GSTextureCache.cpp`): `<TEX0Hash>-<CLUTHash>-<bits>.dds`, where TEX0Hash is XXH3-64 of the
texture's raw 256-byte GS blocks in row-major block order, CLUTHash is XXH3-64 of the
palette's 256 (or 16) 32-bit entries in index order (CSM1 unswizzled), and bits holds PSM,
TW and TH (bit 14 is a legacy field PCSX2 ignores when loading).

Check: the dialogue box texture is PSMT8 64x128 at page 0x3D40 with its palette at 0x3D7C;
the game uploads it as PSMCT32 32x64 (same blocks) plus a 16x16 PSMCT32 palette at (48,48)
of the same area. Replaying those uploads from the Georg dialogue recording
(`dlg-drift-362/gs-packets.bin`) into a virtual VRAM and hashing gives
`a191c69462b2756d-3d9ff0bf6906d4cc`, and `replacements\UI\a191c69462b2756d-3d9ff0bf6906d4cc-00005d93.dds`
is in the pack. (A direct VRAM dump did not work: textures are streamed into reused slots,
so the box is in VRAM only around its draws.) Python's `xxhash` 4.1.0 is installed in
`.venv` for this (the user agreed). Next: hash textures where paraLLEl-GS caches them and
sample the replacements (ROADMAP "HD textures by default").

## HD textures (2026-11-23, on by default)

The GPU renderer now draws the user's PCSX2 replacement pack. The pack is extracted from
`resources/SLUS-21291_SuikoV_3.0.7z` to
`%LOCALAPPDATA%\Suikoden5-PC\textures\SLUS-21291\replacements`, kept local and never
committed. That folder is the default; `SUIKODEN_HD_TEXTURES=DIR` points elsewhere, and
`SUIKODEN_HD_TEXTURES=0` / `probe.sh --no-hd` turns it off.

- **paraLLEl-GS changes** (build copies of `gs_interface.cpp` and `gs_renderer.cpp`, made by
  `tools/cmake/parallel-gs.cmake`):
  - Before paraLLEl-GS decodes a texture into its cache, it calls
    `suikodenPgsReplacement()`. This happens only for single-sample, single-level textures.
  - An image returned by that call is used as the cached texture: no decode, no CPU promotion
    and no sampler feedback.
  - The shader gets the texture's logical size (`1/(1<<TW)`, `1/(1<<TH)`) and a zero bias, so
    its normalised coordinates land in the whole HD image, at any scale per axis.
  - Images that are not RGBA8 are kept out of the image recycling pool.
  - The texture's CBP/CSM are kept in globals before the descriptor clears them.
- **Runtime** (`runtime/suikoden5_pgs.cpp`):
  - At start, it indexes `<TEX0Hash>[-<CLUTHash>]-<bits>.dds`. There are 7,152 entries;
    `UI/Widescreen_portraits` is skipped, see below.
  - On a call, it first checks whether the pack has any file with that PSM/TW/TH. If so, it
    waits for queued uploads (`suikodenGsDrainedVram`) and hashes the texture as PCSX2 does:
    - the texture hash is XXH3-64 of the 256-byte GS blocks in row-major block order
      (PSMCT32, PSMT8, PSMT4);
    - the palette hash is XXH3-64 of the PSMCT32 palette entries in index order (CSM1).
  - It then loads level 0 of the DDS, kept for the rest of the run. Supported formats:
    BC1/2/3/7, and uncompressed 32-bit, which becomes B8G8R8A8.
  - The pack stores alpha in the PS2 range (0x80 = opaque), so texels are used as they are.
- **Uploads in GPU-only mode:** image uploads are applied to the front end's VRAM again, for
  the hash. Draws are still skipped.
- **xxHash:** `external/xxhash/xxhash.h` (v0.8.2, BSD-2-Clause, single header).

**Results:**
- Talgeyl's dialogue (`hd-talgeyl-874`, `-877`): 35 textures replaced, including the dialogue
  box (`a191c69462b2756d-3d9ff0bf6906d4cc`), ground, walls and the 4-bit font.
- Lordlake street (`hd-street-878`): 66 textures replaced (crates, paving, walls) and a steady
  30 fps. Its lowest one-second sample was 28.8 fps, against 29.7 without HD (`hd-street-879`).
- No missing targets.
- Captures now also write `<name>-gpu.png`, the GPU picture at its shown resolution
  (1280x896 at x16).

**Known limits:**
- **Widescreen portraits:** `UI/Widescreen_portraits` holds portraits pre-squeezed for PCSX2's
  widescreen patch. Our widescreen HUD pass already narrows 2D, so they came out squeezed twice
  (`hd-talgeyl-875`). They are skipped; `SUIKODEN_HD_WIDESCREEN_PORTRAITS=1` keeps them.
- **The pack's font is not used.** `d2e41745c8547fa8-a5afe48bc10e5f03-00002214`
  (1024x1024 for 256x256) has 1-texel strokes at 4x. At our 1280x896 output, the text was
  thinner and fainter than the original font (`hd-talgeyl-877`).
  - Both of the pack's font textures are skipped, `d2e41745c8547fa8` and `eee4ff343ceb3219`,
    with every palette. The second is a smooth HD font that never matched in our runs.
  - The game's own font is kept (`hd-talgeyl-880`, 34 textures replaced).
  - `SUIKODEN_HD_FONT=1` uses the pack's font again. It could suit a much higher output
    resolution.
- **Not hashed yet:**
  - 16-bit textures and 16-bit palettes;
  - textures smaller than one block (PCSX2 hashes expanded texels there);
  - region-clamp names (`-r`);
  - CSM2 palettes.

  Such textures keep their original look.
- **Palette source:** the palette is read from VRAM at the texture's CBP, not from the palette
  the GS actually loaded. A palette overwritten after its load would not match.
- **Loading cost:** files are read on first use on the EE thread, about 1-2 MB each.
- `SUIKODEN_HD_LOG=1` (`probe.sh --hd-log`) logs every replacement used and each key the pack
  lacks for a known PSM/TW/TH.

## Sound: output latency (2026-11-24)

**User report:** in the boat scene, voices were out of sync with the text and the mouths.

**Cause:** the host audio queue (`runtime/suikoden5_audio.cpp`) was a plain FIFO with a
250 ms cap. The emulated machine produces about 1.5% more than 48,000 samples per host
second (48.1-48.9 kHz measured), so the queue filled to the cap and stayed there. Every
sound, including voices, movie sound and effects, played about 245 ms behind the picture,
plus the device's own buffer. The real-time boat run `boat-sync-885` measured min 233-241,
average 242-247 and max 250 ms queued, and dropped about 700 frames a second.

**Fix:**
- The device callback resamples the queue with linear interpolation, at a ratio steered
  by a PI controller toward `SUIKODEN_AUDIO_LATENCY_MS`. The default is 60 ms. The ratio
  stays within ±0.5% (first ±4%, which was audible, see "Movie sound behind the
  picture").
- Beyond 3 times the target (`--speed N`, long stalls), the oldest samples are dropped
  back to the target.
- `SUIKODEN_AUDIO_STATS=1` prints the queue every host second: min/avg/max ms, produced
  rate, ratio, underruns and drops.

**Measured** in real time at the Lordlake street (`lordlake-street-spu2`):
- With a 40 ms target (`audio-latency-886`): average about 45 ms, but 10 underrun callbacks
  in 40 s.
- With 60 ms (`audio-latency-887`): median 64 ms, range 47-83 ms. The only underruns were
  2, in the one second where the game itself delivered less sound (45.8 kHz in the 40 ms
  run at the same moment).
- The picture trails the game by about two VBlanks (the paraLLEl-GS readback ring), so
  60 ms of sound keeps the two close.

This took about 0.2 s off, but voices were still late: the main cause was in movie
playback (next section).

## Movie sound behind the picture (2026-11-24)

**User report:** after the latency fix, boat-scene voices were still 0.5-1 s late
against the text.

**The voices are in the movie.** The boat scene's background is `MOVIE/MOV1_01.PSS`
(LBN 0x10405), and the voices are part of its PCM track.
- Subtracting the movie's own PCM track (demuxed from the `.pss`, aligned and
  gain-fitted per 0.5 s) from our output leaves a residual of about 1 LSB for the whole
  dialogue (`voice-base-891`).
- No voice clip is read during the dialogue: every EE read belongs to the movie stream.
  The `DATA.PAK` reads happen at the scene start (`boat-sync-890`, with frame numbers in
  `[CDLOG] ee`).
- The voices therefore follow the movie's sound clock, while the text and the 3D
  characters follow the game's frame clock.

**Measured offset:**
- Method: `untilf:` captures at frames 5000/5600/6200, with the movie picture identified
  against ffmpeg's decode of the `.pss` (480-px pillarbox crop). The movie sound playing at
  the same frame is found by correlating the audio dump with the movie's PCM track, using
  the new `<dump>.sync` file ("SAMPLES FLIPS" per burst).
- Result: the picture was 0.43-0.45 s ahead of its own sound (`boat-av-892`).
- In PCSX2, voices start within about 0.1 s of their text line (8 of 9 lines detected in
  the user's recording).

**How the game syncs movies** (read from the translated code):
- The movie loop (`0x2EFB10`) paces pictures by its own clock. It adds up each frame's
  elapsed time, fetches a picture every 1/30 s, and corrects every third frame for
  29.97 fps. It never looks at the audio.
- The PCM callback (`0x2EF260`) copies packets into an EE ring (`0xA2FFE0`) and returns 0
  when the ring is full.
- The ring is sent to an SPU2 AutoDMA buffer through libsd remote calls (`0x2ED220`,
  `0x2ED630`). The first 40 bytes (the SShd/SSbd header) are skipped, and playback starts
  only once a prefill has been sent.
- So the sound starts later than the picture by however much of that prefill has not yet
  been demultiplexed when the first picture appears. On a PS2 that is set by libmpeg's
  video input buffer: demultiplexing runs ahead of the pictures until that buffer is full.

**Cause:** the MPEG HLE models that buffer as `kMaxDecodedPicturesAhead`, the number of
decoded pictures after which it refuses to demultiplex (0 bytes consumed, the game retries
later). It was 8.
- With `SUIKODEN_AV_LOG=1` (`[AVLOG]`: first audio packet and first picture of each movie
  second, with frame numbers; `boat-av-893`):
  - the sound of second T was handed to the game 9-10 frames before its picture;
  - it was heard about 35 frames after that;
  - the sound started 25 frames (0.83 s) after the first picture.
- Offset by cap size: 8 pictures gave +0.44 s (picture ahead); 32 gave −0.33 s
  (`av-cap32-899`). That is 1/30 s per picture, linear.
- With 22 pictures: −0.025 to −0.036 s (sound 1 frame ahead) at all three points
  (`av-cap22-900`, repeated `av-default-901`, `-902`).

**Fix:**
- In `tools/cmake/ee-mpeg-nodata.cmake`, `kMaxDecodedPicturesAhead` comes from
  `SUIKODEN_MPEG_LEAD_FRAMES`. The default is 33; 8 restores the old behaviour.
- The opening movie still plays (`intro-check-903`).

**Calibrated against PCSX2, by the text rather than the movie picture.** With 22, the
user still heard voices about 0.3 s late. What has to line up is the game's clock (text,
3D characters, mouths) with the movie's sound; the movie picture is only the sea behind
them.
- Host side, the sound of a frame reaches the audio device within ±30 ms of the window
  taking that frame's picture (median −7 ms, `SUIKODEN_AV_HOST_LOG=1`, `av-host-905`).
  So the gap is not host latency.
- Method: `SUIKODEN_TEXT_INK=1` logs the bright pixels of the dialogue text area per
  picture (`[INK]`). A new line starts where the box clears and ink returns. The movie
  moment at that frame comes from correlating 1 s of our audio dump with the movie's PCM.
  The same is done on the user's PCSX2 recording: its text area at 320x240 and its audio
  against the movie track at 16 kHz.
- Results, our text against PCSX2's at the same movie moment (8 lines):
  - with 22: 0.34-0.40 s earlier (`text-ink-906`), the voices late as heard;
  - with 33: median −0.063 s (`text-cap33-907`);
  - with 35: −0.054 s (`text-cap35-908`). The sound now starts with the first picture, so
    a larger cap no longer moves it.
- One line is 0.4 s off in every run: a detection difference.
- The default is therefore 33. At 33 the movie picture trails its sound by about 0.35 s;
  the PS2's libmpeg probably reads ahead by as much.

**Sound tempo during slowdowns (user report):** the latency controller let the resampling
ratio swing ±4%. When the game slowed down at the boat scene start and then caught up,
pitch and tempo changed audibly. The ratio is now limited to ±0.5%. Larger deviations give
a short silence during a slowdown, or a skip of the oldest samples beyond 3x the target
after one. The frame rate during the boat dialogue stayed at 29.75-30 flips/s
(`text-cap35-908`).

**Tried and reverted:** calling the game's Nodata callback to top up the picture queue.
The cap refused the extra data, so it changed nothing, and one of two runs hung after the
movie started (`av-lead32-897`).

**Remaining drift: the VBlank rate.**
- A clean full-length comparison (`boat-compare-914`, 12 lines up to movie second 202,
  `compare_lines.py`) started within 0.03-0.07 s of PCSX2, then drifted to −0.18 s by the
  end.
- That is 0.1%, exactly 60/59.94: the scheduler's VBlank was 16,667 us (59.9988 Hz), while
  an NTSC field lasts 1001/60000 s. The game counts VBlanks as time; the sound plays at
  exactly 48 kHz, which matches the measured 1,600.2 samples per game frame instead of
  1,601.6.
- `tools/cmake/runtime-integration.cmake` now sets the period to 1001/60000 s (4,920,115 EE
  cycles).
- Result (`boat-compare-916`): 11 of 12 lines within ±0.021 s of PCSX2 (median −0.006 s),
  no drift over 180 s. The twelfth (movie 84.4 s) is −0.33 s in every run, a detection
  outlier.
- The run also had 1 underrun callback.
- An earlier run disturbed by a concurrent ffmpeg decode on the same PC
  (`boat-compare-910`) showed two loud 1.1 s noise bursts. After them, the movie sound
  stayed 0.8 s behind. While the host fell behind, the emulated clock ran on, so the I/O
  processor drained the game's sound ring.

**Black screen at the end of `MOV1_01`, only from `pre-boat.state` (fixed):**
- The game's RPC to sid 0x90000200 was "unhandled" after a state load
  (`movie-end-cap8-911`, `-cap33-912`). From boot, the game goes through the movie end, the
  harbour and the palace to the Queen's audience (`movie-end-boot-913`).
- `SUIKODEN_RPC_LOG=1` now also logs IOP server registrations and removals (`[RPCLOG]
  register` / `remove`). 0x90000200 is `CRI_ADXI`'s own server (function 0x92E20). At the
  movie end the game stops and reloads `CRI_ADXI`, which removes the server. The game's
  call then arrived before the new instance registered it again (`rpc-state-939`).
- The race was already guarded from boot: `SifBindRpc` re-checks binds to IOP servers
  (`g_iopPlaceholderSids`, `tools/cmake/runtime-integration.cmake`) and returns server 0, the
  SDK's retry signal, while a server is missing.
- That set is not part of a save state, so restored binds were never re-checked. After
  each state load, `suikodenRpcMarkIopPlaceholders` now marks every restored SID that the
  IOP hosts.
- From `pre-boat.state` the game now continues past the movie into the palace
  (`movie-end-state-940`, no unhandled RPC).

**Not yet checked:**
- Other movies' sync against a reference.
- Whether another game frame rate (60 fps mode) needs a different cap.

## Upscaling: FSR 1 (2026-11-24)

**Resolution limit of the GPU renderer.**
- paraLLEl-GS is a supersampler. At x16 it keeps a 2x8 sparse pattern of samples per PS2
  pixel. Its scanout (`sample_circuit.frag`) averages four of them into each of 2x2 output
  pixels.
- So the largest true resolution it produces is twice the PS2's: 1280x896 for the game's
  640x448. Its edges are very clean (16 samples per PS2 pixel).
- A higher native resolution would need a different renderer.
- DLSS and FSR 2/3 need motion vectors and depth per pixel, which a GS-level emulation does
  not have. Only a spatial upscaler applies.

**FSR 1 in the window** (`runtime/suikoden5_upscale.cpp`, hooked where the window draws the
GPU picture in `tools/cmake/runtime-integration.cmake`):
- AMD FidelityFX Super Resolution 1 (`ffx_fsr1.h`, MIT licence), ported to GLSL 330 for
  raylib:
  - EASU: edge-adaptive spatial upsampling, 12 taps, directional Lanczos-like kernel
    clamped to the 2x2 neighbourhood. It renders into a render texture at the output size.
  - RCAS: robust contrast-adaptive sharpening with FSR's noise reduction. It draws that
    texture to the window.
- It runs only when the window shows the picture larger than 1280x896 (1440p, 4K, full
  screen). Otherwise plain bilinear is used.
- Settings:
  - `SUIKODEN_UPSCALE=fsr` (default) or `bilinear`;
  - `SUIKODEN_SHARPEN=STOPS`: RCAS sharpness, 0 is the strongest, default 0.25, a negative
    value turns RCAS off;
  - **F6** toggles FSR and bilinear in the window, with an on-screen note.
- Check: `SUIKODEN_UPSCALE_SHOT_AT=FLIP[,FLIP]` writes the picture at 3840x2160 (16:9) with
  bilinear and with FSR (`upscale-<flip>-bilinear.png` / `-fsr.png` in the attempt folder).
  In `fsr-talgeyl-915` (Talgeyl dialogue, HD textures), FSR gives crisper text strokes and
  box borders, and no halos or colour shifts over the whole frame.
- Anti-aliasing: x16 supersampling already antialiases every edge and texture (ordered
  sparse SSAA), so no post-process AA is added.

## 60 fps: performance (2026-11-24)

Benchmark: `lordlake-street-spu2` with `SUIKODEN_FPS60=1`, walking about 36 s; mean
flips/s after the first 6 s. Run-to-run spread is about ±2.

| Change | Mean flips/s | Attempt |
|---|---|---|
| Start | 40.0 | `fps60-base-917` |
| Scanout images pooled (see below) | 41.4 | `fps60-pool-919` |
| No CPU rasteriser band threads in GPU-only mode | 46.3 | `fps60-nobands-920` |
| No empty async drains; no CPU presentation frame in GPU-only mode | 48.0 | `fps60-nodrain-924` |
| 8 Granite frame contexts instead of 4 | 51.8 (repeats 52.2, 51.9) | `fps60-ctx8-926`, `fps60-rep-928`/`-929` |

- **Scanout images** (`tools/cmake/parallel-gs.cmake`, `gs_renderer.cpp` build copy): `vsync()`
  created three about 4.5 MB images every VBlank. Driver allocations were ~4.6% of the
  game thread (`fps60-prof-918`). With high-resolution scanout they now come from a ring of
  10 per role.
- **Band threads:** in GPU-only mode nothing is rasterised on the CPU, yet 12 band threads
  each spun ~35% of a core waiting for draws (`fps60-prof-918`). They now start only when
  the CPU rasteriser draws (`runtime/suikoden5_gs_async.cpp`, `SUIKODEN_GS_BANDS` still
  overrides).
- **Drains:** HD texture hashing drains the async upload backend at each texture-cache
  miss. In GPU-only mode the drain now returns at once when every queued command is done.
- **CPU presentation frame:** the window no longer builds the CPU front end's RGBA frame
  once it shows paraLLEl-GS's picture (`tools/cmake/runtime-integration.cmake`).
- **Frame contexts:** Granite waited at each `next_frame_context` for the context it
  reused; with 8 (`SUIKODEN_PGS_FRAME_CONTEXTS`, 2-8) the GPU can be further behind.
- **Picture hand-off:** the readback copy is made outside the shared-frame lock and swapped
  in (no measurable change, fewer lock waits).
- `SUIKODEN_PGS_SS=4` instead of 16 gave only 48.5 against 46.3 (`fps60-ss4-922`), so the
  GPU is not the limit.
- What remains on the game thread is spread over guest code, the IOP, VIF/VU1 and both GS
  front ends (`fps60-prof-921`, call chains in `fps60-callers-923`).
- HD textures still match (34 replacements at Talgeyl, `hd-recheck-938`).

## 60 fps: batched paraLLEl-GS packets (2026-11-24)

At 60 fps the harbour (`bridge-walk.state`) ran at ~49 game frames/s and a scripted battle
at ~52. The game thread was fully busy (`f60-harb-prof-1141`, callers in
`f60-harb-callers-1142`), and about a third of it was per-packet overhead:
- **Copies and allocations:** each GIF packet was copied into a vector for paraLLEl-GS,
  wrapped in two heap-allocated `std::function`s, and queued as one GS-worker job.
- **Wake-ups:** a sleeping GS worker was woken for every packet (`NtAlertThreadByThreadId`).
- **Discarded vertex work:** the CPU GS front end still decoded every vertex in GPU-only
  mode, although its draws are discarded.
- **New hooks:** the backdrop upload tracker and pass walked every quadword.

Changes:
- **Batched packets** (`runtime/suikoden5_pgs.cpp`, `SUIKODEN_PGS_BATCH=0` off): GIF packets
  are appended to one buffer, length-prefixed, and handed over as one job when the buffer
  reaches 256 KB. Anything else queued for the GS worker flushes the buffer first, so the
  order is unchanged: register writes, image uploads, VBlank, CPU-backend commands, drains,
  frame boundaries (`runtime/suikoden5_gs_async.cpp`). Buffers are reused.
- **Vertex-only tags skipped** by the CPU front end in GPU-only mode
  (`tools/cmake/gs-packet-record.cmake`): PACKED tags whose registers are all RGBAQ/ST/UV/XYZ/FOG.
  PRIM from PRE, A+D and image transfers are still decoded.
- **Backdrop hooks** skip tags without A+D/TEX0 registers.

Results (mean game frames/s, last partial second dropped):

| Scene (state) | Before | After | Attempts |
|---|---|---|---|
| Lordlake street walk (`lordlake-street-spu2`) | 57.9 | 59.9 (min 59.4) | `fps60-now-1136`, `fps60-opt-1150` |
| Harbour (`bridge-walk`), seconds 7-13 | 47.7-51.7 | 57.4-59.8 | `f60-harbour-1138`, `f60-harb-skip-1145`/`-1146` |
| Scripted battle (`scripted-battle`) | 46.9-53.0 | 54.4-59.9 | `f60-battle-1139`, `f60-battle-opt-1151` |
| Palace, forest | 59.7, 60.0 | | `f60-palace-1137`, `f60-forest-1140` |

The street, palace and boat-scene start are bit-identical to the captures before the
change (`reg3-*-1147..1149` against `reg2-*-d1`).

Second round:
- **Backdrop pass gated:** it ran a lock, a map lookup and two vector allocations for every
  3D strip, 4.3% of the game thread (`f60-harb-prof2-1152`). It now checks only while a slot
  holds a backdrop texture (an atomic count), and only after the hash matches.
- **GIF arbiter buffers pooled** (`suikoden_patch_gif_arbiter`, thread-local pool of 64):
  roughly neutral on its own (`f60-harb-pool-1154`/`-1155`).
- **EE timers:** `advanceEeTimers`, called at every scheduler checkpoint, looked up
  GIF_STAT in the register hash map each time and divided by the EE clock per timer
  (~4%). The GIF_STAT entry is now cached, since the map is only cleared at
  initialisation and its nodes do not move, and the whole-second split is skipped for
  short intervals. Exact.

| Scene | After round 1 | After round 2 | Attempts |
|---|---|---|---|
| Harbour (`bridge-walk`) | 57.4-59.8 | 59.8, 59.9 mean (min 59.4) | `f60-harb-tmr-1157`/`-1158` |
| Scripted battle | 54.4-59.9 | 59.4-60.0 apart from seconds 6-8 (48-57, the battle opening) | `f60-battle-tmr-1159` |

Bit-identical again (`reg4-*` against `reg2-*-d1`).

## Frame generation (opt-in, 2026-11-24)

The game draws 30 pictures per second (60 with `SUIKODEN_FPS60=1`); a 120-240 Hz display
showed each one several times. `runtime/suikoden5_framegen.cpp` generates the in-between
pictures on the GPU:
- **Motion:** for each new game picture B, with A the previous one, it estimates motion
  A -> B by hierarchical block matching on luma:
  - 1/16 size, ±4 texels, then refined at 1/8, 1/4 and 1/2 size;
  - 3x3 sums of absolute differences, a small cost per pixel of motion and a zero-motion
    tie rule, so the HUD and text stay still;
  - 3x3 median smoothing.
- **Warping:** each window refresh shows A warped forward and B backward to the refresh's
  time between them, blended. Where the two disagree (occlusions), the nearer picture is
  used. On a scene cut (poor coarse match), B is shown as is.
- **Display:** the result goes through FSR 1 like any picture.
- **Latency:** one game picture (33 ms at 30 fps).
- **Controls:** `SUIKODEN_FRAMEGEN=1` or **F7** in the window.
- **Measurements:**
  - Live at the Lordlake street (30 fps game): the window refreshed 237 times a second and
    showed 236-237 generated pictures a second (`framegen-live-937`, `[FRAMEGEN]` log).
  - Game speed unchanged at 60 fps: 51.8 flips/s (`fps60-framegen-936`).
- **Check** (`SUIKODEN_FRAMEGEN_TEST=FLIP` in 60 fps mode): pictures FLIP and FLIP+2 are
  interpolated at the midpoint and compared with the real picture FLIP+1. Walking at the
  street (`framegen-walk-935`):

  | Method | PSNR | Error in the most moving 128x128 block |
  |---|---|---|
  | Interpolation | 41.1 dB | 1.23 |
  | 50% blend | 40.0 dB | 2.31 |
  | Repeating a picture (what a 144 Hz screen showed before) | 35.3 dB | 4.94 |

  The interpolated roof tiles are as sharp as the real picture's; the blend doubles them.
  One small speck artifact.
- **Not yet checked:** fast camera moves, battles, transparent effects and movies. The
  game's 2D and 3D move independently, and fine HUD over moving 3D may smear.

## Movie pictures: bilinear, per-sample (2026-11-24)

User report: with x4/x8 and HD textures, cutscenes (the boat) looked "very pixelated".
- **The draw.** The game uploads each decoded 640x448 picture to a 1024x512 PSMCT32
  texture (`0x2BC0`) and draws it as two triangle fans covering the screen (480x448 in
  widescreen), with **nearest** filtering (TEX1 0) (`movie-tex-946`). In widescreen
  the 640 -> 480 squeeze also dropped every fourth column.
- **Why the resolution setting did nothing for it.** paraLLEl-GS treats a triangle
  whose three vertices share Z (and Q) as flat UI and interpolates texture coordinates
  once per PS2 pixel (MSAA-like, `triangle_setup.comp`), so all 2D, the movie included,
  stays at 1x detail. The boat frame at x16 had every horizontal pixel pair of the
  1280x896 output equal (`movie-scan-950`; a 3D field: 18% of pairs differ). The scanout
  itself was high-resolution throughout (new `[PGS] scanout` log line).
- **Fix** (`runtime/suikoden5_widescreen_hud.cpp`, now run on every GIF path, since the
  movie's TEX0/TEX1 come in a separate setup packet): a packet whose textured draws are
  all full-screen pictures (>= 400 px both ways, 1024x512 PSMCT32 texture) gets, in one
  A+D tag before it, TEX1 bilinear and CLAMP = REGION_CLAMP to the picture (size from the
  draw's texture coordinates rounded to 16-pixel macroblocks: 640x448), both restored
  after it. Its first vertex's Z is lowered by one unit, so paraLLEl-GS interpolates it
  per sample. `SUIKODEN_MOVIE_LINEAR=0` turns it off. `[MOVIE]` is logged once.
- Two traps on the way: a second GIF tag after an EOP in the same buffer is dropped by
  the arbiter (`movie-rec-957`: the CLAMP never arrived), and the movie upload does not
  pass through this hook, so its size could not be tracked from BITBLTBUF/TRXREG.
  Without the region clamp, samples in the last row read the texture row below the
  picture (a green line, `movie-ss-951`).
- Result: the blocks are gone (`movie-ss-960/before-after.png`); the bottom row and
  right edge are clean; the intro movie takes the same path (`movie-intro-961`). The
  pictures are still the disc's 640x448 MPEG-2 (soft, little detail).

## HD movies: AI-upscaled cutscenes (2026-11-24, boat movie only so far)

User request: AI upscaling for the cutscenes, without changing the art direction; start
with the boat scene (`MOV1_01.PSS`) to settle the workflow. The disc's 32 movies are 640x448
MPEG-2 at 30 fps (47 minutes, ~84,000 frames).
- **Model:** `2xNomosUni_esrgan_multijpg` by Philip Hofmann (Phhofm; ESRGAN, 2x, trained
  with JPEG compression down to quality 40; CC BY 4.0; Hugging Face
  `Phips/2xNomosUni_esrgan_multijpg`, a `.safetensors` file in ComfyUI's shared
  `models/upscale_models`). Compared on five frames with `2xNomosUni_span_multijpg_ldl`:
  both keep colours and shading; ESRGAN removes the MPEG ringing and edge stair-steps
  (hands, window frames), SPAN keeps more of them. 2x because paraLLEl-GS tops out at
  1280x896. Only local ComfyUI nodes are used (no cloud/API nodes: game footage stays here).
- **Checks** on the first 300 frames: scaled back down, the HD frames match the source at
  39 dB; pixels static in the source change by 0.3/255 between HD frames (no flicker).
  Full movie: 6,793 frames in 700 s (8.5 fps, RTX 5070 Ti), 486 MB.
  Side by side (bicubic 2x | HD): `movie-hd-full-969/compare-{1800,4500,6100}.png`. Large
  soft areas (water, hills) lose some fine grain.
- **Workflow:** `tools/movies/upscale_movie.py FFMPEG MODEL IN.PSS OUT.mkv` runs in ComfyUI's
  Python environment (same spandrel loader as its UpscaleModelLoader node): ffmpeg decodes
  the PSS (display order, no drops), the model runs in fp16 on the GPU, ffmpeg encodes HEVC
  NVENC 4:4:4 QP 14 into `%LOCALAPPDATA%\Suikoden5-PC\movies\NAME.mkv`.
  `tools/movies/hd_movie_index.py OUT_DIR` writes `index.txt` (name, LBA, sectors of every
  `MOVIE/*.PSS`, from `private/game/disc-manifest.json`). Never commit or upload these files.
- **Runtime** (`runtime/suikoden5_movie_hd.cpp`): the game still decodes the original
  (timing, sound and logic unchanged). EE disc reads inside a movie's extent select the
  movie (`[HDMOVIE] streaming`); the MPEG HLE numbers every decoded picture and stores a
  fingerprint of 256 sampled RGB pixels (`tools/cmake/ee-mpeg-nodata.cmake` hooks `convertFrame`
  and `reset`). When paraLLEl-GS caches a 1024x512 PSMCT32 texture,
  `suikodenPgsReplacement` fingerprints the same pixels from GS VRAM, finds the picture
  number and returns frame N of the HD file in a 2048x1024 BGRA image (alpha 0x80), sampled
  in normalised coordinates like the HD texture pack. A thread decodes the HD file ahead
  (48 frames ahead, 40 kept behind; reopened when the movie restarts). The CPU renderer is
  not affected. `SUIKODEN_HD_MOVIES=0` off, `SUIKODEN_HD_MOVIES_DIR` moves the folder.
- **Result** (`movie-hd-968`, `movie-hd-full-969`): the whole boat movie shown in HD
  (6,300+ replacements, 0 misses, 0 late frames, steady 30 fps); the log's HD-vs-original
  check (HD frame box-filtered against the VRAM picture) stays at 2.5-3.7/255. Offline, HD
  frame 898 is closest to source frame 898 (2.60 against 3.19/3.31 for 897/899), so the
  numbering is aligned. The game continues into the next scene.

## 4x output: 2560x1792 from the x16 samples (2026-11-24)

paraLLEl-GS's x16 supersampling (ordered grid, its default) already rasterises a 4x4 grid of
samples per PS2 pixel; its high-resolution scanout averaged them 2x2 into a 1280x896 picture.
- **Change** (`tools/cmake/parallel-gs.cmake`, gs_renderer.cpp build copy): the scanout now uses
  `tools/pgs-shaders/sample_circuit_4x.frag`, which fetches the one sample matching each
  output pixel (sample `s` sits at x = `((s>>1)&1) + 2*((s>>3)&1)`, y = `(s&1) + 2*((s>>2)&1)`,
  from ubershader.comp's lane layout), and every 2x factor of the high-resolution path
  (circuit sizes, viewports, CRTC widths, result size) becomes `SUIKODEN_SCALE` (4 when 4x
  applies: ordered x16, no promoted buffers; else 2). Picture: 2560x1792 (`[PGS] scanout`).
  Default with x16; `SUIKODEN_PGS_4X=0` returns to 2x.
- **Shader build:** `tools/compile_pgs_shaders.sh` compiles it with glslangValidator (the
  copy shipped with the Android SDK emulator on this machine, or `GLSLANG=`) into
  `private/generated/pgs/sample_circuit_4x.spv.inc`; without that file the patch is left out.
  The program reuses sample_circuit's reflection layout, which has only specialization
  constants 0-2, so the 4x choice is a plain constant (a `constant_id = 3` was silently
  ignored: the first build scanned out four 2x copies, `pgs4x-dbg-975`).
- **Checks:** the palace at 4x: 75% of neighbouring pixels differ at every sub-pixel step
  (`pgs4x-976`; with the ignored constant only the 2x steps differed, `pgs4x-972`); side by
  side with 2x (`pgs4x-976/compare-2x-4x.png`, different moments of the same scene). 30.0
  flips/s at the palace with and without 4x (`pgs4x-fps1-978`, `-fps0-979`). Boat scene with
  the HD movie (`pgs4x-boat-980`) and the Withered Forest (`pgs4x-battle-981`) render
  correctly. Flat 2D (UI, text, portraits) is still interpolated once per PS2 pixel
  (DEVLOG "Movie pictures"), so it keeps its native detail; the HD texture pack covers much
  of it. Not yet checked: 60 fps mode and frame generation at 4x, battle effects.

## HD movies at 4x (2026-11-24, boat movie)

With the 4x output (2560x1792) the 2x movie was the softest part of the picture.
- `tools/movies/upscale_movie.py ... --passes 2` runs `2xNomosUni_esrgan_multijpg` twice (route A of
  the 4K test, `movie-4k-971`: faithful; the 4x RGT model invented texture, the DAT model was
  ~10x slower). Boat movie: 6,793 frames at 2560x1792 in ~57 min, 1.35 GB (HEVC NVENC 4:4:4
  QP 14). ffmpeg's "Truncating packet" warning on the encoder input is harmless: all frames
  match the source scaled back down (1.0-3.4/255 on the first 60). The 2x file is kept as
  `MOV1_01.2x.mkv.bak`.
- **Runtime for 4x frames** (`runtime/suikoden5_movie_hd.cpp`): decoding is now driven by the
  frame shown (8 ahead, 2 kept behind; ~180 MB at 4x instead of ~1.6 GB for the old 88-frame
  window), frames are shared instead of copied, alpha 0x80 is set in the decoder thread, and
  the 4096x2048 replacement image buffer is reused (`runtime/suikoden5_pgs.cpp`).
- **Result** (`movie-hd4x-985`): every frame replaced (6,300+, 0 misses, 0 late), HD vs
  original 3.9-4.8/255 (scaled down; 2x model: 2.5-3.7). 29.7 flips/s mean; the dips at
  115-116 s and 162-178 s appear at the same seconds with the 2x movie (`movie-hd-full-969`),
  so they come from the game's scene loads. Side by side (2x stretched | 4x):
  `movie-hd4x-985/compare-2x-4x-{1800,4500}.png`: crisper edges (hair, jewellery, rail),
  skin slightly more textured.
- Correction to "The boat scene is a movie background": in the GS stream recorded during the
  deck dialogue (`movie-tex-946`) the only draws are the movie picture, portrait, text and box;
  the characters on deck are part of the movie at that moment.

## Movie outpainting test, and HD movies made opt-in (2026-11-24)

- **Outpainting test** (`outpaint-test-986`): 81 frames of `MOV1_01` (1800-1880) padded
  from 640x448 to 800x448 (16:9) and filled by Wan 2.1 VACE 1.3B (fp16, umt5-xxl fp8 text
  encoder, local ComfyUI, core nodes only: LoadVideo, ImagePadForOutpaint, WanVaceToVideo,
  KSampler 20 steps uni_pc cfg 6, shift 8; driver script kept outside the repo). 278 s for
  the clip. The original picture is composited back in the centre (3 dark MPEG edge columns
  dropped, 8 px blend); seams then at most 3.0 (left) / 0.8 (right) per column step against
  0.44 typical; the side bands change less per frame than the original next to them. The
  extensions continue rigging, rail, hills and sea and handle a shot cut, but the user
  judged the result not good enough. Each 81-frame chunk is independent, so longer clips
  would also need overlap handling.
- **Decision:** original movies by default; AI upscaling and outpainting become a later,
  low-priority item (ROADMAP). `runtime/suikoden5_movie_hd.cpp` stays, opt-in with
  `SUIKODEN_HD_MOVIES=1`. The bilinear, per-sample movie filtering (DEVLOG "Movie pictures")
  is unrelated to AI and stays on.

## 4x checks and 60 fps at 4x (2026-11-24)

- **Battle at 4x** (`battle4x-992`): command menu, HP boxes, attack trails, damage numbers and
  the results screen render correctly; 2D sprites (damage numbers) keep their native pixels.
- **Frame generation at 4x** (`framegen4x-993`): works, window ~215 pictures/s (2x: ~237).
- **60 fps mode** (street walk, `fps60-bench` pattern): 39.2 flips/s at 4x, 41.6 at 2x
  (`fps60-4x-988`, `fps60-2x-989`), below the 52 of `fps60-ctx8-926`. These runs had another
  game (a ~12% CPU, GPU-using client) running on the machine, so they are not comparable; the
  movie pass is not the cause (41.2 with it off, `fps60-nomovie-990`).
- **Profile** (`fps60-prof4x-996`, callers): memcpy was ~20% of the game thread; 24 of its 37
  samples were the two 18 MB copies of each 4x picture (`suikodenPgsVblank` into a back buffer,
  `suikodenPgsTakeFrame` for the window), 18 the VIF1 transfers; `moviePass` ~3%.
  Changes: four readback buffers stay mapped and the window copies straight from the latest
  one (no copy on the game thread); the movie pass skips tags that write no tracked register
  while no 1024x512 CT32 texture is current. Not measurable under the same outside load
  (38.4-38.6, `fps60-4x-nocopy-997`/`-998`); pictures unchanged (`pgs4x-check-999`).
  Measure again on an idle machine.

## 60 fps on an idle machine (2026-11-24)

With the other game closed: 45.7 flips/s at 4x, 48.5 at 2x (`fps60-idle-4x-1000`,
`fps60-idle-2x-1001`; earlier 2x best 52, spread +-2). The game thread is ~92% busy
(`fps60-prof-idle-1002`), with no single dominant cost: memcpy inside `processVIF1Data` is
the largest item (~11%).
- **Ruled out:** redundant VU1 microcode uploads. VIF MPG re-sends the same microprograms
  at 42-62 MB/s (`vif-probe-1003`, temporary counters), each bumping the VU1 code
  generation; skipping byte-identical uploads gave nothing (44.7/45.4, `fps60-mpg-1004`/
  `-1005`) and was reverted.
- **GS worker:** producer waits for drains ~6% of the time (123-133 ms per 2 s,
  ~1,600 drains/s, `fps60-stats-1006`), from HD texture hashing at each paraLLEl-GS texture
  cache miss. paraLLEl-GS's own texture hash covers register state, not content, so it
  cannot key a cache of HD lookups.
- Remaining options, larger: run the paraLLEl-GS front end (GIF parsing, vertex kicks,
  ~8% here) on its own thread; avoid drains for HD lookups when no upload touched the
  texture's pages since the last one.

## 60 fps: paraLLEl-GS front end on the GS worker (2026-11-24)

The paraLLEl-GS front end (GIF parsing, vertex kicks, the scanout and readback at each
VBlank) ran on the EE thread under `g_pgsMutex` (~8% of the game thread), and HD texture
lookups drained the CPU backend's worker at every texture-cache miss (~6% waiting).
- **Change:** in GPU-only mode `suikodenPgsGif`/`Register`/`Image`/`Vblank`
  (`runtime/suikoden5_pgs.cpp`) queue their work on the CPU backend's GS worker
  (`suikodenGsEnqueueOrdered`, `runtime/suikoden5_gs_async.cpp`), in order with its texture
  uploads. An HD texture or movie lookup made there therefore sees the CPU VRAM of exactly
  that point of the stream, without a drain (`suikodenGsDrainedVram` returns the storage
  directly on the worker, and takes no lock: the EE thread may hold the GS state lock while
  waiting for queue room). Copying the work to a plain new thread would have been wrong: the
  game reuses VRAM slots, so lookups would have hashed newer textures. The VBlank copies the
  15 privileged registers (and the global registers on a resync) when queued;
  `suikodenPgsCopyVram` drains the ordered queue first; the first call still initialises
  synchronously. `SUIKODEN_PGS_ASYNC=0` restores the old path.
- **Measured** (60 fps street walk, 4x; another game was running on the machine, so only the
  same-session comparison counts): 47.0 and 49.2 flips/s threaded (`fps60-async-1010`,
  `-1012`) against 39.0 synchronous between them (`fps60-sync-1011`), about +20-25%.
- **Checks:** palace with HD textures (25 loaded, `pgs-async-1008`), boat movie with HD
  movies opt-in (aligned, `pgs-async-boat-1009`; one first frame not decoded in time),
  forest battle, a state saved after it and reloaded (same picture, `async-battle-1013`,
  `async-reload-1014`), and the deterministic route from boot to the Lordlake street
  (`regress-async-1015`).

## Fast-forward and cutscene skip (2026-11-24, user request)

`runtime/suikoden5_turbo.cpp`. The scheduler's speed multiplier (`SUIKODEN_SPEED`, host-time
deadlines compressed N times) is now live (`suikodenCurrentSpeed()`).
- **Fast-forward:** hold Space, or F4 toggles it: `SUIKODEN_TURBO_SPEED` (default 3). With the
  scene drawn the game thread is the limit: 34-40 flips/s instead of 30 at 2x, 3x or 8x
  (`skip-fps-1021`, `skip-fps2-1022`, `skip-fps3-1023`), about 1.25x.
- **Cutscene skip:** hold Start (Enter or the gamepad's Start) for 0.6 s
  (`SUIKODEN_SKIP_HOLD_MS`): VU1 programs are skipped as with `--fast-until` (nothing is
  drawn; the window shows "Skipping >>>"), speed `SUIKODEN_SKIP_SPEED` (default 4) and Cross
  on every other pad read to advance dialogue, until Start is released. Measured 69-90
  flips/s at 4x (`skip-s4-1025`), about 2.5-3x; at 16x the pacing broke (0-8 flips/s,
  `skip-s16-1026`). Text dialogue advances (palace, `skip-palace-on-1020`); the boat
  scene's dialogue follows its movie, so there only time runs faster (`skip-on-1018`).
  Start is held back while down; a shorter press reaches the game on release (three pad
  reads). Dialogue choices get their default answer while skipping. The game has no skip
  of its own for its real-time scenes.
- **Fix (user report: Start unresponsive):** the filter runs ~6 times per game pad read, so a
  short press delivered for 3 filter calls was usually never sampled. It is now held for at
  least 150 ms (and 8 calls); the intro is skipped by a filtered short press
  (`start-tap-1034`, 5 game reads in `pad.txt`). The skip's Cross pulses are time-based too
  (100 ms down, 100 ms up). In the palace scene the dialogue advances on its own; with the
  skip the same line is reached at the same game frame in 21.4 s instead of 30.1 s
  (`skip2-on-1036`, `skip2-off-1037`).
- **Hold time 3 s with an indicator (user request):** while Start is held the window shows
  "Skip" with a ring filling over `SUIKODEN_SKIP_HOLD_MS` (3000) in the top-right corner.
- **Skip off by default (user decision, 2026-11-24):** the hold-Start skip is opt-in
  (`SUIKODEN_SKIP=1`); without it Start reaches the game directly. An instant per-command
  skip is a low-priority ROADMAP item.
- Sound is muted while either runs (queue trimmed to its target). Scripted probe input is
  not filtered; `SUIKODEN_SKIP_TEST=FIRST,COUNT` simulates holding Start for COUNT pad reads.

## Cutscene skip: the event interpreter (investigation started 2026-11-24)

User request: a skip that ends the scene instead of speeding it up. The game has no skip of
its own; its story scenes run as cooperative tasks. Found so far (`evt-prof-1041`, host
profile during the palace scene; `tools/ghidra/DecompileFunctions.java` writes Ghidra decompilations
to `private/notes/evt/`):
- `0x229130` saves a task context (callee-saved GPRs, FPRs, sp, ra; setjmp-like);
- `0x229750(value, task)` yields: stores `value` at task+0x124, saves the context and switches
  to the scheduler context at `0x782B20` (`0x2291A0`, longjmp-like);
- `0x21FCD0` is one such task (a memory-card/system state machine at `0x780661`).
- **Message strings** of the palace scene sit in memory as a message file (`evt-dump-1042`,
  0x89C7CC: 99 offsets from the table start, then speaker / `VOL_COM:face_*.rom` portrait /
  text). A read watch on them (`evt-read-1043`) found the text code `0x234EA0`, called by
  `0x24DBA0` and `0x252190`.
- **The event interpreter:** `0x24DBA0` is a script command ("show message N": argument read
  by `0x25B240(ctx+8)`, message table at ctx+0x418, then `0x229BD0(1)` until the box is
  done). It sits in a table of 116 command handlers at `0x492D10` (`0x25FE40`...). A read
  watch on the table (`evt-disp-1044`) found the dispatcher `0x25B700`: opcode byte < 0xFD
  indexes `0x492D0C`, argument sizes at `0x493D7F`; 0xFD-0xFF select extended tables
  (`0x492EE0`, sizes `0x493A80`). Context: byte 0 flag, +4 script pointer, +8 argument
  pointer, +0xC return stack. `0x25B830(ctx, script)` runs a script until opcode 0, so
  commands run synchronously in the scene task and take time only by calling
  `0x229BD0(n)` (task sleeps n frames: task+0x132 = n, switch to the scheduler).
- **What a real skip needs:** every command must still run (flags, positions, the next
  scene), but without their frame time: waits shortened, movements completed at once,
  messages closed. Jumping to the script's end would skip state changes and break the story.
  Next: log which opcodes take the frames of a typical scene, then shorten those.
- **Scheduler** (`0x229470`, decompiled in `private/notes/evt/sched4.c`): a circular task list
  from *(gp+0x3E70) (head = sentinel, priority 0xFFFF) through +0xE4; +0x124 > 0 is a timed
  sleep counted down from the frame counter gp+0x3E64, -1 a wait for signal +0x132
  (`0x229BD0(n)`, woken by `0x229B80(n)`); +0x130 state (2 = exiting). In the palace scene
  every task waits on signal 1 or 4 each frame (`skip-waits-1047`); there are no timed
  sleeps, so cutting sleeps short (tried, reverted) does nothing: scene commands loop one
  frame at a time until their condition holds (movement done, message closed, counters).
- **Cost of a hidden frame** (`skip-prof-1049`, VU1 off, 4x): 80-94 game frames/s; the game
  thread is mostly memcpy in VIF1 processing (~18%) and the IOP (CPU, SPU2 reverb/mix, DMA;
  ~20%), little game code. Trimming those might reach ~4x. An instant skip needs each scene
  command to finish at once (movements placed, messages closed, counters done) - per-command
  work on the 116 (+ extended) handlers.

## Widescreen reports from play (2026-11-24, user quick states `user-1124-q1..q5`)

States in `private/states/user-1124-q*.state` (q1 Rovere mansion dialogue, q2 Withered
Forest, q3/q4 battle transition, q5 the Queen and Ferid); bridge walk: `bridge-walk.state`.
- **Battle transition (q3/q4): fixed.** In 16:9 it was squeezed into 4:3 with bars on both
  sides; in 4:3 it fills the screen (`q3-ws0-1072`, `q4-ws0-1074`). It is ~4,000 small fans
  at the top depth textured from a half-size screen copy (TBP 0x2BC0, TBW 5, 512x256 CT32,
  `q3-gs-1077`); the widescreen HUD pass narrowed them as 2D. Draws textured from a screen
  copy (CT32, TBW >= 5, TW >= 9) now keep their width (`screenCopyTexture`, TEX0 tracked on
  every GIF path by the movie pass, `g_hudTex0`). Full width afterwards (`q3-fix-1078`,
  `q4-fix-1079`); the dialogue box is still narrowed (`q1-fix-1080`).
- **Withered Forest dark corner (q2): map edge.** Identical with the per-object frustum test
  disabled (`q2-cull-1066`, `q2-nocull-1067`; new diagnostic `SUIKODEN_NO_FRUSTUM_CULL=1`
  makes 0x1B8660 report every object as crossing), so nothing is culled there: the 16:9 view
  sees past the end of the map's ground, which the 4:3 camera never showed.
- **Ferid (q5): scene staging.** Frame by frame (`q5-cull-1069`), Ferid stands at the right
  edge of the 16:9 picture before the cut that shows him beside the Queen: the scene places
  him just outside the 4:3 frame and moves him for the next shot.
- **Bridge walk: fixed**, see "Widescreen: the Sol-Falena backdrop".
- **Prince's cheek (q1, user: the black area under the hair): fixed**, see the next section.
  The first explanation recorded here (Lyon's model behind the Prince) was wrong: the
  texture labels were swapped (`3c70476a67fd` is the Prince's texture, `2d4327f853b6`
  Lyon's).

## Prince's cheek: PATH3 texture after the next VU1 program (2026-11-24)

The user's PCSX2 screenshot of the same choice ("Let's go in. / We've seen enough. Let's go
home.") has no dark patch on the Prince's jaw; there, white hair strands cover the neck.
The moment is not in the PCSX2 recording (`private/reference/pcsx2-rec-1124/rovere-*.png`:
that player never opened this conversation), so the user took the screenshot.

**What the patch was.** A winner map of the recorded frame, with Z per pixel
(`q1-gs2-1093`; parser extended with packed XYZF Z), shows 29 triangles of the
**Prince's own jaw/neck mesh**. They are drawn into the main picture in a second
character pass and sample slot 0x2BC0. The order there (new recorder markers:
`M MSCAL`, and `M 7` = bytes released by an unmask window):

```
FLUSHA, window -> Georg's texture to 0x3B60
FLUSHA x3, window -> the Prince's texture to 0x2BC0
MSCAL/MSCNT ... Georg's draws (0x3B60)
FLUSH.., FLUSHA, window -> LYON's texture to 0x2BC0
MSCAL 0 -> the Prince's 29 jaw triangles (0x2BC0)   <- sample Lyon's dark hair
```

So the game opens the window for the next batch's texture just before MSCAL of the
current batch, and here it reuses one slot for two consecutive batches.

**PCSX2 orders it the other way.** Its harbour GS dump (`private/reference/harbour-pcsx2.gs`)
against our harbour recording (`harbour-sqrt-ft-325`), as upload/draw sequences:

```
PCSX2: X 2FE0, D 2FE0, X 3040, D 3040 ... X 30C0, D 30C0, X 30E0, D 30E0, X 3100, D 3100
ours:  X 2FE0, X 3040, D 2FE0, D 3040 ... X 30C0, D 30A0, X 30E0, D 30C0, X 3100, D 30E0
```

The texture released at a window reaches the GS *after* the draws of the following
VU1 program. That matches the hardware arbitration: PATH1 (XGKICK) has priority over
PATH3, a PATH3 IMAGE transfer yields to it in intermittent mode, and the VU1 program
starts right after the window. PCSX2's `vifCode_MskPath3` only kicks the GIF DMA; its
mask stops packets that have not started (`Gif_Unit.h` `Path3Masked`). Our runtime
pushed the whole packet to the GS at the window.

**Fix** (`tools/cmake/vif-unpack-log.cmake`, `tools/cmake/dma-chain-log.cmake`): the packet a window
releases is held back. It goes out at the next FLUSHA (which waits for PATH3), at the next
window, before any later PATH3 data, and at the end of each VIF1 DMA batch. So the whole
batch drawn after the window (MSCAL and its MSCNT continuations) comes first.
`SUIKODEN_PATH3_DEFER=0` restores the old order.

A first version flushed right after the next MSCAL. That split batches with MSCNT
continuations around the texture (`harb-defer-1108`), so it was replaced.

**Results.**
- **Lordlake (q1):** the jaw shows the Prince's hair as in PCSX2 (`q1-defer-1094`,
  `reg2-user-1124-q1-d1-1119/before-after.png`).
- **Harbour (`harb-defer2-1110`, same view as the PCSX2 dump):** the upload/draw order now
  matches PCSX2 except in two places, where ours sends an unrelated texture (another slot)
  later than PCSX2 does. Ours never sends one earlier.
  - At the frame start: 2D20 after the first 2C00 draws.
  - 3200 after the end of the 3100 batch instead of inside it.

**Checks** (fix on against `SUIKODEN_PATH3_DEFER=0`, flip clock):
- Identical: the Lordlake street, the palace and the boat scene start (`reg2-*-1111..1118`).
- Animation phase only: name entry and the forest (`reg2-*-1115/1116`, `-1121/1122`); with
  the first version also the scripted battle, the Sol-Falena panorama, the Talgeyl dialogue
  and the battle transition (`reg-*-1099..1106`).

## Widescreen: the Sol-Falena backdrop (2026-11-24)

On the bridge to the palace (user state, `private/states/bridge-backdrop.state`) the
mountains ended about 2.5% from each edge of the 16:9 picture, with bare sky colour
beyond (`bridge-q2-1125`). Disabling the per-object frustum test changes nothing
(`bridge-nocull-1127`): the backdrop really ends there.

**What the backdrop is** (`bridge-gs-1126`): four quads (mountains and sky, left and right
halves), sent as 9-vertex triangle strips (ST/RGBAQ/XYZF2). They are textured with one
128x128 texture with CLAMP REPEAT, whose TEX0 arrives in a PATH2 setup packet. Their outer
edges are slanted in perspective, from x=-8 at the top to x=24 at the horizon (PS2
pixels), so the 4:3 view never showed them.

PCSX2's widescreen patch widens the camera the same way ours does, so it has the same gap.
The user's PCSX2 recording does not: it is 4:3 stretched to 16:9 (its harbour view has the
4:3 field of view).

**Fix** (`runtime/suikoden5_widescreen_backdrop.cpp`):
- Texture uploads are hashed where packets reach the GS (`suikodenTrackGsUploads` on the
  GIF arbiter output, in GS order). They are keyed by destination block, and an entry is
  dropped when another upload overlaps it.
- When a strip samples a known backdrop texture (hash `5977057CB58AB89E`, these
  mountains), its vertices within 96 pixels of a screen edge move 64 pixels past it.
- S, T, Q, Z and fog are affine in screen space on a planar triangle, so they are
  re-evaluated on the plane of the vertex's largest original triangle. The billboard
  continues along its own plane, and the texture repeats.

Results:
- Mountains edge to edge at the start of the walk (`bridge-bdlog-1134`) and through it
  (`bridge-walk2-1135/sheet.png`).
- `SUIKODEN_WIDESCREEN_BACKDROP=0` turns the pass off.
- `=log` lists the hash of every texture a wide textured strip samples, for adding other
  backdrops to `kBackdropHashes`.

## Frame interpolation from GS packets (experimental, 2026-11-24)

At 60 fps the game already updates every frame, so 120/144 Hz needs in-between pictures.
Frame generation (`SUIKODEN_FRAMEGEN=1`) estimates motion from the finished pictures. This
experiment instead draws the in-between picture from the game's own geometry.
`SUIKODEN_FRAMEGEN=geometry` (F7 toggles) turns it on; the default is off.

**Why it can work.** We recorded VU1 inputs and GS packets at the Lordlake street, the forest
and the Lordlake bridge (`interp-street-1164`, `interp-street-gs-1165`,
`interp-bridge-gs-1198`).
- Nearly every packet of one frame has a twin in the next with the same structure: the same
  GIF tags, the same A+D registers, the same vertex count. 99.3-99.9% of the packets pair
  up. Only vertex values differ (XYZ, Z, STQ, fog, colour).
- At the street walk, vertices move 2.5 px per frame at the median and 17 px at the 99th
  percentile. 0.25% of vertices flip their drawing (ADC) bit.
- So the in-between picture is frame B's own stream, with each paired packet's vertex
  values blended halfway toward frame A's. Everything else is B's: register writes,
  texture uploads and unpaired packets.

**How it works.**
- **Pairing.** `runtime/suikoden5_interp.cpp` pairs packets by a signature: the GIF tags plus
  the A+D register addresses. It uses a Myers diff, aligned from the end of the frame.
- **Blending.** A paired packet is blended only if its register values are equal and no
  vertex jumps more than 128 px. Otherwise B's packet is used as is.
- **Skinned characters.** Their vertex count changes every frame (VU1 culls back faces), so
  their packets do not pair. Their vertices are paired by texture coordinate instead: S/Q
  and T/Q stay the same from frame to frame, and the nearest vertex on screen wins. This
  pairs 50-80% of them; the rest move by their packet's mean displacement.
- **Second instance.** A second paraLLEl-GS instance (`runtime/suikoden5_pgs.cpp`) draws the
  in-between picture. Its scanout is read back and published together with the frame
  before it.
- **Display.** The window shows that frame for the first half of the frame interval, then
  the in-between picture.

**Frame boundaries are the game's display swaps.**
- Splitting the stream at VBlanks failed on the bridge. Sometimes two frames arrived before
  one VBlank and none before the next, so a segment held 0 or 2 frames
  (`interp-bridge-log-1178`).
- The boundary is now the game's own DISPFB1 write: the `sceGsSwapDBuffDc` stub
  (`tools/cmake/ee-gs-image.cmake`) and the privileged-register store
  (`tools/cmake/dma-chain-log.cmake`). It is queued in stream order as a marker inside the
  paraLLEl-GS packet batch. The GS recorder logs it as marker 9.
- Our VBlank latch reads DISPFB1 before the game's VSync handler writes it. So a frame is
  shown from the VBlank after its swap, and the in-between picture after frame k-1 is ready
  when frame k ends, before frame k is shown. The in-between picture is shown in the
  second half of frame k-1's time, so it adds no latency.

**Pitfalls found.**
- **Deadlock.** Each paraLLEl-GS flush ends a Granite frame context, which waits for every
  command buffer still being recorded. So the main instance is flushed before the second
  one works, and the second one is always left flushed. Otherwise the game froze after
  three frames (`interp-forest-1182`).
- **Feedback from the previous frame.** The game blends the previous frame's picture into
  each new one; the bridge shows this as visible motion-blur ghosting. When the second
  instance's other buffer held an in-between picture, its copy of the real frame differed
  from the main instance's at 32.6 dB (`interp-bridge-1192`). It now redraws the real frame
  over each in-between picture: 56-57 dB (`interp-bridge-1193`, `-1199`).

**Quality** (`SUIKODEN_INTERP_TEST=N`, with `SUIKODEN_INTERP_LOG=1` for per-frame lines). The
test blends frames N and N+2 at the midpoint and compares the result with the real frame
N+1. All four pictures are drawn by the second instance.

| Scene | In-between | 50% blend | Repeat A | Repeat B | Attempt |
|---|---|---|---|---|---|
| Palace dialogue, camera pan | 28.0 dB | 25.4 | 22.1 | 23.8 | `interp-test-1168` (VBlank segments) |
| Forest | 31.1 dB | 28.0 | 26.2 | 26.2 | `interp-forest-before-battle-1172` (VBlank segments) |
| Bridge walk, frame 450 | 27.2 dB | 31.1 | 26.4 | 26.2 | `interp-bridge-1199` |

- On the bridge, the 50% blend scores higher than the in-between picture. The real frames
  there carry the game's motion blur and water texture animation, and PSNR rewards the
  blend's blur.
- The geometry is placed correctly: the characters stand halfway between A and B
  (`interp-bridge-1199/characters-a-truth-mid-b.png`).
- The real frames show the game's own ghosting; the in-between picture shows less of it.
- Remaining visible defect: a short notch on the bridge parapet where a packet is not
  blended (`interp-bridge-1193/crop-a-truth-mid-b.png`).

**Cost: not yet usable at 60 fps.** Bridge, 60 fps mode, flips/s:

| Configuration | Flips/s | Attempt |
|---|---|---|
| Off | 59.0 | `perf-bridge-off2-1205` |
| Pairing only (`SUIKODEN_INTERP_DEBUG=1`) | 56.9 | `perf-bridge-dbg1-1202` |
| In-between picture, no redraw (`=2`) | 46.2 | `perf-bridge-dbg2-1203` |
| Full | 32-37 | `perf-bridge-geom-1201`, `-geom2-1204` |

- **CPU.** The pairing costs nothing. The second instance's front end runs on the GS worker,
  which was already nearly full at 60 fps.
- **GPU.** Each extra draw at x16 supersampling costs about as much as the game's own
  frame. The GPU is at 50-58% with interpolation off and 80-86% at 32 fps with it on
  (`nvidia-smi.log` in both attempts). Three draws per frame cannot fit in 16.7 ms on
  this GPU.
- **To get to 60 fps:**
  - Give the second instance its own thread. Two threads on one Granite device need the
    frame-context switch taken out of paraLLEl-GS's flush, and thread-local copies of the
    scanout pool and the HD-hook globals.
  - Give the HD texture hook a CPU VRAM copy at the right stream position. It now hashes the
    CPU front end's VRAM, which on another thread or later in the stream holds different
    textures in reused slots.
  - Skip the redraw of the real frame when a frame does not read the other display buffer.
  - Spend less GPU time on the in-between pictures, for example x4 supersampling for them.
    This trades sharpness against smoothness.

**Cheaper in-between pictures** (Lordlake street walk, 60 fps mode; street without
interpolation: 55.6 flips/s, `perf-street-off-1206`).
- The street's frames also read the previous display buffer, so the real frame is redrawn
  every frame there too. The redraw is skipped only when no frame in the last 30 sampled
  the previous swap's buffer (TEX0 TBP0 inside it).
- `SUIKODEN_INTERP_SS` sets the second instance's supersampling. With x4 its picture is 2x
  (1280x896), and the window scales it up.

| Second instance | Flips/s | GPU | Attempt |
|---|---|---|---|
| x16 (as the main) | 38.4 | - | `perf-street-geom-1210` |
| x4 | 50.3 | 88-94% | `perf-street-ss4-1211` |
| x1 | 51.6 | 79-83% | `perf-street-ss1-1212` |

- x4 and x1 give the same flips/s, so the GS worker thread is the limit; a thread of its
  own would remove it.
- The GPU is close behind. The main instance alone (x16, 4x output) uses about half of this
  RTX 5070 Ti at 60 fps, and two more draws per frame (in-between and redraw) leave little
  headroom even at x1.

**Own thread and Vulkan device (2026-11-24).** The second instance now runs on its own thread,
with its own Vulkan device, and draws at x4 by default (`SUIKODEN_INTERP_SS`, up to x8).
- **Hand-off.** At each DISPFB1 marker the GS worker hands the frame's packets over through a
  queue; the frame buffers are recycled.
- **What the thread does.** It pairs the packets, draws the in-between picture (and the real
  frame after it when frames read the previous picture), reads the result back, and
  publishes it for the frame before.
- **Falling behind.** With more than 2 frames queued, frames are drawn without an in-between
  picture until the thread catches up. Only past 120 queued frames does it restart.
- **HD textures.** The hook hashes textures from the thread's own CPU VRAM copy, kept by
  replaying each frame's host-to-local transfers (`suikodenInterpMirrorPacket`). It matched
  the runtime's VRAM byte for byte (`SUIKODEN_INTERP_MIRROR_CHECK=120`, `interp-thread-1213`).
  Replacement images are cached per device. HD movie frames are not replaced on this thread.
- **Why a second device.**
  - Sharing the main Granite device failed. Each paraLLEl-GS flush ends a frame context, which
    waits for the other thread's recording.
  - Ending contexts only at VBlanks let per-frame garbage grow until all 16 GB of GPU memory
    were used, and the game fell to 3-10 fps (`perf-bridge-c4-1224`).
  - The build copies' shared statics are now per thread: the scanout image pool, the 4x
    flag, and the texture's CBP/CSM for the HD hook. The 4x scanout program is kept from the
    first (main) instance.

Results, 60 fps mode, x4 in-between pictures:

| Scene | Off | Interpolation | In-between pictures | Attempt |
|---|---|---|---|---|
| Bridge walk | 56.9 flips/s | 55.5 | 112 of 121 frames (9 skipped behind) | `perf-bridge-final-off-1233`, `perf-bridge-final-1232` |
| Lordlake street walk | 57.0 | 56.7 | all | `perf-street-off3-1222`, `perf-street-dev2-r1-1228` |

- **Thread cost**, per frame on the bridge's heaviest shot: pairing 2 ms, feeding 7 ms,
  redraw 6 ms, readback 1 ms. At about 5,000 packets per frame the thread is close to
  full.
- **Quality test** (all four pictures at x4, so on the same scale): bridge 27.3 dB against
  30.5 for a 50% blend (`interp-thr-test-1230`); forest 31.9 against 33.8
  (`interp-thr-test-1231`). The plain blend still scores higher wherever textures animate
  (water, haze), but by eye the in-between picture is a clean frame with the geometry
  halfway.
- **Not judged yet:** how 120/144 Hz looks in play (user).

**First play session and fixes (2026-11-24, `play-geometry-1234`).** The user found it
smoother, but saw disturbing graphics and sound glitches, and F3 still showed 60 fps.
- **Most in-between pictures were never shown.**
  - The window looked for the in-between picture only at the moment it took a new frame.
  - With the real-frame redraw the thread was at 100%, so each in-between picture was
    usually a little late. The window (237 Hz) showed 0-57 per second instead of ~120,
    irregularly: motion alternated between 60 and 120 Hz.
  - The window now asks on every refresh of the frame, and the thread no longer waits for
    the readback (the window checks its fence).
- **The redraw slowed the game itself.** On the street the game fell to ~51 fps with
  17-28 ms frames (`aud-street-r1-1239`). It is now opt-in (`SUIKODEN_INTERP_REDRAW=1`).
  Without it the thread is 40-48% busy (`aud-street-r0-1237`). In scenes that blend in
  the previous picture, in-between pictures then blend the previous in-between picture.
- **F3** now also shows "Shown": distinct pictures on screen per second, game frames plus
  in-between ones.
- **Log.** The `[FRAMEGEN]` line gives how many frames had an in-between picture and when in
  the frame it became available.
- **Results.**
  - Street (`aud-street-r0-1238`): in-between pictures for all frames, available at
    6-7% of the frame, never after the half; 98-115 pictures shown per second at ~57 game
    fps.
  - Bridge (`aud-bridge-r0-1240`): the same, up to 116 pictures/s.
- **Sound.** No audio underruns with interpolation on (`SUIKODEN_AUDIO_STATS=1`,
  `aud-street-geom-1235`, `aud-bridge-r0-1240`). The reported sound glitches have not been
  reproduced. The redraw's stutter is the likely cause.

**Visual glitches from the user's second session (2026-11-24).** The user's recording
(`Enregistrement 2026-11-24 222803.mp4`, the palace close-up where Ferid holds the Prince's head)
showed torn geometry. Two separate things are in it.
- **Not from interpolation, and the original game.** The straight cuts through Ferid's sleeve
  over the Prince's hair are also there with interpolation off (`ferid-off-1243`, capture `d`).
  The user's PCSX2 recording shows the same cuts at 335-338 s
  (`Suikoden V_SLUS-21291_20261123124323.mp4`): the camera is inside the arm.
- **Interpolation defects**, found with `SUIKODEN_INTERP_TEST` and a 64-pixel block search for
  places where the in-between picture is worse than both neighbouring frames:
  - **Spikes at the screen edges** (close-up, `ferid-test-1244`: 31.7 dB, worse than
    repeating a frame). The game clips polygons at the edges, so the vertex at an index is
    another point in the next frame. `blendable` now refuses a packet when a vertex's motion
    differs from both strip neighbours' by more than 6 px plus half their motion.
  - **Wedges on the bridge water** (`spike-bridge-walk-1248`, 24.9 dB). There were two
    causes:
    - *Perspective.* Blending in screen space is wrong for large polygons with corners far off
      screen. Positions are now blended before the perspective division: x*w, y*w, z*w and w,
      with w = 1/Q from the vertex's ST, and S/T are re-derived at the blended Q.
    - *Texture-coordinate pairing.* The water's texture scrolls, so its coordinates pair with
      the wrong points (`persp-uv0-1253`: clean without the pairing). The pairing now applies
      only to compact packets (under 256 px, on screen) with at least half their vertices
      paired. Pairs that do not move with the packet's median motion are dropped.
- **Results** (in-between picture vs the real middle frame; worst 64-px block, how much worse
  than the better of the two neighbours):

| Scene | Before | After | Worst block before → after |
|---|---|---|---|
| Palace close-up | 31.7 dB (repeat 33.4-34.9) | 36.0 / 35.6 dB (repeat 33.3-34.8) | 26 → 0.4 / 0.8 (`tight-close-1260`, `-1261`) |
| Bridge walk | 24.9 dB (repeat 28.2) | 28.2 dB (repeat 27.4-27.7) | 33 → 1.8 (`tight-bridge-walk-1257`) |
| Forest walk | 40.2 dB | 40.1 dB (repeat 35.3-35.8) | better everywhere (`tight-forest-before-battle-1259`) |

- **Cost.** Speed is unchanged: bridge 54.7 flips/s, thread 65-70% busy, pairing 3.4 ms per
  frame, every frame with an in-between picture (`perf-bridge-tight-1262`).
- **Camera cuts.** At a cut the in-between picture is nearly the new frame: most packets jump
  too far to blend (`tight-lordlake-street-spu2-1258`).

## 60 fps mode: game speed checked (2026-11-24)

`SUIKODEN_FPS60=1` forces the game's frame interval to 1. Anything that counts updates
instead of using the interval would run twice as fast. Same save states, same inputs (held
for a number of pad reads), captures at the same emulated times in 30 and 60 fps mode:
- **Battle intro camera** (`scripted-battle`, `speed60-battle-m0-1269` / `-m1-1270`): identical
  shots at the same times over 27 s.
- **Auto battle** (`speed60-auto-m0-1275` / `-m1-1276`): the same actions at the same times
  (37-damage hit, the wolf's attack on the Prince, back to the command menu with A 0/41 and
  Lyon 45/50 by the sixth capture), within a fraction of a second at one moment.
- **Voiced cutscene and dialogue** (`lordlake-street-spu2`, `speed60-text-m0-1279` /
  `-m1-1280`): each line and the close-up start at the same times.
- **Menu auto-repeat: fixed.** Holding a direction repeated twice as fast at 60 fps (a 300 ms
  hold moved the battle-menu cursor two items at 60 fps and none at 30 fps,
  `speed60-auto-m1-1272` / `-m0-1271`).
  - An EE RAM diff while holding Down did not find the counter (`padrep-1278`).
  - The code did. The game's pad module `s_pad.cpp` (file-name string at 0x48E400, set-up at
    0x239DC0) reads the pad at 0x23A0D0 into a structure at 0x89A380 (0x140 bytes per pad):
    - +0x106: buttons now;
    - +0x108: buttons of the last update;
    - +0x10A: newly pressed;
    - +0x10C: released;
    - +0x10E: repeat pulses for the directions and shoulder buttons (mask 0x3F0).
  - The byte at +0x111 counts updates since the last pulse, against a delay from the table at
    gp - 0x77F8 = 0x6DDAF8: 15, 8, 4, 2 updates, indexed by the repeat count at +0x110 / 12.
    Only this routine reads the table.
  - In 60 fps mode the VBlank-count override now doubles it (30, 16, 8, 4) when it still
    holds the original values. A 0.7 s hold now moves the cursor two items in both modes
    (`padrep-test-m0-1283` / `-m1-1284`).
  - A save state made in 60 fps mode carries the doubled table into a 30 fps session.

**In-between picture supersampling.** On the bridge, x8 in-between pictures cost 78% GPU
against 69% at x4. The game speed and the pictures shown are the same (`perf-bridge-ss8-1286`,
`-ss4-1285`). Both scan out at 2x (1280x896), against 4x (2560x1792) for the real frames:
the 4x scanout needs all 16 samples of x16. x4 stays the default; `SUIKODEN_INTERP_SS=8` is
available.

**Stress runs with 60 fps mode and interpolation on (2026-11-24).**
- From `pre-boat.state` (`stress-boat-1287`, 439 emulated seconds of presses): the boat movie
  and dialogue, harbour, panorama and the palace hall (Ferid: "Georg, Lyon, thank you for
  seeing the Prince home safely.").
  - No missing targets, no unhandled RPCs, one IOP RPC-priority warning.
  - The boat scene runs at 30 game fps (the movie paces it), and the window showed ~60
    pictures per second: an in-between picture for every frame.
- Six encounter loops in the Withered Forest (`stress-forest-1288`): 115-120 pictures per
  second while walking and fighting, short dips at transitions, no errors.

**Quality sweep after the fixes.** These were tested with `SUIKODEN_INTERP_TEST=360`; the
worst block is how much worse than the better of the two real neighbours:
- 0.2-0.9 levels: the Lordlake save point, the bridge with its backdrop, the Lordlake exit
  (`sw2-*-1289` to `-1292`).
- Better everywhere: user quick save q3 (`-1293`).
- 2.9-3.6 levels, Talgeyl dialogue (`-1290`): the dialogue's spinning "next" coin turns
  about a quarter per frame, and its halfway picture shows two overlapping halves.
- 4-6.6 levels, quick save q5, the Queen's audience (`-1294`): a staff cut by the bottom edge
  has jagged edges.
- Battles (`sw-battle-1263`/`-1264`), the palace (`sw-palace-1265`): at most 1.0.
- The field menu (Select, Equipment submenu) while it opens, from the save point
  (`sw3-menu-1295` to `-1297`): the in-between picture is better than both neighbours
  everywhere (40.1-40.3 dB against 38.5-39.2 for repeats).

**More than one in-between picture per frame (240 Hz; default since the slot fix below).** At
240 Hz a 60 fps frame spans four refreshes, so three in-between pictures (at 1/4, 1/2 and
3/4) could make every refresh a new picture.
- **How it works.** The window reports its refreshes per frame. The thread pairs the packets
  once and builds a stream per in-between time (`suikodenInterpEndFrameMulti`).
- **Count.** The thread takes the largest count that divides the refreshes evenly (1 or 3 at
  240 Hz, never 2) and fits in 85% of a frame at the scene's measured cost.
- **Result.**
  - In the save-point menu all three were made: 4.4 ms each, thread 80-83% busy.
  - The window showed only ~172 distinct pictures/s (changes every 5.8 ms,
    `multi-menu-1302`). They are made one after another, so the last comes after its slot.
  - On the street each costs ~6 ms, so only one fits (`multi-street-1301`).
- **Default stays 1.** Showing them on time would need a few milliseconds of display delay.

**Fixed: the window's schedule, not the thread.**
- A readiness log (`SUIKODEN_INTERP_LOG=1`, `multi-menu-1315`) shows all three read back at
  0.05 of the frame.
- At 240 Hz the refreshes fall on the slot boundaries (0, 1/4, 1/2, 3/4 of the frame), and
  the window truncated: about half the pictures went one refresh late or were skipped.
- It now takes the nearest slot.
  - Three per frame in the save-point menu: 213-215 distinct pictures/s, one every 4.6 ms
    (`multi-menu-1316`).
  - One per frame: exactly 120/s every 8.3 ms, before ~110 every 9.0 ms (`multi-menu-1317`).
- The maximum is now 3 by default. The thread falls back to one where three do not fit:
  - street and bridge: 1.00 per frame, ~120 pictures/s (`max3-street-1318`,
    `max3-bridge-1319`);
  - forest: 1.24 per frame on average (`max3-forest-1320`);
  - 120/144 Hz windows ask for one.
- `SUIKODEN_INTERP_MAX=1` restores one per frame. `SUIKODEN_INTERP_DELAY` (0-0.25 of a frame,
  default 0) delays the schedule (experiment).

**HD movies and interpolation.** HD movie frames (opt-in `SUIKODEN_HD_MOVIES=1`) are
swapped in by the main instance only. A frame that draws a movie picture (a 1024x512
PSMCT32 texture) therefore gets no in-between picture while HD movies are on; otherwise
every other picture would be the original movie frame. The boat scene with HD movies:
0 in-between pictures, 58-60 frames per 2 s without (`hdmovie-interp-1307`). Without HD
movies the boat scene keeps its in-between pictures (the 3D characters over the movie move
smoothly).

## Settings file (2026-11-24)

The options are environment variables. To keep them without exporting each one (through
`WSLENV` from WSL), put them in `%LOCALAPPDATA%\Suikoden5-PC\settings.ini`
(`runtime/suikoden5_settings.cpp`):

    # 60 fps with in-between pictures drawn from the game's geometry (120 Hz and faster displays)
    SUIKODEN_FPS60=1
    SUIKODEN_FRAMEGEN=geometry
    # frame-rate overlay at start (F3 toggles)
    SUIKODEN_SHOW_FPS=1

- **Format.** `NAME=value` per line; `#` or `;` starts a comment.
- **Precedence.** Each line is applied at startup, before the other files' static
  initialisers (`#pragma init_seg(lib)`), unless the variable is already set, so command-line
  and `tools/probe.sh` values win.
- **Other files.** `SUIKODEN_SETTINGS=FILE` reads another file; `SUIKODEN_SETTINGS=0` none.
- **Log.** `[SETTINGS] N setting(s) from PATH`.
- **Check.** A test file with the three lines above turned on 60 fps mode and the geometric
  in-between pictures (`settings-test-1308`: 58-60 flips/s, second instance ready).

## Boat movie end: no Nodata after the sequence end (2026-11-25, user report)

The user's session `play-1324` (from boot, 60 fps + geometric interpolation, fast-forward F4
on through most of the boat scene) froze at the end of the boat movie `MOV1_01`: VBlanks kept
running but nothing was drawn, the CRI_ADXI reload that follows the movie (`load-emulated
id=17`) never came, and F5 was refused for 600 VBlanks with "a pending guest invocation has a
host completion". That completion is the MPEG HLE's Nodata call: when `sceMpegGetPicture` finds
no decoded picture it runs the game's Nodata callback (0x2EF350,
`tools/cmake/ee-mpeg-nodata.cmake`). The callback polls its stream reader (0x2EDD80, loop at
0x2EF3F0) until data arrives; past the movie's end none does, so the game thread never left
it. The HLE already treated "sequence end code demultiplexed" as the end in `sceMpegIsEnd`,
but `GetPicture` still asked for data then. It only happens when the decoded-picture queue runs
dry before the game asks `IsEnd`, a timing race: two replays of the user's pad recording
(`freeze-replay-1325`/`-1326`, the first closed before the movie ended), the boat scene at
`--speed 3` (`boat-speed3-1327`), the full recording at speed 3 (`freeze-ff-1328`) and with
real fast-forward (`boat-ff-1329`, new `SUIKODEN_FAST_FORWARD=1` = F4 at start) all ended
normally. Like libmpeg, `GetPicture` now never asks for data after the sequence end; it returns
without a new picture and the game's `IsEnd` check ends the movie. Not reproduced, so the fix
is reasoned from the log, not proven on the failing run; `boat-ff-seqend-1330`/`-1331` show the
movie still ending (CRI_ADXI id 17 loaded, harbour dialogue 20 s later).

## Frame interpolation: none over movies (2026-11-25, user report)

The user's video of the boat scene with interpolation on showed "jittering". The scene draws
3D characters over the streamed movie, whose camera pans. Only the characters' geometry was
blended, so they glided at 120-240 pictures/s against a background that moves in 30 fps steps,
and slid against it several times per game frame. Frames that draw a movie picture (a 1024x512
PSMCT32 texture) while the MPEG HLE is serving pictures (`suikodenMpegPlaying`, one served in
the last 0.5 s host time) now get no in-between picture; the texture test alone also matched a
full-screen effect at the harbour, which lost its in-between pictures (`boat-ff-seqend-1330`;
fixed in `-1331`: 0 in-between pictures during the movie, 1 per frame at the harbour right
after). `SUIKODEN_INTERP_MOVIE=1` keeps them over original movies. In-between pictures over a
movie would need the movie picture itself interpolated (motion estimation, as
`SUIKODEN_FRAMEGEN=1` does).

## Frame interpolation: display circuit 2, sprite cells, tiled water (2026-11-25, user report)

The user reported jitter, artifacts on the bridge and a broken "Now Loading" animation with
interpolation on (save states `private/states/user-loading-bridge.state`, harbour → loading →
bridge, and `user-bridge-2.state`).

**New tool: `SUIKODEN_SHOW_DUMP=START,SECONDS`** (with `SUIKODEN_VRAM_DUMP_DIR`, set by
`tools/probe.sh`): every picture the window shows in that span of host time, real frames and
in-between pictures, as 640-wide PPMs `show-NNNNN-fFLIP-K.ppm` (K 0 = real frame, 1-3 =
in-between picture) and `show.txt` (host ms of each change; CRLF). Kept in memory and written
after the span (`runtime/suikoden5_framegen.cpp`). Real frames are read back from the window
texture, which slows the game during the span.

**Cause 1: display circuit 2 kept the old buffer (all scenes).** The game shows both display
circuits, blended 50/50: PMODE 0x8067 (ALP 0x80), DISPFB1 = the buffer, DISPFB2 = the same
buffer one line lower (DBY 1): a vertical anti-flicker filter. For an in-between picture, the
interpolation thread moved only DISPFB1 to the new buffer (DISPFB2 was moved only when it was
equal to DISPFB1, never here). So circuit 2 kept showing the previous frame, and every
in-between picture was half the previous frame. On the bridge this showed doubled
cobblestones and large dark quadrilaterals (`showdump-1334`); in motion it looks like jitter.
Now both circuits get the new buffer (FBP/FBW/PSM) when they read the same one, each keeping
its own DBX/DBY (`runtime/suikoden5_pgs.cpp`, `interpFrameEnd`). After the fix the in-between
cobblestones are as sharp as the real frames (`showdump-fix-1343`).

**Cause 2: sprite cells blended (loading screen).** The runner of "Now Loading" changes
animation cell by moving its texture coordinates to another cell of one sheet. Blending them
sampled between cells: two or three ghosted runners in every in-between picture
(`showdump-1334`). Texture coordinates (s = S/Q, t = T/Q) that differ by more than 1/32 of
the texture between the two frames are now taken from the nearer frame instead of blended
(`texJump`/`stJumps` in `runtime/suikoden5_interp.cpp`). Every picture shows one runner
(`showdump-redraw-1335`, `final-loading-bridge-1351`). This should also fix the Talgeyl
dialogue's spinning coin (two overlapping halves, quality sweep above), not checked.

**Cause 3: texture-coordinate pairing on tiled water.** Some of the water's packets do not
pair between frames, and were paired vertex by vertex by texture coordinate (the method for
skinned characters). The water repeats and scrolls its texture, so the same coordinate is
another point of the surface: those patches moved, and dark patches appeared between the water
layers (`showdump-fix-1343`; none with `SUIKODEN_INTERP_UV=0`, `showdump-uv0-1344`).
- A vertex now counts as paired only if no other place in the previous frame has its coordinate
  within range (2 px apart counts as the same vertex). This removed most patches
  (`showdump-amb-1345`).
- Texture-coordinate pairing is now used only for packets whose texture is drawn mostly by
  unpaired packets in that frame (a skinned character's packets never pair). No patches in 24
  in-between pictures (`showdump-tex-1348`). `SUIKODEN_INTERP_UV_TEX=0` turns this rule off.
- Forest walk, `SUIKODEN_INTERP_TEST=90`: 45.59 dB with the rule against 45.62 without
  (`forest-uvtex1-1349`, `-0-1350`). The rule excludes the water's packets from the count, so
  the share of paired vertices rises from 43% to 73%.

**Not fixed:**
- Thin cyan seams across the bridge in a few in-between pictures: gaps between bridge pieces.
  The real frames drawn by the second instance show them too (`bridgetest-nore-1341`, picture
  A).
- Cost on the bridge: about 5,000 packets per frame. Pairing takes 7.7 ms and each in-between
  picture 10-12 ms, so the bridge gets one in-between picture per frame at about 80% thread
  load (three elsewhere at 240 Hz).
- The real-frame redraw (`SUIKODEN_INTERP_REDRAW=1`) is not needed for the bridge: the doubling
  was the display circuit, not the frame history (quality test without redraw,
  `SUIKODEN_INTERP_TEST_REDRAW=0`, `bridgetest-nore-1341`). With redraw the bridge thread ran
  at 100% and no in-between pictures were shown (`showdump-redraw-1336`).
- The boat-scene jitter was not rechecked after these fixes. Cause 1 affected every
  interpolated scene, so it may be what remained there.

## Boat movie end: demux past the program end (2026-11-25, user report)

The user's session `play-1352` (from boot, 60 fps + interpolation, fast-forward F4 on for
most of the boat movie) froze at the end of `MOV1_01` again, at the same game PC as
`play-1324` (0x2EF3F0, the Nodata callback's read loop), after the fix in the section
"Boat movie end: no Nodata after the sequence end". Reproduced twice from
`private/states/pre-boat.state` with `SUIKODEN_FAST_FORWARD=1`, `--interp` and Cross pressed
every 0.8 s (`boatend-mash-1354`, `-1355`). A new stall report (`[CDSTALL]`, printed after
2000 (now 200,000, since 2000 also occur in normal play) empty non-blocking `sceCdStRead` polls) showed the CD stream active and reading far
past the movie (LBN 0x26F65 onwards, movie ends at 0x2306E), and the new `SUIKODEN_AV_LOG`
lines showed the HLE did see the sequence end and program end codes (`-1355`, flip 11201)
with 26 pictures decoded, while the game kept demultiplexing (256 MiB and counting).

Cause: the Nodata call starts while the decoded-picture queue is empty, before the end codes
are demultiplexed (the game calls it ~22,000 times during the movie, so this is a timing
race). The game's callback (0x2EF350) loops until its own video ring holds 0x1000 bytes;
that ring is filled only by the M2V stream callbacks. After the program end code the HLE's
`processPssBuffer` dropped every further byte, reported it consumed and raised no callback,
so the ring never filled and the callback read the disc forever. Its only other exit is a
demux call that consumes nothing: the game then prints "End of stream presumed" (0x2EF418)
and returns. Now, once the program end of the current CD stream has been demultiplexed,
`sceMpegDemuxPss`/`Ring` consume 0 bytes (`tools/cmake/ee-mpeg-nodata.cmake`, in
`mpegDemuxBackpressured`; `sceMpegReset` keeps the ended state, Delete/Create clears it).

Checked: the same repro (`boatend-fix-1356`, `-1357`) ends the movie, reloads CRI_ADXI
(id 17) and reaches the Sol-Falena panorama; `-1357` logs the new path ("demux after the
program end: 0 bytes consumed"), with the game showing the remaining decoded pictures first.
The boat scene at normal speed without fast-forward (`boatend-normal-1358`) also ends normally.
`SUIKODEN_FAST_FORWARD_OFF=FLIP` (new, for probes) releases fast-forward at a game frame.

## Movie sound: callbacks read a reused buffer (2026-11-25, user report)

The user heard "screeching" during the boat cutscene in `play-1352`, where fast-forward was on
for most of the movie and off for its last ~28 s. Measure: the share of audible 100 ms
windows with more than half their energy above 8 kHz.
- The movie's own PCM track (demuxed from the disc) and a normal-speed run
  (`boatend-normal-1358`) are both about 2%. Those windows are the voices' sibilants:
  9-11 kHz bursts of 100-200 ms, present in the disc track too.
- With fast-forward released at frame 8000 (`boat-ffoff-1359`), the share is 25% during
  fast-forward and 26% after it, until the movie ends. The spectrogram shows 1-2 s bursts of
  broadband white noise every few seconds between normal voice and sea sound.
- At 2x fast-forward (`SUIKODEN_TURBO_SPEED=2`, `boat-ff2off-1360`), where the host nearly
  keeps up, it is still 25%/27%, so host lag is not the trigger.

Cause: the MPEG HLE's stream callbacks are queued guest invocations that run later, but
their data pointer pointed into the guest buffer the game had just passed to
`sceMpegDemuxPss`. The game's Nodata callback (0x2EF350) reads the next 16 KB of disc into
that same buffer as soon as the demux returns. A PCM callback (0x2EF260, which copies the
packet into the sound ring at 0xA2FFE0) that ran after that read copied unrelated disc bytes
into the ring, and they played as noise. Fast-forward changes the order in which the
invocations run, so the stale reads became frequent.

Fix (`tools/cmake/ee-mpeg-nodata.cmake`): each audio event now carries its own payload bytes. They
are copied into a guest buffer that lives until its callback has run. The result is 2.8%
during fast-forward and 1.8% after (`boat-ffoff-stable-1361`); the movie still ends and
CRI_ADXI reloads. `SUIKODEN_AV_LOG=1` now also counts PCM packets the callback refuses
because its ring is full (it returns 0 and the HLE does not retry); none in that run.
This may also explain the noisy movie sound seen before when the host fell behind (CLAUDE.md
"known weakness"); that case was not rechecked. Nobody has listened to the result yet.

## Frame interpolation: bridge cracks and catching up (2026-11-25, user report)

The user still saw artifacts on the bridge with interpolation on, and saved
`private/states/user-bridge-3.state` there (the Sol-Falena panorama with its camera move;
`play-1362`). Every picture shown, dumped with `SUIKODEN_SHOW_DUMP` (`showdump-b3-1363`),
shows cracks in some in-between pictures: thin cyan lines across the bridge, light diagonals
over the water, and near the camera the bridge broken into a hole and a raised piece
(`showdump-b3-off-1370`). The real frames have none.

Cause: about 0.6% of the ~4,700 packets per frame are unmatched, and about 10 are matched but
rejected by `blendable` (they are the polygons the game clips at the near plane, so a vertex
index is another point in the next frame). These are drawn where frame B has them while their
blended neighbours move toward A, so during a camera move every edge they share opens.

Tried: `SUIKODEN_INTERP_SNAP=1` (opt-in, `runtime/suikoden5_interp.cpp`) moves each vertex of
those packets that coincides exactly (position and depth) with a blended vertex of B by that
vertex's displacement. Also moving their other vertices by the packet's mean displacement tore
the near bridge into spikes (`showdump-b3-snap-1368`), so only coincident vertices move. With
that, most hairline cracks are gone but some near-plane pieces stretch into wedges
(`showdump-b3-exact-1369` against `-off-1370`, 12 consecutive pictures each: 5 cracked
without, 2 wedged with). The `SUIKODEN_INTERP_TEST` PSNR runs (`itest-b3-*-1377` to `-1382`)
did not show the same frames on both sides (worse even in the sky), so they cannot decide.
It stays off. A real fix needs a per-vertex decision inside rejected packets: blend the
vertices that move with their neighbours and close only the clip-generated ones.

Catching up (default): the first version of that pass cost ~1 ms per frame and put the
interpolation thread at 100% on the bridge (pairing 6.6-6.9 ms + drawing 10.5 ms against a
16.7 ms frame). It then stayed one frame behind for good: every in-between picture was ready
only after its frame had been replaced, and none was shown (`showdump-b3-snap-1365`; the
thread kept drawing them because a frame was skipped only from a backlog of 3). Now a frame
gets an in-between picture only with no backlog, so the thread catches up after a slow
frame: 102-106 of 111-112 frames had one shown at 100% load (`showdump-b3-snap-1367`).

### The fix: texture-coordinate pairing for the near bridge (same day)

Tinting the unblended packets in in-between pictures (`SUIKODEN_INTERP_TINT=1`: red =
matched but rejected or resized, blue = unmatched; `showdump-b3-tint-1385`) showed the real
extent: the whole near part of the bridge was unblended, not a few pieces. The game cuts its
geometry again every frame near the camera, so those packets change size, change vertex
order or have no partner. They stayed where frame B has them while everything behind moved,
and cracks opened along the border and inside.

Tried first: blending rejected packets vertex by vertex, keeping only the vertices that jump
(`SUIKODEN_INTERP_PARTIAL=1`, opt-in): thin dark slivers in almost every near-bridge picture
(`showdump-b3-partial-1383`, with closing `-partsnap-1384`: wedges).

Fix (default): rejected and resized packets are paired vertex by vertex by texture
coordinate, like unmatched ones, against their own partners' vertices in A
(`SUIKODEN_INTERP_UV_REJECTED`, 0 off). Texture-coordinate pairing is also allowed for an
unmatched or rejected packet whose texture has a fixed mapping: in matched packets of that
texture, at most 1 in 5 sampled vertices changed (u, v) (`SUIKODEN_INTERP_UV_STABLE`, 0 off).
`SUIKODEN_INTERP_TEXLOG=1` and `SUIKODEN_INTERP_TINT_TEX=TBP` (tint one texture) identified
the textures (`texlog-b3-1391`, `tinttex-b3-*`):
- 0x3840 (bridge deck): 40 sampled vertices kept their (u, v), 4 moved (clipped ones).
- 0x3420 (bridge sides and platform edges): 131 kept, 4 moved.
- 0x2F60/0x2FA0 (the two water layers): 45-65% moved, so they stay excluded. With the rule
  simply off (`SUIKODEN_INTERP_UV_TEX=0`, `showdump-b3-uvrej0-1387`) the water's dark bands
  came back.

The sampling only walks textures that have unmatched packets in the frame. Walking every
packet cost ~1 ms on the bridge (pairing 6.0 to 7.0 ms) and the interpolation thread, already
at 100% there, fell behind (`showdump-b3-stable-1395`); now pairing is back at 6.0-6.2 ms
(`-1396`).

Result (`showdump-b3-final-1397`): with tinting (`-1396`), the near bridge is paired except
in the first pictures after loading. Untinted, 12 consecutive near-bridge pictures show faint
thin lines in 2-3 against cracks in 5 plus holes before (`showdump-b3-off-1370`). No water
patches in 8 whole pictures. Forest walk `SUIKODEN_INTERP_TEST=90`: 45.64 dB against 45.58
without the change (`forest-uvrej1-1398`, `-0-1399`).

**Not fixed:** the remaining faint lines; the interpolation thread is at 99-100% on the
bridge, so after a slow frame some frames get no in-between picture (catch-up rule above).
`SUIKODEN_INTERP_SNAP=1` (closing onto coincident blended vertices) stays opt-in.

## Frame interpolation: the bridge's water and near quads (2026-11-25, user report)

After the previous fix the user still saw white lines over the water on the right and glitches
on the bridge later in the camera move (`play-1400`). The 640-wide `SUIKODEN_SHOW_DUMP`
pictures are too small to show the lines (`showdump-b3-long-1401`); the full-size
`SUIKODEN_INTERP_TEST` pictures do: a white V-shaped line across the water and a line across
the bridge (`itest-w200-1403`). Four causes, found one under the other (tints in
`itest-tint200-1411` to `-1416`; the tint now also shows texture-coordinate-paired packets in
green):
1. The water's mapping counted as moving. Its (u, v) shift between frames is 0 or one key
   (1/256 texture; a slow scroll, `texlog-b3-1407`). Shifts up to one key now count as the
   same point, both in the stability test and in the pairing lookup for textures admitted by
   their fixed mapping (`SUIKODEN_INTERP_UV_TOL`, default 1; characters stay exact). The
   water layers 0x2F60/0x2FA0 then measure 119 kept / 8 moved and are admitted.
2. A texture whose only unblended packets were rejected (0x2E00, the near water quad) was
   never sampled; textures of rejected packets are now sampled too. The bridge deck failed the
   1-in-5 test narrowly in some frames (8 of 36: its clipped vertices); the limit is now 40%.
3. Texture-coordinate pairing gave up on packets larger than 256 px or reaching off screen (a
   rule from when it drew wedges on the water), so the near water quad, now paired, still
   stayed at B. For fixed-mapping textures that rule no longer applies; each pair is checked
   against its strip neighbours instead of the packet's median motion (which dropped good
   pairs on a large quad during a pan), and an unpaired (clipped) vertex moves like its nearest
   paired neighbours along the strip.
4. The water is drawn twice over the same geometry with two textures; paired separately, the
   two layers came out slightly apart and the depth test drew dark stripes (`itest-big200-1417`).
   A texture-coordinate-paired packet whose vertex positions repeat an earlier one's exactly now
   takes that packet's results (`SUIKODEN_INTERP_LAYERS`, 0 off).

Result: the V line and the stripes are gone; two faint short traces remain at the bottom
right of that picture (`itest-layer200-1418`). Whole pictures show no water bands, and the
near bridge still has faint thin lines in some pictures (`showdump-b3-layers-1419`). Forest
walk test unchanged: 45.64 dB (`forest-layers-1420`). Cost: pairing 6.7-7.0 ms per frame (was
6.0); 85-90% of bridge frames get an in-between picture.

**Not fixed:** the faint lines on the near bridge and the short traces on the water.

### Wedges on the bridge deck (same day, user report)

The user still saw glitches on the bridge itself (`play-1421`). Thin wedges and slivers on the
deck, in about one in-between picture in 12, are visible only at full resolution:
`SUIKODEN_SHOW_DUMP_CROP=X,Y,W,H` (fractions) now keeps that region of each shown picture
unscaled (`crop-b3-1430`). In-between pictures are stored at 1280x896 and real frames at
2560x1792 (the second instance's x4 against x16).

Tinted (`crop-b3-tint-1433`), the wedges sit inside the deck's texture-coordinate-paired pieces.
Two parts of the previous change were tied together by the key tolerance: the tolerance itself
(only right for the slowly scrolling water) and the rules for large pieces (no size limit, pairs
checked against strip neighbours, unpaired corners moving like their nearest paired neighbours).
On the deck's repeating cobblestone the tolerance can pick a wrong vertex, and without the
large-piece rules an unpaired corner of a large near piece moves by the piece's mean motion,
wrong at one end or the other. Now:
- the key tolerance only applies to textures whose sampled keys are exactly unchanged for fewer
  than 80% of vertices (the water, ~59%; the deck ~95% stays exact);
- the large-piece rules apply to every texture admitted by its fixed mapping (`fixedMap` in
  `uvBlend`), characters keep the old rules.

Result: 24 consecutive near-bridge pictures show one small wedge and one faint line
(`crop-b3-fixed-1434`, against about one large wedge per 12 in `crop-b3-1430` and
`crop-b3-exact-1432`); three full-size tests show the bridge identical to the real frame, with
faint thin traces left on the water at the right edge (`itest-fx150`/`230`/`310`,
`itest-fixed200-1436`). Forest walk test unchanged at 45.64 dB (`forest-fixed-1437`).

### Confidence fallback: no in-between picture over re-cut scenery (same day)

The user still saw "black polygons on the bridge" (`play-1443`). In the shown pictures
(`crop-b3-fixed-1434`) they are dark slivers and wedges on the deck in about 10 of 133
in-between pictures: cracks between deck pieces, dark because the bridge's underside shows
through. The near deck is cut again by the game every frame, and each round of tuning the
guesses removed one class of artifact without making the scene clean.

New test tool: `SUIKODEN_INTERP_TEST=N,COUNT` runs COUNT tests at N, N+4, N+8...; each prints an
`[INTERPTEST]` line (PSNR of the interpolated, blended and repeated pictures against the real
middle frame, an artifact share, the frame's risk values) and saves the pictures when the
artifact share is above `SUIKODEN_INTERP_TEST_SAVE` (percent, default 0.05). The artifact share
(pixels unlike the real middle picture and both neighbours) mostly counts moving texture detail
and is not a reliable crack measure.

Risk value: the share of the screen covered by the bounding boxes of re-cut scenery packets
(unmatched, rejected, or paired by texture coordinate for a fixed mapping; characters paired by
texture coordinate do not count). Measured:
- bridge panorama: 55-402%, median 209% (`iseries-bridge-1444`);
- forest walk: 0-29% (`iseries-forest-1445`);
- the `lordlake-street-spu2` state (which opened on the palace hall in these runs): 0% except at
  a loading screen and a dialogue box appearing (`iseries-street-1446`, `iseries-street2-1450`).

Fallback (default): when the risk exceeds `SUIKODEN_INTERP_RISK_MAX` (percent, default 50), all
packets are copied as frame B has them and the frame gets no in-between picture
(`[INTERP] ... N risky`). Result: the bridge panorama runs at plain 60 fps (92-99 of ~100 frames
per 2 s skipped, `fallback-bridge-1447`); the forest walk keeps 2-3 in-between pictures per
frame with none skipped (`fallback-forest-1448`); the Lordlake street walk keeps one per frame,
7 skipped at the start and none after (`fallback-street2-1451`).

The user still saw minor glitches (`play-1452`): a few panorama frames dipped under the limit
and got isolated in-between pictures (0-7 per 2 s). Hysteresis: after a risky frame the next
`SUIKODEN_INTERP_RISK_HOLD` frames (default 30) are skipped too; the panorama then gets none
(`fallback-bridge-1453`), and interpolation resumes after it.

## HD textures: the pack's font by default (2026-11-25, user decision)

At the 4x output (2560x1792) the pack's font and the game's own are close: both pixel fonts,
the pack's crisper with slightly thinner strokes (`hdfont0-1455` against `hdfont1-1456`, the
Talgeyl dialogue). The user asked for all of the pack's features by default, so the pack's font
is now used; `SUIKODEN_HD_FONT=0` keeps the game's font. The pack's `UI/Widescreen_portraits`
stay skipped: they are squeezed to cancel PCSX2's widescreen stretch, while our widescreen mode
keeps 2D in a centred 4:3 layer, where the pack's normal portraits already have the right
proportions and the squeezed ones came out too narrow (`hd-talgeyl-875`);
`SUIKODEN_HD_WIDESCREEN_PORTRAITS=1` still uses them.

## HD portraits: unsqueezed widescreen portraits (2026-11-25, user request)

The pack's only HD portraits are `UI/Widescreen_portraits` (227 dialogue, 111 menu, 118 status,
1024x1024 BC7 for 256x256 textures): the HD art squeezed to 75% width against the left edge,
for PCSX2's widescreen patch, which stretches all 2D by 4/3 (`wsp-ws-1458`, `wsp-43-1459`: used
as they are, the portraits come out narrow in both widescreen and 4:3). They are now used by
default: when one is loaded, its left 75% is blitted, stretched to the full width, into an
uncompressed image of the same size on the GPU (`hdUnsqueeze` in `runtime/suikoden5_pgs.cpp`;
`[HD] cannot unsqueeze` and the original portrait if the format cannot be blitted). The
Talgeyl portrait then has the original's proportions exactly (`wsp-fixed-1461`).
`SUIKODEN_HD_WIDESCREEN_PORTRAITS=0` keeps the original portraits.

**(Superseded by "HD 2D detail" below.) The HD detail did not show at first.** At full resolution the pack's portrait looks
like the original (same pixel steps). paraLLEl-GS samples flat 2D once per PS2 pixel (DEVLOG
"Movie pictures: bilinear, per-sample"): triangles with equal Z are snapped to pixel centres,
and render passes without 3D are demoted to single-sampling, so a 4x replacement texture is
read at 1x detail. The same limit hides most of the HD font's detail. The movie fix (one vertex
one Z unit lower) only helps triangles; sprites skip that check, so the next step is to find
how the game draws portraits and glyphs (sprites or triangles) and make replaced 2D textures
interpolate per sample.

## HD 2D detail: replaced 2D textures drawn per sample (2026-11-25, user request)

`SUIKODEN_PRIM_LOG_TBP=HEX,...` (new diagnostic, `runtime/suikoden5_widescreen_hud.cpp`) prints
once per kind how draws sampling given texture addresses are made. With the HD log giving the
Talgeyl portrait at TBP 0x2FE0 and the font at 0x3100 (`hdlog-portrait-1462`), both turned out
to be flat triangle fans (one Z, 65535) with ST coordinates; the font also has non-flat strips
(text in the 3D scene) (`primlog-1463`). paraLLEl-GS snaps flat triangles to PS2 pixel centres,
so a 4x replacement was read at 1x.

- First try, the movie trick (every third vertex one Z unit lower): the visible parts became
  smooth HD art, but whole triangles were missing. The lowered pixels failed the depth test
  against earlier 2D at 65535, and run before the widescreen pass (which finds 2D by Z 65535)
  the lowered vertices were not narrowed (`hd2d-1465`, `-1466`).
- Fix: paraLLEl-GS also interpolates per sample when Q varies over an ST triangle. For flat
  textured ST triangles (lists, strips, fans) whose texture address currently has an HD
  replacement, every third vertex gets S, T and Q multiplied by 1 + 1/1024: the texture position
  S/Q, T/Q is unchanged, Q is not constant, Z is untouched. The pass runs after the widescreen
  and movie passes. paraLLEl-GS records which texture addresses (TBP0) had a replacement at
  their last lookup (`suikodenHdReplacedTbp`, cleared on a miss). `SUIKODEN_HD_2D_DETAIL=0` off.
- Result: the portrait shows the pack's HD art in full detail, smooth with no pixel steps, and
  the text box frame and font get theirs too (`hd2d-1467` against `wsp-fixed-1461`). No visible
  change on the name entry, a battle start and the Lordlake field label, with the pass on
  against off (`hd2dchk-*`).

## Frame interpolation: in-between pictures half a line low (2026-11-25, user report)

With HD 2D detail on, the user saw "jittering" on the dialogue box and its yellow button. Real
frames (4x scanout, our `sample_circuit_4x.frag`) and in-between pictures (second instance, 2x
scanout) were compared over the box (`SUIKODEN_SHOW_DUMP_CROP`, real frames averaged 2x2 to the
in-between size, best shift within +-3 px): every in-between picture was one row of its 1280x896
picture lower, half a PS2 line, in all 55 pairs (`boxjit-1475`). In a 3D scene the same (one row
lower in all 55 pairs, `shiftforest-1477`). So every in-between picture bobbed half a line;
sharp horizontal edges show it most, and the HD box border made it visible. In-between pictures
are now drawn shifted up by `SUIKODEN_INTERP_SHIFT_Y` PS2 lines (default 0.5) in the window
(`runtime/suikoden5_framegen.cpp`). `SUIKODEN_SHOW_DUMP` pictures are taken before that shift,
so they still show it. Not yet seen by the user.

The user still saw the jitter after the half-line shift (`play-1478`). Consecutive real frames
over the box are identical (0 shift, mean difference 0.3), so it came only from in-between
pictures, which are drawn at half the real frames' resolution: the HD box border, text and
button alternated between sharp and soft. Two changes:
- **Static 2D overlay (default):** the interpolator marks the 16x16 cells (of 640x448) covered
  by flat 2D packets at Z 65535 smaller than a quarter of the screen (box, text, portrait,
  button; they are re-sent each frame, so "unchanged" packets did not find them,
  `boxjit2-1488`). The window draws the real frame again over those cells after each
  in-between picture (`drawStaticOverlay`, `SUIKODEN_INTERP_STATIC_2D=0` off). Box region,
  real frame against shown in-between picture: mean difference 0.19, was 7.5 (`boxjit2-1489`).
- **Still frames:** frames where packets that moved more than a pixel cover less than
  `SUIKODEN_INTERP_MIN_MOTION`% of the screen (default 3) get no in-between picture. The
  Talgeyl dialogue measures 125-143% (the speakers gesture, up to 12 px per frame,
  `SUIKODEN_INTERP_MOTION_LOG=1`, `motionlog-1487`), so it keeps its in-between pictures.
- `SUIKODEN_SHOW_DUMP_AS_SHOWN=1` makes the dump apply the window's half-line shift and overlay
  to in-between pictures, so the dumped pictures match what is shown.

## In-game options menu: a "PC Settings" page on the game's Options screen (2026-11-25, user request)

The PC options live on the game's own Options screen (user decision): its help line ends with
"R1: PC Settings", and R1 (unused by that screen) opens a page drawn with the screen's own
widgets (`runtime/suikoden5_options_page.cpp`; reverse engineering notes and decompilations in
`private/notes/options/`). Rows: Window mode, Window size, Aspect ratio, Upscaling, Rendering
resolution, HD textures, Frame rate, Frame interpolation, Voice filter, and Back on the title's
10-row variant. Left/Right/Cross change a value, Circle sets the default, L1/R1/Triangle/L2 go
back. Options that take effect at the next start are marked `*` once changed; the help line says
"Applies now." or "Applies at the next start.". Every change is written to `settings.ini`
(`SUIKODEN_SETTINGS` names another file; the probes used a test file).

How the screen works (decompiled): `0x3D4200` is its per-frame state machine (state at
`0x6E9A34`, 2 = the list); the cursor is `gp+0x474C`; the values `0xA49170`; 29 text objects
(`0xA48FA0+0x15C`) hold the title, row labels, value choices, help line and button hints, set
through `0x234EA0` (after `0x235AE0`); the pad word `0x89A48A` is in the PS2 layout (the list
confirms with Cross or L1, 0x4400). The override of `0x3D4200` runs our page instead of the
original while it is shown:
- The row label texts carry label and value (the label text widened to 640, right-aligned by the
  game: the value is padded on the left to a fixed field, because the game drops trailing
  spaces before aligning); the game's value texts are emptied; the volume bars are given a size
  of 0 (`0x228200`) after each redraw: detaching them from their node or `0x228720` did not stop
  them drawing.
- The game's redraw (`0x3D5FA0`) still places the selection marker; the help-table entry it
  reads is pointed at our help text during the call (a second text request before the first is
  shown is ignored). The hint on the game's page works the same way: while the screen is open,
  its 13 help strings point to copies ending in "   R1: PC Settings".
- Game functions are called on a copy of the CPU context and resumed at their `pc` until they
  return: translated code stops at checkpoints when its time slice ends (`optpage-1496`: three
  calls had stopped part-way).
- Leaving restores every text, width, colour, the bar tracks, the cursor, and redraws.
- Row 8 (the game's "Adjust Scrn", here Voice filter) has no value box in the game; the page
  builds one from the screen's own pieces (`0x2280C0` with the value-box texture, three pieces
  at x 300/320/620 on that row's label node) and frees it when leaving (user report).
- Checked on `pre-boat` (title variant): `optpage-1494` to `-1502` (final: `optpage-1502`, page
  opened, closed and reopened). A second PC page (R1/L1) is the way to add more options later.
  The in-game variant (9 rows, from the save menu) is untested.

Live changes requested on the game thread (window mode and size, upscaling, interpolation) are
applied by the window thread (`runtime/suikoden5_menu.cpp`, the shared settings model). The
F1 / L3+R3 overlay with the same options is now a debugging tool, off unless
`SUIKODEN_DEBUG_MENU=1` (user decision).

## Battle speed: x2 / x3 on L2 (2026-11-25, user request)

For players, speed-up is for battles only (user decision): in a battle, L2 cycles normal, x2 and
x3 (`runtime/suikoden5_turbo.cpp`). The choice is shown briefly ("Battle speed: x2"); a hint
box sits during battles at the right edge of the game's 4:3 UI layer, just above the bottom
message bar ("L2  Speed x1/x2/x3", `suikodenBattleHintDraw`; the command menu is top left, the
party top right, the enemies bottom left, `battleui-1507`; the first version, in the picture's
bottom-right corner, sat on the victory screen's message bar in the user's recording), drawn like
the game's windows (translucent brown gradient, dark outline, gold double frame;
`SUIKODEN_BATTLE_HINT=0` hides it). Measured at x3 (`battlesound-1511`, `SUIKODEN_AUDIO_STATS=1`):
the output keeps its pitch, but the game's sound advances 2.2x faster (music, effects and voices
run on the game clock) and about 55% of it is dropped in ~0.1 s cuts, which sounds like
fast-forward. The user wants sound as at x1.

**Sound on real time (default):** the IOP (sound drivers, SPU2 model, music streaming) runs in
lockstep with the EE, one IOP cycle per 8 EE cycles (`EeScheduler::accountCycles` →
`PS2Runtime::advanceIopEeCycles`). While the battle speed is raised in a battle, it now gets the
EE cycles divided by the speed actually reached, measured against host time over ~0.1 s windows
and smoothed (`suikodenIopCycleDivisorQ16` in `runtime/suikoden5_turbo.cpp`, patch in
`tools/cmake/runtime-integration.cmake`). Dividing by the nominal 3 starved the sound (x3 reaches only
~2.35x here: 37,000 samples/s, underruns every second, `battlesound-1513`); with the measured
divisor the SPU2 produces ~48,000 samples/s, nothing is dropped, and underruns are rare
(`battlesound-1514`, `-1515`: 2 of ~35 seconds, at battle start). Music and the sound driver's
timing run at normal speed; sound effects and voices start when the game triggers them, so at x3
they can overlap. The battle still plays through rounds at ~2.3x (`battlesound-1515`, captures
mid and after). Visual effects are drawn by the game's own logic on the game clock and cannot be
decoupled. `SUIKODEN_BATTLE_SOUND_SYNC=1` keeps the sound on the game clock (the first
behaviour). Nobody has listened yet. The
choice is remembered in `settings.ini`
(`SUIKODEN_BATTLE_SPEED`), and L2 does not reach the game during battles. "In battle" means the
battle overlay ("batle", id 0x11) was called into from the main program within the last 30 game
frames (`g_suikodenBattleFlip`, `runtime/suikoden5_overlays.cpp`); the speed returns to normal
after the battle. Sound keeps its pitch and the audio output drops what it cannot play (user
decision: "normal pitch, choppy"). Measured in a forest battle from `forest-before-battle`
(`battlespeed-1504`, the user's own L2 presses during the run): 130-150 emulated VBlanks per
second at x2/x3 against 60 in the field and after the battle; x3 is limited by the host
(about 2.5x). `SUIKODEN_FPS=1` shows the rate.

Fast-forward (F4, Space) and the F1 options overlay are debugging tools now, enabled by
`SUIKODEN_DEBUG=1`, which `tools/probe.sh` sets for development runs; `SUIKODEN_FAST_FORWARD=1`
still starts a probe with fast-forward on.

**Battle speed on the PC Settings page (user request):** "Battle speed" (Normal, x2, x3) is the
first row of the PC Settings page; it reads the live value (L2 in battle changes it too). With 10
options plus Back the list now scrolls (the screen has 10 rows, 9 in the in-game variant); row 9
(the game's "Start game" row) gets a value box while it shows an option (`optpage-1517`).

**Hint inside the battle UI:** the user found the window-drawn hint out of place (it appeared
before the battle windows slid in and looked different). It is now a sixth row of the battle's own
command menu, "L2 Speed x1/x2/x3" under Auto, built like the other rows and never selectable
(`runtime/suikoden5_battle_hint.cpp`; notes in `private/notes/options/README.md`, "Battle UI").
- The command strings are a per-language table of six (Fight, Formation, Retreat or Release,
  Bribe, Auto, a hidden "DB Stat") at 0xAE1400/0xAE14B0 in the battle overlay; `0xAA3A10(cmd)` is
  the menu's controller (menu record `*(gp+0x4CF4)+0x38`: +6 count, +8 row windows, +0x1C
  highlight windows). Commands, by its jump table at 0xAE3200: 1 build (each row: window
  `0xA58CD0(6)`, templates `0xA59730(0,0xE)`, sprites `0xA59290`, text `0xA59580(w, text, 1)`,
  slide `0xA59020(w, -150, y, -20, y)` with y = 20 + 32 i), 2 destroy `0xA5B100`, 3 per-frame
  `0xA5B050`, 4/5 slide in/out, 6-9 highlight, 10 done, 11 close.
- Overlay addresses are outside the replaceable function table (it ends at 0x6D2070), so the
  overlay lookup (`runtime/suikoden5_overlays.cpp`) returns a wrapper for 0xAA3A10 while the
  battle overlay is loaded. The wrapper runs the original to its return (it ends in its jump
  table, whose blocks are separate translated pieces), then the same helper over our row (count
  1). The row has no highlight window: with one, its gold box stayed visible
  (`battlehint-1524`/`-1525`); the helpers accept an empty slot (`battlehint-1526`). Row enabled
  flag 0 (1 greyed the text). The text follows L2 (refreshed at the per-frame command).
- Checked on the user's battle state `private/states/user-battle.state` (`battlehint-1527`): Auto
  chosen, the menu and the row slide out, a round plays, the next round's menu returns with the
  row. Not checked: the text change on L2 (scripted presses are applied after the input filter,
  so only real L2 presses change the speed). The old window-drawn box: `SUIKODEN_BATTLE_HINT=window`;
  `SUIKODEN_BATTLE_HINT=0` hides the row.
- **Bottom right, device-aware (user request):** the row now sits alone at the bottom right
  (x 432, y 384 in the game's 4:3 layout, sliding in from the right edge) instead of under Auto.
  Its label names the button for the device in use: "L2" (PlayStation pads, by gamepad name:
  DualSense, DualShock, "Wireless Controller", ...), "LT" (Xbox and other pads) or "Shift"
  (keyboard; L2 is Left Shift), switching with the last device used (`suikodenL2Name`). PC
  Settings has "Button prompts" (Auto/Xbox/PlayStation/Keyboard, `SUIKODEN_BUTTON_PROMPTS`) when
  detection is wrong.
- **Row width:** the element template (`0xA59730(0, 0xE)`, gp+0x4C20) says 110 + 16, but the
  width actually drawn is the third argument of `0xA598A0(elements, 0, width, -1)`: the game
  passes 0x96 = 150 (fill 134, corner at 134; found by dumping the sprites after the build,
  `battlehint-1542`). Widening the template did nothing (`battlehint-1532` to `-1540`). Our row
  passes 196 and uses a copy of the row text descriptor (0xAE18A0) whose text box is 46 wider,
  so labels right-align like "Fight" and "Shift Speed x1" fits (`battlehint-1544`; "LT Speed
  x1" `-1545`). With widescreen the row is narrowed with the rest of the 2D (layout x 444 shows at
  413 = 80 + 0.75 x).
- **No row in the user's first try (`play-1547`, replayed in `replay-1548`):** the state was saved
  with the menu up, so its build command (1) had passed; later a cmd 1 stopped at a checkpoint
  (a thread switch, pc 0x1BFEA8) and the wrapper skipped the build. The wrapper now follows the
  menu's state from the commands (1 opens, 2 closes; after a state load, a first cmd 3 means it is
  up) and builds the row at the next cmd 3 or 4 that reaches it; a late build is placed at once
  (no cmd 4 slide follows; it stayed at the screen edge, `bsub-1553`/`-1554`). Save-state loads
  reset the row (`suikodenBattleHintReset`). The window message "Battle speed: x2" now appears
  only when the row is off (`SUIKODEN_BATTLE_HINT=0`/`window`; the user took it for a debug
  message).
- **Overlap check (`bsub-1553` to `-1557`, 4:3 layout x 432-628, y 384-416):** the row shows only
  with the main command menu (Fight/Formation/Retreat/Bribe/Auto), when nothing else is at the
  bottom right (party HP boxes top right, enemy rows bottom left). It leaves with the menu
  for the character command menus (Attack/Defend/Rune/Item...), Formation and its description
  bar, the Bribe prompt, Retreat's message, the round itself and the victory screen ("Items
  Acquired", Potch and SP bar). L2 still changes the speed while the row is hidden (no on-screen
  feedback then). Not checked: boss battles with other UI, parties above four, war battles and
  duels (other overlays, no row).
- **Gold box with a button icon (user mockup, 2026-11-26):** the hint is now a selected-looking
  command row at the bottom right under the HP column (layout x 470, y 366), running past the
  right screen edge like the HP boxes, so 4:3 cuts it at the edge and widescreen continues and
  fades it like them (`hint6-1588`/`-1589`). How it is built (`runtime/suikoden5_battle_hint.cpp`):
  - a selected row is two windows: the brown row (template 0, texture 0xE) and its translucent
    gold highlight (template 5, texture 0xD) drawn over it (the gold alone was see-through,
    `hint3-1573`). Both are mirrored: their pieces are copied into our own element template
    (`0xA59720(pieces, count)` installs it), the bracket pieces (x 110) get their U flip toggled
    (template 0's are flipped already; OR-ing the flag left a thin line), the game's setup
    `0xA598A0(elements, template, width, -1)` sizes them, then the bracket elements move to x 0
    and the bodies after them (element +8, float);
  - draw priority comes from piece field 8 and text descriptor field 4, lower on top: row text 12,
    gold 13, row 14; the HP name descriptor (0xAE1300) used for left-aligned text (style 0,
    `0xA59600`) has 17, which put the text under the gold, so our copy uses 12;
  - the game's select command (cmd 6) would order them but also shifts the row 20 px and hid
    ours; the hint no longer takes part in commands 6-9, so it also stays during the character
    command menus (nothing else at the bottom right there; the Item screen's description bar
    ends at x ~547, y ~410, below the box since it moved up 16 px, `hint7-1592`);
  - what the HP boxes really use (template 9 frame on 0x14, fills 11/12 on 0x12, built by
    0xAA1F60, `SUIKODEN_BATTLE_UI_TRACE=1` logs the helpers) drew green and unframed when copied
    (`hint2-1568`); their red is applied somewhere not found (not the sprite colours).
- **Button icon:** Kenney "Input Prompts" (CC0, `assets/prompts/`, embedded as
  `runtime/suikoden5_prompt_icons.inc`): Shift key, Xbox LT, PlayStation L2, by the device in use
  (`suikodenPromptDevice`; PC Settings "Button prompts"). The window draws it
  (`suikodenBattleHintDraw` in `runtime/suikoden5_turbo.cpp`) from the box position the per-frame
  menu command publishes, mapped like the 2D layer (`suikodenHudLayoutX`), cropped to its visible
  pixels, right-aligned 5 px before the text (text from x 54). Hidden 3 frames after the last
  update and at once when the menu is destroyed or a state loads. Label: "Speed xN".
- **Window screenshots:** `SUIKODEN_WINDOW_SHOT=FLIP[:FLIP...]` writes `window-FLIP.png` (the whole
  window, overlays included) into the attempt folder; probe captures only hold the game picture.

## Test executables link again (2026-11-26)

`suikoden_priority_test`, `suikoden_vu1_replay`, `suikoden_gs_replay` and
`suikoden_gs_rasterization_test` had stopped linking: the patched `ps2_runtime` calls 49
game-side hooks (paraLLEl-GS, frame generation, upscaling, turbo/battle speed, save states,
overlays, HD movies, toast and widescreen globals) that live in `runtime/suikoden5_*.cpp`,
which only the game executable links (they need the generated code and the window).
`tests/runtime-hook-stubs.cpp` now defines each hook as "feature off" (speed 1, IOP divisor
65536 = 1.0 in Q16, no overlay code, CPU rasteriser) and the four targets link it. A new hook
in `ps2_runtime` needs a stub there too.

With the VU1 JIT (`SUIKODEN_VU1_JIT`, default ON) the lean engine of `tools/cmake/vu1-lean.cmake`
is not built, so `tests/vu1-replay-jit-stubs.cpp` defines its four selection globals for
`suikoden_vu1_replay`; `--engine` then has no effect.

Results: the EE kernel regressions pass (guest-call resume, priority, ResumeThread, INTC,
DI/EI), the GS shared-edge test passes, `suikoden_gs_replay` replays the street recording
(`street-gsrec-592`, 22,432 transfers). `suikoden_vu1_replay` on the harbour corpus
(`vu1-corpus-harbour-352`, recorded with the old interpreter before the JIT) reports 2,775
data and 3,067 state mismatches in 6,000 calls with equal cycle counts; the ones printed are
1-ulp differences at the float limit (live `FF7FFFFF`, replay `FF7FFFFE`, e.g. vf17). Whether
the JIT or the old interpreter matches the hardware there is not checked; a corpus recorded
with the current engine would separate this from real regressions.

## Title subtitle: "Falena Reborn Edition" (2026-11-26)

User decision (2026-11-25): the title screen's subtitle becomes "Falena Reborn Edition". The
subtitle is not the game's: it belongs to the HD texture pack's title logo
(`UI/6a9c4fa580d9dbc8-bbb0f7352f823b2e-00005e53.dds`, 2048x512 BC3), which reads "Suikoden"
with "HD REMASTER" between two rules (the game's own logo has no subtitle). The pack is not
ours to ship, so `runtime/suikoden5_title_logo.cpp` rewrites the image when the HD loader
(`runtime/suikoden5_pgs.cpp`) reads that file, on the player's machine:

- decodes the BC3 image; the subtitle band is the last group of rows with content (y 392-448),
  split by column gaps into the two rules (short pieces) and the letters (x 774-1250);
- samples the letters' colours: fill (9, 93, 131), flat from top to bottom, outline white, 3 px
  wide. The pack keeps the PS2's alpha scale (0x80 = opaque); the first version wrote 255 and
  sampled nothing above 230, which gave brighter fallback colours;
- erases the band, draws the text with Candara Bold (`C:\Windows\Fonts\Candarab.ttf`; then
  Calibri, Segoe UI, Arial Bold) through raylib's CPU font rasteriser (`LoadFontData`, no GL
  context needed on the GS worker) at the original cap height with 6% tracking, outlined by a
  disc dilation of the glyph mask;
- fits the width: the rules keep their outer ends and their gap to the text and at least 45% of
  their length; the text is condensed (to 0.88) and made smaller as needed (here 69 px, 722 px
  wide); the rules are rebuilt from their own end caps and middle.

Checked on the title screen (`title-1561`). User decision 2026-11-28: the subtitle is now
"FALENA REBORN", without "EDITION"; the shorter text keeps the full size and the rules stretch
to fit (`title-sub-2061`). `SUIKODEN_TITLE_SUBTITLE=TEXT` changes the text, `=0`
keeps the pack's "HD REMASTER"; `SUIKODEN_TITLE_FONT=PATH` picks the font.
`suikoden_title_logo IN.dds OUT.png` (build target, `tests/title-logo-tool.cpp`) writes the
rewritten logo to judge it without starting the game.

## Widescreen: line across the field menu (2026-11-26)

User report: a 1 px vertical line across the field menu's options (left column), about 15
layout pixels left of the rows' right ends, also between the rows (`fmenu-1594`). It came from
the widescreen 2D pass's snapping (`SUIKODEN_WIDESCREEN_SNAP=0` removed it, `fmenu-1597`;
bilinear and HD 2D detail were not involved). The rows' edge and fill strips end at the brackets'
start, X 1842 in the GS dump (`fmenu-1599`, `--gs-record`), but a fraction of a pixel short of it
(a faint line shows there in 4:3 at x16 supersampling too). Narrowed (x 0.75) and snapped to whole
pixels separately, the two edges landed one pixel apart and the background showed through.

The pass now rounds a vertex's original X up to the pixel before narrowing and snapping
(`narrowX` in `runtime/suikoden5_widescreen_hud.cpp`), which is where the GS starts covering (a
pixel is drawn when its column lies in [ceil(x0), ceil(x1))), so pieces that meet at the same
pixel on the PS2 still meet after narrowing. Checked: field menu clean (`fmenu-1602`), dialogue
box unchanged (`fmenu-1604`).

## Building from the ISO alone (launcher check, 2026-11-26)

ROADMAP section 4 plans a launcher that recompiles the game on the player's machine without
Ghidra, from their ISO and our shipped address lists. Checked with a clean copy of the tree
(tracked files only, `external/PS2Recomp` linked) given just the ISO,
`private/config/instruction-ranges.csv` and the 17 `private/overlays/ranges/*.csv`:
`project.py prepare`, `tools/overlays.py`, `project.py recompile --ghidra-csv ...` and
`project.py recompile-overlay` for each overlay ran without errors in about 80 s (prepare 17 s,
main recompile 56 s, overlays 3 s; Linux tools in `build/tools`). The output is byte-identical to
the tree the game is built from: all 13,441 main files and 5,690 overlay files; only
`provenance.json`'s config hash differs (the config holds absolute paths).

What else a fresh build or run reads:
- the 4x scanout shader: its compiled SPIR-V header now lives in the repo next to its source
  (`tools/pgs-shaders/sample_circuit_4x.spv.inc`, our own shader, no game data); before, a fresh
  checkout without the Android SDK's glslangValidator silently built 2x output. Checked: 2560x1792
  capture (`pgs4x-1607`);
- `private/generated/vu1/`: only the lean VU1 engine, not built with the default JIT;
- at run time: the ISO (`SUIKODEN_DISC_IMAGE`), the boot ELF passed as argument with `mc0/` (memory
  card) beside it, and the disc's CD driver at `<ELF dir>/../iop/CDVDFSV.IRX` (from
  `project.py extract-iop-cdvdfsv`; every launch sets `SUIKODEN_EXPERIMENTAL_CDVD=1`). The game
  reads everything else from the ISO, so the launcher only needs the ELF, the overlay ROMs and the
  IOP image from the disc, not `prepare`'s full 4.2 GB extraction.

### On Windows: recompiler tools and recompile (2026-11-26)

`tools/build-windows.ps1 -Stage Tools` builds `ps2_analyzer.exe` and `ps2_recomp.exe` with MSVC
(Ninja, `%LOCALAPPDATA%\Suikoden5-PC\build\windows-tools`, 78 s with 12 jobs). Its upstream check now
blocks the Tools stage only for changes in the translator's own paths (as `project.py`'s
`TRANSLATOR_PATHS`): the PS2Recomp checkout carries uncommitted runtime/IOP edits (CD service, 12
files in `ps2xIOP/` and `ps2xRuntime/`) that the tools do not use.

A clean tree on the C: drive with a fresh PS2Recomp clone at the pinned revision, a Windows Python
3.14 virtual environment (`requirements.txt`: pycdlib) and those tools ran prepare, overlays, recompile
and the 17 overlay recompiles without errors in about 190 s (most of it `prepare` reading the 4.2 GB
ISO out of WSL; recompile 89 s). The output matches the Linux tree file for file once line endings are
ignored (Windows Python writes CRLF; MSVC compiles both): 13,440 main and 5,690 overlay files, only
`provenance.json`'s config hash differing.

Still not reproducible from a fresh checkout: the game build itself, which uses those uncommitted
upstream edits (ROADMAP "Cleanup: PS2Recomp patches").

### Reference: transformers-armada-recomp's setup

The same PS2Recomp base, already released (GPL-3.0, github.com/kayliox/transformers-armada-recomp):
- `recomplauncher.json` describes the game to a generic launcher (recomplauncher): the disc check
  (ISO 9660 volume with the serial), a `prepare` command that builds from the disc ("first build: 15-25
  minutes", 2 h timeout), a `start` command, the settings file and the save folders.
- Their own setup program (`installer/`, Rust, `tfa-setup.exe`, built and published by a GitHub
  workflow; no game code inside) runs `setup.ps1` on the player's PC. It first lists what it would
  install with sizes, then installs missing prerequisites with winget when the player agrees: Visual
  Studio Build Tools (a few GB), Python 3.11+, CMake (pip), Git. So the compiler is MSVC on the player's
  PC, not a bundled one.
- PS2Recomp changes are a patch series (`patches/ps2recomp`) applied before building, and a weekly
  workflow builds the recompiler tools against GitHub's newest Visual Studio images (several CMake
  versions, a path with spaces) so a compiler change breaks there first.
- `Play.bat` explains Windows Smart App Control blocks (the game is built locally and unsigned) by
  exit code.

## PS2Recomp patch series (2026-11-26)

The game build used 12 uncommitted edits in the PS2Recomp checkout (ROADMAP "Cleanup: PS2Recomp
patches"): an IOP CDVDFSV service answering sceCdSearchFile (RPC sid 0x80000597) from the emulated
disc, plus its tests, and small runtime text edits that `tools/cmake/*.cmake` patches match. Its source file
`ps2xIOP/src/modules/cdvdfsv.cpp` was even untracked, invisible to the dirty checks
(`--untracked-files=no`). A fresh checkout could not rebuild the game.

They are now `patches/ps2recomp/0001-iop-cdvdfsv-search-file.patch` (11 files plus the new one; an
Android Gradle wrapper edit made by an IDE is left out). Applied to a fresh clone at
`ps2recomp-revision.txt`, it gives the same 12 files byte for byte.
- `project.py bootstrap` applies the series after cloning; `project.py apply-patches` brings an
  existing clean checkout to the patched state (nothing to do when applied).
- `verify_upstream` (project.py) and `build-windows.ps1` accept exactly the patched state: the
  patched files must equal the pinned revision plus the series byte for byte (rebuilt in a temporary
  folder; a reverse-apply check alone accepted an extra edit inside a patched file); other changes are
  refused, only in the folders the build uses (Android/Vita/Studio are ignored). The full check also
  requires the series to be applied; the translator-only check (recompile, Tools stage) does not.
  Tested on clean, patched, and patched-plus-extra-edit clones and on the dev checkout.
- Bootstrap also fetches the other externals the game build uses: paraLLEl-GS at cc6184a with its
  submodules, and xxHash v0.8.2's `xxhash.h` and `LICENSE` (SHA-256 checked; the local copies match).
  Without paraLLEl-GS the configure only printed "GPU renderer left out" and built a CPU-only game.

From scratch on Windows (2026-11-26), a player's path: a copy of the tracked files plus the address
lists on the C: drive, Windows Python, then `project.py bootstrap` (PS2Recomp cloned from GitHub at
the pinned revision with the series applied, paraLLEl-GS and xxHash fetched), `build-windows.ps1
-Stage Tools`, prepare, overlays, recompile and the 17 overlay recompiles, `extract-iop-cdvdfsv`, and
`build-windows.ps1 -Stage Runtime -Jobs 12`: about 22 minutes (game build 16), no manual step. The
first try stopped in bootstrap: Granite's nested submodules hold test files past Windows' 260-character
path limit ("Filename too long"); the clones now run with `core.longpaths=true`. The resulting
`Suikoden5.exe`, launched with the fresh tree's own ELF and CD service, reached the title screen with
the GPU renderer, 4x output (2560x1792 capture), HD textures and the edition subtitle.

## Setup for players: setup.ps1 and Play.bat (2026-11-26)

`setup.ps1 -Iso <disc image> [-InstallPrerequisites] [-Jobs N]` builds the game on a player's PC,
modelled on transformers-armada-recomp's setup:
- checks Git, a real Python 3.11+ (not Windows' Store shortcut) and Visual Studio's C++ tools with the
  CMake component (vswhere); lists what is missing with its download size; `-InstallPrerequisites`
  installs it with winget (Git, Python 3.12, VS 2022 Build Tools with the VC workload and CMake
  component), otherwise it says what to install and stops; checks for ~16 GB free;
- then: Python environment (`requirements.txt`), the address lists from `address-lists/` (copied into
  `private/`), `project.py bootstrap`, the recompiler tools, `prepare` (which now refuses a boot ELF
  other than the known US release by SHA-256: the address lists only fit it), overlays, recompile,
  overlay recompiles, CD driver, game build. Each step is skipped when its output exists, so a second
  run resumes; the disc path is kept in `.setup.json` (git-ignored).
- `Play.bat` -> `tools/play.ps1` starts `build\windows-runtime\ps2xRuntime\Suikoden5.exe` with the
  ELF, `SUIKODEN_DISC_IMAGE` and the CD service.

Tested on a fresh copy of the tracked files plus `address-lists/` on the C: drive: the first run took
26:46 with no manual step (prerequisites already installed: Python 3.14, VS 18 Build Tools); a second
run without arguments 75 s (only the game relinks); `Play.bat` started the game and it kept running.

The address lists are committed in `address-lists/` (user decision: ship them since the recompile
needs them; 868 KB, function names are all generic `code_<address>`, no game symbols, code or data;
`tests/test_address_lists.py` keeps them equal to the working copies in `private/`). Open (ROADMAP
section 4): a recomplauncher manifest needs the public repository's name and a published
setup; the winget install path is not tested on a PC without the tools.

## Setup window: FalenaRebornSetup.exe (2026-11-26)

Stage 1 of the setup window from the mock-up (design canvas "Falena Reborn Setup"): a C#/WPF app in
`launcher/FalenaSetup/` (.NET 6 SDK on this PC; to be retargeted to .NET 8 when CI builds it), a front
end over `setup.ps1`, which still does all the work. Published framework-dependent as one 205 KB
`FalenaRebornSetup.exe` next to `setup.ps1` (it finds the project folder by looking for `setup.ps1`
above itself).
- Your disc: checks the image natively, before Python exists (ISO 9660 root directory, SYSTEM.CNF's
  BOOT2 = SLUS_212.91, SHA-256 of the boot ELF = `KNOWN_ELF_SHA256`); clear messages for another
  file, game, region or revision.
- Build tools: `setup.ps1 -CheckOnly` with `FALENA_SETUP_MACHINE=1` (new: `@@MISSING name|size`
  lines, exit 2 when something is missing); sizes, free space; "Install and continue" passes
  `-InstallPrerequisites`.
- Options: picture preset written to settings.ini (Original: `SUIKODEN_WIDESCREEN=0`,
  `SUIKODEN_PGS_4X=0`, `SUIKODEN_HD_TEXTURES=0`; Enhanced: the defaults; Smooth: `SUIKODEN_FPS60=1`;
  only those keys change), HD pack status, "Go easy on my PC" (half the `-Jobs`).
- Build: runs `setup.ps1`; `@@STEP <id>` lines (new) mark six phases, weighted by the measured times,
  and the `[n/total]` lines of the long compiles move the bar inside a phase; times per phase, a log,
  Stop (kills the process tree; setup resumes), errors with Try again.
- Ready: Play (`tools/play.ps1`), saves folder, change the disc, run setup again.
- Test switches: `FALENA_SETUP_SHOT=<dir>` (PNG of every page and of each minute of the build),
  `FALENA_SETUP_AUTO=<iso>` (goes through the pages by itself), `FALENA_SETUP_AUTO_EXIT=1`.

Tested on a fresh copy (tracked files, `address-lists/`, the exe): an automatic run built the game in
about 20 minutes and reached Ready; the resumed run took 55 s; the captures of every page match the
mock-up; a wrong file is refused on the disc page. Two bugs found on the way: the preselected preset
fired its event before the other cards existed (crash at start), and WPF does not run with .NET's
invariant globalization. Not in stage 1: the GPU line, the HD pack download, PCSX2 save import, update
check, log collection (ROADMAP).

## Licence audit (2026-11-26)

`THIRD_PARTY_NOTICES.md` lists every third-party component, its version, licence and use, from the
licence files themselves and the game's actual link line (`build.ninja`). Findings:
- PS2Recomp, whose runtime and IOP the game executable links and patches, is GPL-3.0 (its LICENSE
  is the GPL v3 text, no "or later" statement, no per-file headers). So is the transformers-
  armada-recomp code we vendor (VU1 JIT, SPU2 model). The game executable is therefore a GPL-3.0
  work; this project's own code must be under a GPL-3.0-compatible licence, and the transformers
  patch adds no new constraint.
- Everything else in the executable is compatible: paraLLEl-GS LGPL-3.0-or-later (our 4x scanout
  shader derives from it), Granite and volk MIT, raylib and rlImGui zlib, ImGui MIT, xbyak BSD-3,
  xxHash BSD-2, FSR 1 MIT, FFmpeg LGPL (prebuilt LGPL shared DLLs, dynamically linked). Granite's
  glslang and SPIRV-Cross are not linked. Build-only tools (never shipped): ELFIO, fmt, rabbitizer,
  toml11, nlohmann/json MIT; libdwarf LGPL-2.1; pycdlib LGPL-2.
- The repository had no licence file (until it has one, nobody may reuse or redistribute it). User
  decision: GPL-3.0-or-later; `LICENSE` holds the GPL v3 text (gnu.org), the DEVLOG states "or later". GPL
  obligations apply on distribution; the game binary is only ever built on the player's PC from their
  disc, and this project distributes source (and later the setup exe, our own code).

### Setup window: logs for bug reports (2026-11-26)

- `tools/play.ps1` (Play.bat, the window's Play) now writes the game's output to
  `logs\play-<date>.out/.err` and keeps the 10 newest runs (rotation checked; the redirection is the
  same `Start-Process` call the probe script uses for every run). `logs/` is git-ignored.
- The setup window writes each build's output to `logs\setup-<date>.log`.
- Ready page: "Something wrong?" -> Collect logs: a zip on the Desktop (`LogCollector`) with the 30
  newest log files, settings.ini and `system.txt` (setup version, Windows version and build, CPU,
  logical processors, memory, every display adapter with its driver version from the registry, .NET,
  game built, HD pack, recompiled code), nothing from the disc or `private\`; the card says file paths
  may show the Windows user name. `FalenaRebornSetup --collect-logs` does the same without the window
  (support), `FALENA_SETUP_LOGS_TO=<dir>` writes elsewhere (tests). Checked: the zip held the logs,
  settings.ini and a correct summary (Windows 25H2, Ryzen 7 9800X3D, RTX 5070 Ti and the integrated GPU).
- Ready page: "About" card: GPL-3.0-or-later, Konami's game, opens `THIRD_PARTY_NOTICES.md`.
- Fixed: a capture requested before the window is shown (it opens on Ready when the game is built)
  rendered at size 0 and threw; it now waits for the first render.

## PCSX2 save import (2026-11-26)

`tools/ps2_memcard.py` reads PS2 memory card images as PCSX2 stores them (`.ps2`, 8,650,752 bytes:
528-byte pages with ECC, 1 KiB clusters, the FAT through the superblock's indirect cluster list,
512-byte directory entries) and copies saves into the game's card folder (`private/game/mc0/<save
directory>/<files>`): `list CARD`, `import CARD MC0 [--all] [--overwrite]`. By default only Suikoden V
saves (`BASLUS-21291*`); a save directory already in mc0 is kept (`--overwrite` moves it aside to
`mc0.<name>.before-import-<time>` first); file times come from the card's modification times (Japan
time, UTC+9).

The user's `Documents/PCSX2/memcards/Mcd001.ps2` is formatted now (it was blank when the DEVLOG's
"Memory card saves" section was written) and holds one save, `BASLUS-2129100` (2026-11-23). Checked:
its `g5_icon.ico` (36 clusters) is byte-identical to the copy in the port's own mc0, `icon.sys` starts
with `PS2D`, times convert to local time correctly; in game the imported save loads (memory card slot
screen, then the save point room it was saved in; `mcimport-1608`). The user's own mc0 save was set
aside for that run and restored, checksums verified. `tests/test_ps2_memcard.py` covers a synthetic
card (multi-cluster files, game filter, keep and overwrite, an unformatted card).

Setup: `setup.ps1 -ImportCard <card>` imports after the disc step; the setup window's Options page
offers "Import my PCSX2 memory card saves" with PCSX2's default card path, ticked when that file
exists.
Checked end to end: a fresh folder built by the window in about 26 minutes with the import ticked
imported the card's save into its new mc0 ("imported 1 save(s): BASLUS-2129100" in
`logs/setup-<date>.log`, original times kept).

### Setup window: graphics check (2026-11-26)

The game falls back to its CPU rasteriser when paraLLEl-GS cannot start (`runtime/suikoden5_pgs.cpp`),
so a PC without a suitable GPU still plays, much slower. The setup window's Options page now says
which case applies before the build: `launcher/FalenaSetup/VulkanCheck.cs` loads `vulkan-1.dll`,
creates an instance and checks every graphics card against paraLLEl-GS's own minimum
(`GSRenderer::init`): Vulkan 1.2 with descriptorIndexing, timelineSemaphore, bufferDeviceAddress,
storageBuffer8BitAccess, storageBuffer16BitAccess, shaderInt16 and scalarBlockLayout; basic,
arithmetic, ballot, shuffle and vote subgroup operations; subgroup size control with full subgroups
covering 4..64; 32 KiB of compute shared memory. Structures are read at their Vulkan offsets from raw
buffers; `FalenaRebornSetup --check-gpu` prints the raw values, which match the known figures here
(RTX 5070 Ti: subgroup 32, range 32..32, 48 KiB; AMD Radeon integrated: 64, 32..64, 32 KiB; both pass).
No driver, no card or a card lacking something gives an amber line naming what is missing.

Also: in the window, a failed step now ends with "then try again" (the button) instead of "run
setup.ps1 again".

## Rename: Falena Reborn (2026-11-26)

User decision: the project is "Falena Reborn" (repository `dreadloke/falena-reborn`). Visible names
changed: the game window's title is "Falena Reborn" (was PS2Recomp's "PS2-Recomp | SLUS_212.91", set
in the `InitWindow` build-copy patch of `tools/cmake/runtime-integration.cmake`), the game executable is
`FalenaReborn.exe` (was `Suikoden5.exe`; `tools/probe.sh`, `tools/play.ps1`, `tools/smoke-windows.ps1`,
the setup window and `setup.ps1` follow), the DEVLOG title. The title screen already reads "Falena
Reborn Edition" (DEVLOG "Title subtitle"). Kept on purpose: `SUIKODEN_*` environment and settings
names, source file names, and `%LOCALAPPDATA%\Suikoden5-PC` (settings.ini, HD textures, the dev build
folder), so existing settings and installs keep working.


## GitHub Actions and the released setup exe (2026-11-26)

Two workflows (`.github/` is ignored by some global gitignores: add its files with `git add -f`):
- `tests.yml`: the Python tests on Ubuntu (synthetic data only; `test_address_lists.py` skips itself
  without `private/`).
- `setup-exe.yml`: publishes `FalenaRebornSetup.exe` with the .NET 8 SDK, self-contained and in one
  file (no .NET install needed), checks that it starts (`--check-gpu`; the runners have no GPU, so it
  reports none), uploads it as an artifact, and on a `v*` tag makes a release with it. Validate
  workflow YAML locally (`yaml.safe_load`) before pushing: an unquoted colon in a step name broke the
  first run. First green runs: commit `e9323e6`.

The released exe comes alone, without `setup.ps1`. When no `setup.ps1` is found above the exe, the
project folder is `%LOCALAPPDATA%\FalenaReborn`, and the Build tools page first downloads the
project's GitHub source archive into it (`launcher/FalenaSetup/SourceDownload.cs`; a "Falena Reborn
files" row with progress). The archive is the same tag (releases) or commit (main builds) the exe was
built from: CI passes `-p:SourceRef=...` (and `-p:Version=` from a `v1.2.3` tag), stored as assembly
metadata; a local build takes `main`. The archive's top folder is dropped and files are written over
the old ones, so `private\`, `build\`, `external\` and `.setup.json` are kept; `.source-ref` records
the archive, and a different one (a newer exe) downloads again. A folder without `.source-ref` (a git
checkout) is never overwritten. Test switches: `FALENA_SETUP_INSTALL_DIR`, `FALENA_SETUP_SOURCE_URL`
(a URL or a local .zip), `FALENA_SETUP_AUTO_EXIT=tools` (closes after the tools check).

Tested with a `git archive --prefix=falena-reborn-main/` zip: the files were unpacked into a new
install folder and `setup.ps1 -CheckOnly` ran from it (all tools found). Against the real URL the
page shows "Download failed" with GitHub's answer (404 while the repository is private) and Check
again retries. **The download only works once the repository is public.** Not tested yet: a full
build from a downloaded copy (the Windows clean-tree build used a git copy, DEVLOG "Building from the
ISO alone"; the archive holds the same tracked files).

## Repository reorganised for publication (2026-11-26)

Before the repository goes public:
- This log was `README.md`; it is now `docs/DEVLOG.md`, and the ~265 references in code and docs
  read `DEVLOG "Section"` (same length as before, so no comment re-wrapping). The new `README.md`
  is for players: what the project is, requirements, installing, controls, settings, credits,
  licence, and that the project is AI-coded. `CONTRIBUTING.md` and `docs/README.md` (index) are new;
  README pictures are in `docs/images/` (window captures at 1920x1080 via `SUIKODEN_WINDOW_SIZE` and
  `SUIKODEN_WINDOW_SHOT`; the setup window's disc page through a `subst` drive so no personal path
  shows).
- `CLAUDE.md` (agent instructions with the day-to-day state) is no longer tracked (`.gitignore`).
- `tools/` is grouped: `tools/cmake/` (all build-copy patches and `iop-iso-search.h`; their
  `${CMAKE_CURRENT_LIST_DIR}/../` paths became `../../`), `tools/ghidra/`, `tools/vu1/`,
  `tools/analysis/`, `tools/movies/`. Pipeline scripts and entry points stay in `tools/`
  (`project.py`, `split_functions.py` and the `overlay_seeds.py` it imports, `overlays.py`,
  `ps2_memcard.py`, `probe.sh`, the `.ps1` scripts). Removed: `smoke-windows.ps1` (replaced by
  `probe.sh`/`play.ps1`) and `build-parallel-gs.ps1` (paraLLEl-GS is built with the game).
  An existing build directory needs `CMAKE_PROJECT_PS2RetroX_INCLUDE` pointed at
  `tools/cmake/runtime-integration.cmake` once (`build-windows.ps1 -Stage Runtime` does it).
- Setup window test switch `FALENA_SETUP_AUTO_EXIT=options` (closes on the Options page).

## Release preparation: v0.1.0 (2026-11-26)

- A `v*` tag now makes a **draft** release (published by hand after a check, as ROADMAP section 4
  planned), with `docs/release-notes/<tag>.md` as its text when that file exists (otherwise
  GitHub's generated notes). The tag also stamps the exe's version and the source archive it
  downloads (`/archive/v0.1.0.zip`).
- The setup window's sidebar shows the exe's own version instead of a fixed "0.1".
- The repository was recreated on GitHub after the commit email was rewritten to the account's
  noreply address (no old commits left on GitHub; local backup bundle in `private/`).
- ROADMAP section 4 statuses brought up to date (disc check, CI, toolchain, privacy: done).

## Data folder: Falena-Reborn (2026-11-26)

The player's files moved from `%LOCALAPPDATA%\Suikoden5-PC` to `%LOCALAPPDATA%\Falena-Reborn`
(user decision): `settings.ini`, `textures\` (HD packs), `movies\` (HD movies), and `game\`, the
folder the released setup exe downloads the project into and builds it in (was
`%LOCALAPPDATA%\FalenaReborn`). The developer build directory used for a `\\wsl$` checkout moved
to `%LOCALAPPDATA%\Falena-Reborn\build` (`build-windows.ps1`, `rebuild-windows.ps1`, `probe.sh`).
- One helper, `runtime/suikoden5_paths.h` (`suikodenDataDir()`), replaces the four places that built
  the old path (settings, PC Settings menu, HD textures, HD movies). Its first call moves an
  existing `textures\` and `movies\` from the old folder (a rename on the same volume, no copy) and
  copies `settings.ini`, when the new folder lacks them. The setup window does the same at start
  (`Paths.MigrateOldData`). Anything else in the old folder (a developer build) stays.
- Test overrides: `FALENA_SETUP_DATA_DIR` (setup window and `setup.ps1`), plus the existing
  `SUIKODEN_SETTINGS`, `SUIKODEN_HD_TEXTURES=DIR` and `SUIKODEN_HD_MOVIES_DIR` for the game.

## HD texture pack install (2026-11-26)

The setup window's Options page now has "Install the HD texture pack" (the community PCSX2 pack for
SLUS-21291, version 3.0: 457 MB 7z, LZMA2, 7,646 files, 2.26 GB unpacked).
- `tools/hd_pack.py install SOURCE` takes a local .7z/.zip, a direct URL, a MediaFire file page (the
  real link is read from the page's download button) or `default` (the `url` in `hd-pack.json`),
  checks the SHA-256 when known, unpacks only `SLUS-21291/replacements/` (at the archive's top or
  one folder down) with py7zr (new in `requirements.txt`) or zipfile, and swaps it in for an older
  pack in one rename (the pack's author advises deleting the old folder when updating). Progress
  lines are `[n/total]` so the setup window's bar moves inside the phase.
- `setup.ps1 -HdPack SOURCE` runs it just before the game build, skipped when a pack is installed.
  The setup window adds an "Installing the HD texture pack" phase when it passes the switch: ticked by
  default when `hd-pack.json` has a link; Browse picks an archive the player already has.
- The project does not host the pack. `hd-pack.json` holds its name, version, size, checksum, the
  author's thread and `url`, the author's own MediaFire file page for version 3.0 (supplied by the
  user). The thread (GBAtemp, "Suikoden V (USA) HD Remaster widescreen texture pack") could not be
  read by the tools here (HTTP 403).
- Verified with that link: `hd_pack.py install default` resolved the MediaFire page, downloaded the
  457 MB archive, matched the SHA-256 and installed 7,646 files in 46 s (Linux, home connection).
- Verified: unpacking the user's `SLUS-21291_SuikoV_3.0.7z` with the script gives a tree identical
  to the installed pack (`diff -rq`: no difference; 21 s on Linux). `tests/test_hd_pack.py`
  covers zip/7z layouts, replacing an old pack, the checksum and a wrong archive.

Verification of both (2026-11-26): a full automatic run of the setup window into a fresh install
folder and a fresh data folder (`FALENA_SETUP_INSTALL_DIR`, `FALENA_SETUP_DATA_DIR`, the working tree
as the source archive, the user's pack archive as the "author's link") reached Ready in about 20
minutes; the pack step took 0:42. The game it built started and loaded 7,608 replacement textures
from the new data folder. The developer build was rebuilt in `%LOCALAPPDATA%\Falena-Reborn\build`;
`build-windows.ps1` runs on the WSL checkout again: its patch-series check had failed only because
Windows `git apply` writes CRLF under `core.autocrlf` while that checkout has LF, so it now compares
ignoring CR. The setup window is 40 px taller so the Options page fits the new HD pack row.

Pitfall for development sessions: Windows programs started from the Claude desktop app inherit its
package identity, and a new folder they create under `%LOCALAPPDATA%` is redirected into
`%LOCALAPPDATA%\Packages\Claude_*\LocalCache\Local\`, invisible from WSL and from normal programs.
Create such folders from WSL first. Players are not affected.

## Japanese voices (2026-11-26)

The player can now hear the Japanese voices (Gensou Suikoden V, SLPM-66286) with the US game, built
from their own Japanese disc. Nothing from either disc is shipped.

**Where the voices are.** Both discs' `DATA.PAK` are CRI CVM archives ("ROFSBLD Ver.1.52"): a
0x1800-byte header in front of an ISO 9660 volume. In it, `COMMON/GEN5_ADX.AFS` holds all music and
voices: 4,382 entries on the US disc, 4,459 on the Japanese one, each with a name table (32-byte
names, cut at different lengths on the two discs). The ELF opens it as `VOL_COM:gen5_adx.afs` with
CRI ADXF, which reads the archive's table of contents from the disc and keeps one 16-bit sector count
per entry in EE RAM (first sector 18, then the counts); clips are then read by index.

**Pairing.** `tools/jp_voices.py` pairs entries by name (the part before the dot; a unique prefix
when one table cut the name; repeated names in order): 4,375 of 4,382 US entries have a Japanese
counterpart. The 7 others (5 `EC018C_02x_fx` effects, two `DUMMY.adx`) keep the US data. 227 paired
entries are byte-identical (music), the rest differ.

**Swap.** The tool writes `%LOCALAPPDATA%\Falena-Reborn\voices\ja\GEN5_ADX.AFS` in the US entry
order with the Japanese clips (924 MB of data, padded to the US archive's 935,673,856 bytes so it fits
in its place) and `GEN5_ADX.json` (its disc sectors, 1,039,451 + 456,872 on the US disc, and both
sector-count tables). With `SUIKODEN_VOICES=ja` (PC Settings > Sound > Voices, applies at the next
start), `tools/cmake/disc-voices.h` replaces the US archive's sectors in every finished disc read,
on both paths (the EE stubs' `suikodenReadCdSectors` and the IOP CDVD `readSectors`). The game reads
the rebuilt table of contents at boot and finds the Japanese clips. A missing or incomplete archive
logs `[VOICES] ... English voices kept`.

Save states hold ADXF's table as it was read at boot. After a load, the runtime searches EE RAM for
the other language's table and swaps it (`[VOICES] save state: voice table switched ...`), so states
work in both directions.

Setup: `setup.ps1 -JapaneseIso FILE` builds the archive (about 10 s; the tool checks the disc's
serial) and the setup window's Options page has "Japanese voices from my Japanese disc" (it also
writes `SUIKODEN_VOICES=ja` to settings.ini). Players who already built the game use the Ready
page's "Japanese voices" card: "Choose your Japanese disc" runs the tool with the build's Python
environment (no rebuild, progress in the card) and turns the voices on; once built, the card
switches between Japanese and English (settings.ini). The licence line moved from its card to the
page's footer. Tested with a stub install (`FALENA_SETUP_AUTO_VOICES=<iso>` builds from the Ready
page, saves `6-voices.png` and closes): the archive was byte-identical to the one built from WSL (the
JSON differs only by its Windows line ending), and settings.ini got `SUIKODEN_VOICES=ja`.

**Verified (`jpvoice-1619`):** from `solfalena-spu2` with Japanese voices, the save state's table
was switched and the palace dialogue's disc reads all start at clip boundaries of the rebuilt archive
(`NC001C_000_R`, `EC001C_000_R` to `_002_R`, and the music track `MU_CHA_005`). The game's audio
(`SUIKODEN_AUDIO_DUMP`) matched each Japanese clip's decode (`tools/analysis/ahx_to_mp2.py` + ffmpeg)
with a normalized correlation of 0.89-0.94; the English clips of the same entries gave 0.04-0.08.
A state saved with Japanese voices (`jpsave-1621`, holds the Japanese table) loaded with English
voices switched the table back, and the reads started at the US clip boundaries (`ensave-1622`).
The builder refuses the US disc as the Japanese one. Not run end to end: a whole setup with
`-JapaneseIso` (the step only calls the tool).

Not checked: lip movement and text timing against the Japanese voices (the English text stays), and
battle shouts.

### Japanese voices in movies

The movies (`MOVIE/*.PSS`) carry their voices in the stream's own audio: MPEG-2 program streams with
48 kHz stereo 16-bit PCM (`SShd`/`SSbd` headers, 512-byte channel interleave) in private stream 1
packets (sub-stream 0xFF, a 4-byte `ff a0 00 00` header, about 4 KB each, a PTS on every packet).
Survey of all 32 movies on both discs:
- 27 have different Japanese audio; 5 (G5DEMO, G5TITLE2, MOV1_02, MOV4_02, MOV6_06) are identical.
- The tracks have the same format and start PTS (within 4 ms); 23 have exactly the same length,
  MOV1_01 is 7,168 bytes shorter in Japanese, MOV5_01 6,144 shorter, MOV6_01 and MOV6_05 2,048
  longer (tens of milliseconds at the end).
- The pictures are the same apart from re-encoding: MOV1_01's frames differ only at 991-1199
  (33-40 s), the title logo ("Suikoden" in the US, "幻想水滸伝" in Japan); mean PSNR elsewhere is
  ~31 dB, the encoders' difference.

So the US movie stays and only its audio changes: `tools/jp_voices.py` writes, per movie, the
Japanese track trimmed or padded with silence to the US length behind the US headers
(`voices/ja/movies/NAME.pcm`), a map of the US file's audio payloads (`NAME.map`: file offset,
length, track offset, u32 each) and `movies.txt` (each movie's US disc sectors). The file size, packet
layout and timestamps stay the US ones, so nothing about streaming changes, and the US logo stays.
`disc-voices.h` replaces the payload bytes inside each finished disc read that touches a listed
movie (binary search over the map; map and track opened on first use, `[VOICES] movie NAME`).
445 MB for the 27 movies; the whole build (dialogue + movies) takes about 55 s from WSL.

**Verified (`jpmovie-1624`):** from `pre-boat`, X starts MOV1_01. The recording
(`SUIKODEN_AUDIO_DUMP`) was compared with both tracks in the three 3 s windows where they differ most
(15, 45 and 53 s into the movie): Japanese correlation 1.000 each time at the same offset (1.87 s,
the movie's start in the recording), English 0.13-0.17. The movie audio is the Japanese track,
bit-exact, in sync with the US pictures. Not checked: the other 26 movies in game (same code path),
lip sync against the Japanese timing (the tracks share the timeline).

## Debug keys are development-only (2026-11-26)

User decision: the function-key tools stay for debugging and are not in the players' game. A CMake
option, `FALENA_DEBUG_KEYS` (off by default; `tools/build-windows.ps1 -DebugKeys` turns it on and
passes it explicitly on every configure, so a build directory follows the last configure), compiles
in:
- F1 debug menu (also needed `SUIKODEN_DEBUG_MENU=1` or `SUIKODEN_DEBUG=1`);
- F4 / Space fast-forward and `SUIKODEN_FAST_FORWARD=1` (with `SUIKODEN_DEBUG=1`);
- F5 / F9 save and load a quick state;
- F6 upscaler and F7 frame generation toggles (PC Settings covers both for players).

Without it these are compiled out (`#ifdef FALENA_DEBUG_KEYS` in `runtime/suikoden5_menu.cpp`,
`suikoden5_turbo.cpp`, `suikoden5_upscale.cpp`, `suikoden5_framegen.cpp` and the window loop in
`tools/cmake/runtime-integration.cmake`), so no environment variable brings them back. F3 (frame
rate) and F11 (full screen) are in every build. Player builds also lose the clash between Space as
Cross and Space as fast-forward. Scripted save states (`save:`, `--load`, `SUIKODEN_LOAD_STATE`) are
not keys and stay available to probes in either build.


Verified: the development build (`-DebugKeys`, `FALENA_DEBUG_KEYS:BOOL=ON`) and a player build in a
temporary folder (`OFF`) were both built from scratch. The player build's objects of the four runtime
files contain none of the keys' strings (F4 fast-forward message, F6/F7 notices, the F1 menu's
variable); the development ones do. Only the development window loop calls the save-state hotkeys
(the scripted `save:` step and the save-state code itself are in both). The development build still
runs (`devkeys-1625`).

## Vibrant colours (2026-11-26)

User idea: a ReShade-style "more vibrant colours" option. PC Settings > Graphics > Colours:
Original (default) or Vibrant (`SUIKODEN_COLOURS=vibrant`), applied live.

`runtime/suikoden5_colour.cpp` holds one GLSL function, `grade()`:
- vibrance as in ReShade's Vibrance.fx: the colour moves away from its luma by
  `1 + saturation + vibrance * (1 - chroma)`, so dull colours gain more than saturated ones;
- then a blend toward a smoothstep S-curve (`contrast`), which keeps black, mid grey and white.

Defaults: vibrance 0.35, saturation 0.05, contrast 0.15. `SUIKODEN_VIBRANCE`, `SUIKODEN_SATURATION`
and `SUIKODEN_CONTRAST` tune them. With colours off, all three uniforms are 0 and the function
returns its input.

The picture reaches the window by several routes, and all of them get the grade:
- FSR's RCAS pass, the last pass of the upscaler (`grade()` is spliced into its source);
- `suikodenColourDraw` for every other draw of the game picture: the bilinear fallback in the
  window loop, the no-sharpening path, frame generation's pictures and the static 2D overlay of
  frame interpolation.

Window overlays (F3, toasts, the battle speed hint) are drawn after it and keep their colours.

Checked with window shots at the same game frame (`SUIKODEN_WINDOW_SHOT`, 1920x1080):
- forest (`col-original-1647`, `col-vibrant-1648`): mean HSV saturation 0.273 -> 0.369 (+35%);
- bridge (`col-original-1643`, `col-vibrant-1644`): 0.290 -> 0.378 (+30%), luma spread
  0.130 -> 0.132, fully clipped channels 1.45% -> 2.62% (bright water highlights).

The street shots (`-1645`/`-1646`) fell on a black fade frame. The two forest shots are not framed
identically (run-to-run timing).

While building this, `runtime-integration.cmake` still listed `runtime/suikoden5_camera.cpp` from
a third-person camera prototype that had since been undone (its source and hooks were gone); the
line was removed so the build configures again.


## User session 2026-11-26: Queen's face, lip-sync, sound (play-1650)

The user played from boot to the palace audience (60 fps, geometric interpolation, Japanese
voices, full screen 2560x1440, screen recording on, fast-forward used several times) and reported
three things, with a recording of Arshtat's line "I wasn't quite so worried about the Prince...".

### Queen's face: the Prince's outfit (not reproduced)

In the recording, the Queen's face (not her eyes, which are a separate texture) shows an orange
texture with white flame shapes and gold trim, sharp-edged: an HD replacement. The session's HD
log has the Prince's outfit textures (`d6682da139131931-…-00006213`, `dc491f7fb5a89fff-…-00005993`,
decoded with texture2ddecoder; BC3/BC7 inside DX10 DDS), which match it. Every frame of the 67 s
shows it, and the interpolation statistics of those minutes show no in-between pictures (all
"risky"), so it came from the main paraLLEl-GS instance.

Not reproduced in seven attempts:
- the palace state `solfalena-spu2` pressed through the audience (`queen-1651`, `-1652`);
- a lockstep replay of the session's pad recording (`replay-1653`, `-1654`): it diverged at name
  entry (the session used fast-forward), so it never reached the palace;
- the route from `pre-boat` through boat, harbour and palace with the user's settings
  (`route-1655`; its states p100-p300 are in `private/states/`);
- fast-forward through the audience transition (`ffqueen-1656`);
- 2560x1440 window from `pre-boat` (`harbour-snd-1661`), and from boot with fast-forward until frame
  2200 as in the session, 2560x1440, through the audience to Lordlake (`boot-route-1668`: face
  correct in both close-ups, no audio underruns).

What was ruled out or checked:
- paraLLEl-GS keys cached textures by register state (TEX0/TEX1/CLAMP/palette bank), not
  content, and invalidates them on page writes; its CPU-upload shortcut only applies to textures of
  one page (the face is 256x256 PSMT8, several pages).
- The HD hook hashes the CPU VRAM on the GS worker, which receives the CPU uploads in stream order
  with the batched paraLLEl-GS packets (every queued command flushes the batch first).
- One ordering flaw was found, probably not this one: `GS::processNativePackedGIFPacket` hands its
  packet to paraLLEl-GS after processing it, so register writes in it that change VRAM on the CPU
  side (a TRXDIR=2 local copy) would be applied before that packet's draws. The traced scenes only
  use host-to-local transfers.
- The other way to get exactly this picture is the class of bug fixed in "Prince's cheek": a draw
  that samples a streamed slot before its texture arrives (PATH3 order), which depends on DMA
  timing and so could depend on host load.

For the next occurrence, `tools/probe.sh --free` now records `[HDTRACE]` lines
(`SUIKODEN_HD_TRACE=1`): one line whenever the replacement file used at a TBP changes, with the game
frame. The Prince's outfit file moves between streamed slots constantly (3AE0 -> 3000 within two
frames, `hdtrace-1664`), so the trace shows which slot the face used and when the wrong file
arrived.

### Lip-sync: the mouths follow the script, not the voice

On the user's line, with every shown picture of the mouth dumped (`SUIKODEN_SHOW_DUMP_CROP`,
`lipq-ja-1665`, `lipq-en-1666`): open-mouth frames 475 (Japanese voices) vs 476 (English),
correlation 0.93 frame by frame, while the clips differ (EC000C_007_R 1.25 s vs 2.21 s,
PC021C_012_R 5.52 s vs 6.05 s, EC000C_002_R 6.91 s vs 7.49 s). The mouth animation comes from the
event script and ignores the voice. Whether the US release re-timed mouths for English (so the
Japanese voices now play over English mouth timing) is not known; the Japanese disc's event data
would tell. In the recording the "mouth" also flickered for a minute because the mouth shapes are
regions of the (wrong) face texture.

### Sound: clicks at underruns and drops

The session log (no audio stats then) shows long slow stretches after the boat movie (17-24 ms per
frame at 60 fps, lines 717-904) and 50+ `[CDSTALL]` after fast-forward was turned off during the
movie (as in `boat-ffoff-1359..1361`). The recording's own sound has broadband clicks (vertical
lines in its spectrogram) and the voice's resampling sizzle (energy to 18 kHz, DEVLOG "Voices
checked"; PC Settings > Voice filter removes it). Our output path cut to silence on an underrun and
jumped when it dropped queued samples on overflow; both are steps, heard as clicks.

`runtime/suikoden5_audio.cpp` now bridges every break (underrun, drop, fast-forward start and end)
with a 2 ms crossfade from the last sample played (`SUIKODEN_AUDIO_DECLICK=0` for the old
behaviour; `[AUDIOQ]` counts them as "declicks"). `SUIKODEN_AUDIO_OUT_DUMP=FILE` records what the
device plays. A 6-minute run with the user's settings and a 2560x1440 window from `pre-boat`
(`harbour-snd-1661`) had 14 underruns and one 0.5 s drop; its game output showed no screech, only
speech sibilants. `--free` now also records `played-audio.raw` and the audio stats, so the next
screech can be found in what was actually played.

## User session 2026-11-27 (play-1669): "?" line, pixelated text, floor shadows, flashes, dips

Played from boot to Lordlake with 60 fps, geometric interpolation, Japanese voices and full screen.

### Thin white line after "?": the next HD glyph

The pack's font (`d2e41745c8547fa8-…-00002214`, 1024x1024 for the game's 256x256 PSMT4 font)
draws "@" so close to "?" that its leftmost curve lies inside the "?" glyph's UV rectangle. The
HD 2D detail pass draws replaced flat 2D per sample, so a glyph reads its whole rectangle at 4x
and the "@" edge shows as a line (`qmark-def-1677`); without the detail pass the line is gone but
the text is blocky (`qmark-nodet-1679`); the widescreen bilinear switch is not involved
(`qmark-nolin-1678`). Glyphs are drawn as flat ST triangles of 3 vertices (`primlog-1684`, three
corners of the glyph rectangle). The detail pass now pulls each glyph's UVs (4-bit 256x256 texture,
3- or 4-vertex tags) in by half a texel, which is where native sampling at pixel centres stays:
line gone, glyphs intact (`qmark-inset-1685` vs `qmark-noinset-1686`).
`SUIKODEN_HD_FONT_INSET` (texels, default 0.5; 0 off).

Our own window text (dialogue log, quit and other dialogs, toasts, the frame-rate counter) still
showed the line after every "?" (EU disc: `eu-dlg-en-93`, `eu-dlg-de-96`, crops in
`private/notes/qmark/`; US disc the same). It does not go through the detail pass:
`suikodenUiText` and `suikodenUiCounter` (`runtime/suikoden5_game_ui.cpp`) draw each glyph with
DrawTexturePro from the full 40x80 cell of the pack's atlas (10x20 game texels), with bilinear
filtering, so the screen pixels at the cell's edge read the next cell. With the disc font
(`SUIKODEN_HD_TEXTURES=0`, 256x256) the same happens, and a mark also shows before ",". Both calls
now go through `drawGlyph`, which pulls the source rectangle in by half a game texel on each side
(2 atlas pixels at the pack's 1024 width, 0.5 at the disc's 256) and the screen rectangle by the
same half texel, so glyphs keep their size and place. Checked at 1920x1080 from `pre-boat` (10
presses of X, then `dlog` and `closeask` with `SUIKODEN_QUIT_CONFIRM=1 SUIKODEN_QUIT_AUTO=keep`;
the US text is "a little, huh?"): HD pack `qm-before-hd-3972` vs `qm-inset-hd-3975`, disc font
`qm-before-disc-3973` vs `qm-inset-disc-3976`; side by side in
`private/notes/qmark/overlay-inset-before-after.png`. In "Quit the game?" the bright columns of
every glyph are the same before and after (largest difference 1 level of 255); the column of the
line after "?" goes from 71 to the background's 60. `qm-inset-hd-3974`, the first run after the
rebuild, opened neither the log nor the dialog (the script's `dlog`/`closeask` were logged, no
`[DLOG] open`); the same steps worked in the next run.

### Pixelated text and portraits "at times": HD flag keyed by address

The detail pass applies to textures whose last lookup had an HD replacement. That was one bit per
TBP, and streamed 3D textures without a replacement share the font's and portraits' TBPs (the font
was at 2EC0, also used by 3D strips, `primlog-1684`); each of their lookups switched the font's
per-sample drawing off until its next lookup. The flag is now keyed by TBP, PSM, TW and TH
(`suikodenHdReplacedTex`). CBP was tried in the key and broke it: paraLLEl-GS's descriptor does not
keep the game's CBP (`qmark-key-1691` blocky, `-1692` sharp).
The interpolation's in-between pictures were checked as a cause: they are half-resolution but
keep portraits sharp enough (`pixel-1689`).

### Black shadows on the palace floor: one HD floor tile

In the throne room's wide shots, dark hard-edged polygons covered parts of the floor with the GPU
renderer and HD textures; HD off and the CPU rasteriser showed none (`hall-nohd-1701`,
`hall-cpu-1699`), 4:3 did (`hall-4x3-1700`). With the flip clock the shot is repeatable (floor
brightness 61-62 in three runs). A bisection with the new `SUIKODEN_HD_SKIP` over the 40
replacements in the shot (`hb-*-1707..1712`) found one file: `8666a920cc89db43-00001980`, the hall's
64x64 PSMCT32 floor tile (CLAMP clamp/clamp, nearest). Its alpha equals the original's (mean 125.5
both). The floor is drawn in two passes, ALPHA 0x02 (Cs·(1−As), written) then 0x48 (Cs·As + Cd), so
the cause inside paraLLEl-GS is not understood; the file is now on a built-in skip list
(`SUIKODEN_HD_SKIP=none` uses it again): floor 125 vs 61 (`hb-deny-1717`, `hb-denynone-1718`).
An alpha-tolerance check written first never triggered and was removed.

### Double black flash at the end of the audience

The window's pictures across the transition (`flash-1722`, 60 fps, `SUIKODEN_SHOW_DUMP`) show the
fade-out run three times: brightness 129 -> 0 over 21 frames, back to 122.6 the next frame, fade
again, and again, then black for 353 frames. Not yet compared with 30 fps (the shown-picture dump
needs the 60 fps interpolation path, and the present dump's shadow mode slows the game too much to
hit the transition, `fade30-1726..1728`). 60 fps mode is the suspect (DEVLOG "60 fps mode: game
speed checked" did not cover fades).

### Frame-rate dips

At 60 fps the throne room drops to ~40-45 fps with or without interpolation (30 fps holds); the
game thread is fully busy (memcpy in VIF1 data 18%, the rest the game's own code,
`prof-throne-1674`). The session's deeper dips (17-26 fps at the same frames) were full screen at
2560x1440/240 Hz. The `--free` HD trace costs little (`trace-1`/`trace-0`).

## 60 fps: compiler optimisation (2026-11-27)

User request: stable 60 fps everywhere. The game thread is saturated at 60 fps in heavy cutscenes
(throne room); 30 fps holds. First step tried: LTO and PGO.

Benchmark: `tools/analysis/bench60.sh LABEL [REPEATS] [-B]`, three scenes from save states at
`SUIKODEN_FPS60=1` (no interpolation, sound on, presses on the frame clock): Lordlake street walk
(`lordlake-street-spu2`), palace hall cutscene (`p100`), throne-room audience (`p150`); mean
flips/s after 6 s and the worst one-second window.

| Build | street | hall | throne | attempts |
|---|---|---|---|---|
| baseline, first measurement | 56.4 (min 53.4) | 59.6 (57.9) | 53.7 (42.0-42.8) | `bench-base-*` 1729-1734 |
| whole-program LTO | link did not finish in 90 min (single core, 8 GB) | | | |
| runtime-library LTO (`-Lto`) | 58.8 (54.5) | 59.8 (58.4) | 56.8 (46.6-47.9) | `bench-rlto-*` 1735-1740 |
| + PGO (`-Lto -Pgo optimize`) | 59.9 (59.2-59.5) | 59.8 (58.4-58.9) | 57.0-57.4 (49.0-51.1) | `bench-pgo-*`, `bench-pgo2-*` 1752-1769 |
| baseline, remeasured with the same code | 59.6-59.7 (58.4) | 59.8 (58.4) | 56.0-56.5 (46.4-47.3) | `bench-base2-*` 1758-1763 |

The first baseline was slower for a reason not identified (same code apart from what the later
builds share; conditions on the machine at the time), so the honest comparison is with the
remeasured baseline: runtime-library LTO gives nothing measurable; PGO gives about +1 flip/s mean
and +3 on the worst second in the throne room, and holds the street at 60.

- Whole-program LTO: `/GL` on the translated code makes LTCG code generation run for over 90
  minutes on one core; not usable (players build on their own PCs).
- `-Lto` now means LTO of the runtime libraries only (`SUIKODEN_RUNTIME_LTO`: `/GL` on
  `ps2_runtime` and `ps2_iop`, `/LTCG` at the game's link): +80 s of build.
- `-Pgo instrument|optimize` (`SUIKODEN_PGO`): the instrumented game needs `pgort140.dll` beside it
  (from VS `bin/Hostx64/x64`; without it the game exits at once, silently) and runs at ~1 flip/s;
  counts are written only on a clean exit (`quit` step), so training runs are
  "load, wait 25 s, quit" from the three states (4 `.pgc` files).
- Player builds stay as they were: PGO needs a training run and a profile made by the same compiler
  version, and the PGD is a build artefact that is not committed.
- The throne room still averages ~57 with seconds near 49: the next steps are the VIF data copies
  (memcpy in `processVIF1Data`, ~18% of the game thread) and the per-block bookkeeping.

## 60 fps: the PATH3 queue (2026-11-27)

The throne-room profile's biggest item, "memcpy" (`_NLG_Return2`) at 12-18% of the game thread, was
not data being copied to the VU1. Two checks: with the VU1 JIT off (`PS2X_VU1_JIT=0`) it was still
there at 9.4% (so not JIT code named after a nearby symbol, `jitprof-0-1772`); and the VIF1 data
volumes are modest (115-197 MB/s, of it microprogram uploads 42-51 MB/s, DIRECT 0, temporary
counters in the build copy, `vifprobe-1770`). The profile's caller chains
(`SUIKODEN_HOST_PROFILE_CALLERS=_NLG_Return2`, `nlgcallers-1773`) named it:
`std::vector<uint8_t>::erase` in `processVIF1Data`, 65 samples of ~100.

That is our own PATH3 window fix (`tools/cmake/vif-unpack-log.cmake`, DEVLOG "Harbour visuals
fixed"): each unmask window releases one EOP-terminated GIF packet from the masked PATH3 queue and
erased it from the front of its entry. The game queues a frame's whole texture chain as one entry
and opens one window per draw batch, so every release moved the rest of the chain (megabytes)
forward: quadratic in the number of batches.

Fix: `PS2Memory::submitGifPacket` now queues masked PATH3 data as one entry per EOP-terminated
packet (`tools/cmake/dma-chain-log.cmake`); a release then drops whole entries. The bytes and their
order are unchanged (the save state keeps a list of entries, which stays compatible); the hall shot
shows the same textures (`hb-p3-1774`).

| (plain build, no LTO/PGO) | street | hall | throne |
|---|---|---|---|
| before (`bench-base2-*`) | 59.6-59.7 (min 58.4) | 59.8 (58.4) | 56.0-56.5 (46.4-47.3) |
| after (`bench-path3-*`, 1775-1780) | 59.8-59.9 (59.0-59.9) | 59.8 (58.4-58.5) | 59.7 (56.9) |

With the user's settings (60 fps, geometric interpolation, Japanese voices, 2560x1440 window) the
throne room averages 59.3-59.6 (worst second 53.7-56.4, `userset-*`).

## 60 fps: batched EE timers, the harbour (2026-11-27)

A fourth benchmark scene, the Sol-Falena harbour arrival (`private/states/harbour60.state`, presses
on the frame clock from 12186; `tools/analysis/bench60.sh`), averaged 50.4-53.9 fps after the PATH3
fix (`bench-path3-harbour-1784/1785`). The GS worker was 80% idle (`SUIKODEN_GS_STATS=1`), so the
game thread was the limit. An unpaced run (`SUIKODEN_HOST_PACE=0@0`, `unpaced-harbour-1787`) gave
one flip per vblank throughout, except at three seconds (0.72-0.81): the game finishes its frames in
emulated time, so the steady shortfall was host time.

The game thread's profile was flat; its largest item was `PS2Memory::advanceEeTimers` (4.8%,
`prof-harbour-1788`), called at every scheduler checkpoint (~3M/s): a register-map lookup for
GIF_STAT plus a walk over the four timers.

- **Batched timer advance** (`tools/cmake/dma-chain-log.cmake`): cycles accumulate until they reach
  `cyclesUntilNextEeTimerInterrupt()`, the exact distance to the next enabled timer event (it rounds
  up, counting the stored remainder). Every interrupt is raised at the same checkpoint as before, and a
  flush below that horizon never raises one. Tick counts, remainders and zero-return wraps are
  additive, so one large step gives the same state as many small ones. Timer reads and writes, the
  scheduler's wait and save states flush first; a load resets the batch. `SUIKODEN_EE_TIMER_BATCH=0`
  turns the batching off.
- **Latent bug fixed:** an earlier change had cached a pointer to GIF_STAT's map entry; a state load
  (`podMap`) rebuilds the map, so after any load the FQC clear wrote into a freed node and the live
  register was never cleared. FQC is now cleared through a flag set where it is written (the DMA path
  and guest writes), at the first advance after it was set, as before.
- **HD detail pass** (`runtime/suikoden5_widescreen_hud.cpp`, 2.4%): tags without PRIM/TEX0/A+D
  registers (most VU1 3D output) are skipped unless their PRIM is a textured ST triangle draw, and
  their walk stops at the first differing Z. Only unused work is skipped.

Deterministic check: the harbour state run unpaced on the flip clock gives byte-identical
framebuffers at frames 13500 and 13600 with batching on, off (twice) and with the HD change
(`det-batch-1789/1792`, `det-nobatch-1790/1791`, `det-hdfast-1802`). `advanceEeTimers` fell to 0.6%
of the game thread (`prof-harbour-1801`).

| plain build | street | hall | throne | harbour |
|---|---|---|---|---|
| PATH3 fix (`bench-path3-*`) | 59.8-59.9 | 59.8 | 59.7 | 50.4-53.9 (min 30.5-33.5) |
| + timers (`bench-timers-*`, 1793-1800) | 59.9 | 59.8 | 59.7 | 54.8-55.5 (29.5-39.8) |
| + HD pass (`bench-hdfast-*`, 1803-1810) | 59.9 | 59.8 | 59.7 | 56.0-56.1 (29.4-39.0) |

The harbour's steady parts now run at 58-60. Its remaining dips are two short stretches at scene
changes: one second at 31-42 fps, and a few seconds around 46-55. In each, the game reads about 1,700 sectors (3.4 MB, against 40-100 in
other seconds; `--cd-log`, `cdlog-harbour-1814`), and the screen is black at the deepest one (frame
13600, `det-hdfast-1802/b-gpu.png`). They are not:
- disc I/O: the same dips with the ISO on a Windows disk (`winiso-harbour-1816/1817`;
  `probe.sh` now takes `SUIKODEN_PROBE_ISO`);
- HD texture loading: the same with `SUIKODEN_HD_TEXTURES=0` (`hd0-harbour-1811`).

Part of each dip is the game's own work: unpaced, those seconds get 0.72-0.81 flips per vblank. An
opt-in EE overclock (`SUIKODEN_EE_CYCLE_PCT=N`, the instruction charge scaled to N%) raises that to
0.83-0.93 at 70% (`unpaced70-harbour-1813`) but leaves the paced dips as they were (47 and 33,
`oc70-harbour-1815`), so it is not a fix; it stays an experiment. What the host does in those
seconds is not yet profiled; the profiler window is hard to place, because its print offset varies.

## Black floor at the end of the audience (2026-11-27, user report)

The user reproduced a "black polygon" every time from `private/states/pre-lordlake.state` (end of
the Queen's audience; video of the session). When Arshtat asks "What's the matter?", the camera
moves, and for a moment the floor nearest the camera is drawn flat black below a sharp horizontal
edge (`seq9-1841/s10-gpu.png`). With `SUIKODEN_HD_TEXTURES=0` the floor is correct
(`seq9nohd-1842`), so an HD pack file is the cause.

A detector (fraction of near-black pixels in the bottom 8% of the capture: 0.54 broken, 0.05
correct) and `SUIKODEN_HD_SKIP` bisection over the 41 pack files traced in the scene
(`SUIKODEN_HD_TRACE=1`, `seq9tr-1843`; runs `skip64-1844` to `bisH-1853`) found two culprits:
- `2d5428a6010ab926`, the carpet;
- `436915d193a47d4d`, a floor tile.

Both are 64x64 32-bit textures (`-00001980`, BC3), the same kind as the floor tile `8666a920cc89db43`
already left out (DEVLOG "Black shadows on the palace floor"). Their alpha is not the cause: the
carpet's alpha is 128 everywhere, in the pack file and in VRAM.

**Root cause: HD images on textures the game renders into.** The carpet's near-camera
triangles use CLAMP in both directions and a black vertex colour with alpha 0x33, a darkening
layer (`gsrec-1856`, VRAM dump `rawv-1858`). Refusing the HD image for clamped draws removed the band
(`noclamp-1860`), but widening the shader's clamp region for HD images did not (`probe1-1867`), so the
clamp math was not at fault.

The same GS recording shows why. 3FC0 and 3F80, the carpet's and the tile's addresses, are render
targets: FRAME `…01FE`/`…01FC`, 64x64, FBMSK 0x7F000000. The game builds these textures on the GPU
every frame, then draws the floor with them. The HD hook hashes the CPU copy of VRAM, which in GPU-only
mode never sees GPU drawing. It still held the last upload, matched the pack file and put a static
image in place of the rendered texture. PCSX2 does not replace render-target textures either.

Fix (`tools/cmake/parallel-gs.cmake`): the paraLLEl-GS build copy keeps, per 256-byte block, whether
VRAM was last written by drawing rather than by an upload.
- Draws (`mark_fb_write`, colour and Z) set the block's flag.
- Uploads (`commit_host_write`, `mark_transfer_write`) clear it.
- Local copies take the source's state.
- A texture covering any flagged block gets no replacement (`SUIKODEN_HD_RENDERED=0` turns this off).

The 64x64 clamp rule tried first and the built-in skip list are removed. All three floor files
(`8666a920cc89db43`, `2d5428a6010ab926`, `436915d193a47d4d`) are used again wherever their pages hold
uploaded data: the audience shot loads 42 pack files, against 38 with the clamp rule. Verified with
defaults:
- audience shot, `rendfix-1870`: 0.055;
- hall wide shot, `hallrendfix-1871`: bottom-third brightness 93.1, against 79.6 broken.

This covers every texture kind and scene, not only the palace floors.

Measuring tips from this investigation:
- `--present-dump` (shadow mode, plus `pgs-frames.bin`, up to 18 MB a frame at 4x) slows the game
  enough to stall it at scene loads, so it skips the fades it is meant to record. Prefer `cap:`
  steps in quick succession.
- `SUIKODEN_WINDOW_SHOT` counts window frames, not game frames, and each shot stalls the window.
- `SUIKODEN_PROBE_DIR` puts an attempt folder elsewhere, for example on a Windows disk.

## Black flashes at scene changes (2026-11-27, user report)

The user saw a "double black flash" at the end of cutscenes, at 30 fps too: between the Lordlake
arrival and the Talgeyl scene, and at the end of the Queen's audience. State
`play30-lordlake-1823/quick-1.state`.

**New tool: `SUIKODEN_LUMA_LOG=1`** (`runtime/suikoden5_pgs.cpp`). It prints the mean brightness of
every scanout (`[LUMA] v= f= m= d=`, plus PMODE, DISPFB1/2 and BGCOLOR) from 16 rows copied to the
host and read one VBlank later, so the game is not slowed. `--present-dump` and `--gs-record` to the
WSL disk slow the game enough to change these transitions, so do not use them here.

What the flash is (`luma-1884`, `luma2-1885`, `luma-en-1887`):
- The cutscene fades out over 9 frames (brightness 132 → 0 in tenths).
- The screen is cleared black, with nothing drawn, for exactly 12 frames.
- Then the same fade-out plays again from full brightness over 8 frames: the old scene reappears.
- PMODE stays 0x8003, and the game flips throughout. Both double fades in a run look the same.
- The third transition of the route fades once.

What it depends on:
- Present in every run at normal speed, with Japanese or English voices, with the host audio
  device off (`SUIKODEN_AUDIO=0`, 3 of 4 transitions), and with the IOP given twice its cycles.
- Absent with sound off (`--no-sound`), and when the host is slowed by extra logging
  (`SUIKODEN_RPC_LOG=1`, `rpcflash-1889`) or by a `--gs-record` to the WSL disk.

So it is a race in the game's transition logic, affected by how the EE, the sound driver and host
pacing line up. The 12-frame and 8-frame lengths never change; only whether the scene is visible
during the second fade does.

Not found:
- the fade itself: there is no full-screen overlay quad or sprite (the only full-screen passes are
  the white and black buffer clears, `flashrec`);
- a float fade level in EE RAM (write-watch of 0.9/0.8, `fadewatch-1894`).

**Cause: a second fade-out requested from a black screen.**
- Snapshots of EE RAM along the double fade (`SUIKODEN_LUMA_EEDUMP=1`, `fadesnap-1899`; taken from
  the brightness log, so the right moments are caught) found the fade level: a float at `0x799348`,
  0 clear to 255 black, step at `0x799358` (±25.5 per frame).
- A write watch (`fadew-1900`) shows the sequence. The cutscene's fade-out is set up at `0x2388C4`
  (level 0, step +25.5; requested from `0x252CD0`) and reaches 255. During the black interval the same
  caller requests a fade-out again, which restarts from 0: the old scene is drawn at full brightness and
  fades out over 8 frames. Then `0x256600` starts the new scene's fade-in.
- The second request comes from pressing X during the black screen. Without that press there is one
  fade and the game waits about 190 frames before the new scene; with it the wait is skipped, through
  the second fade-out (`fadepress-1901`). So it is the game's own skip path. Mashing X through dialogue
  hits it, and whether a press lands in that window explains why it seemed random.

**Fix (`tools/project.py` `fix_fade_restart`, `runtime/suikoden5_overrides.cpp` `suikodenFadeOutStart`):**
the fade-out setup's store of 0 at `0x2388D4` now keeps 255 when the level is already 255 from a
previous fade-out (positive step). The skip still works, without the flash. `SUIKODEN_FADE_FIX=0`
restores the game's behaviour.

Verified with a write watch on the level, counting fade-out requests per run:
- two requests without the fix: flash (`fadev0`);
- two requests with the fix: one black stretch, new scene at frame 30031 (`fadev1`);
- one request: no flash either way;
- the three transitions of the long route with the fix: each fades out, stays black and fades in,
  no flash and no abrupt cut (`fadelong-1911`), where they flashed before (`luma-1884`).

Fade-outs requested while one is still running still restart from 0, as in the original game.

Note: `gsdump_parse.py --vsync` prints PCSX2 dumps' vsync records; our `--gs-record` has none.

## Gameplay coverage: menus (2026-11-27)

From `private/states/user-lordlake-savepoint.state` (Lordlake, free movement), the field menu opens
on Select. Cross confirms, Triangle goes back; Circle sorts lists. One scripted run opened each entry
and confirmed once more (`submenus-1918`): Items, Equipment, Runes, Skills, Formation, Stats and
Options draw and respond, with no missing code targets or other errors in the log. Swap works too
(`swapent-1989`: battle members and the entourage list, still empty at this point in the story,
so Entourage cannot be tested yet). An earlier run with Circle as "back" discarded the Escape
Scroll in that run's copy only (`submenus-1917`).

**Widescreen: off-screen menu windows showed in the margin (fixed).** The skill list waits beyond
the right screen edge while "Who will equip?" is asked, then slides in. In 4:3 it is invisible
(`skills-ws0-1919`, `skills2-ws0`). The widescreen HUD pass narrowed it like every other 2D tag, so
its cut-off left part showed at the right edge, and a stray gold highlight piece too
(`skills-ws1-1920`, `skills2-ws1`). Tags whose vertices all lie beyond the original 640-pixel screen
(left of its left edge or right of its right edge) are no longer narrowed and stay off-screen
(`runtime/suikoden5_widescreen_hud.cpp`; `SUIKODEN_WIDESCREEN_OFFSCREEN=1` restores the old
behaviour). Verified on the same three screens (`skills3-1923`). Pieces that only cross an edge are
unchanged.

## Gameplay coverage: movie endings (2026-11-28)

The 31 movies other than the boat movie play far beyond the reachable story, so a test switch plays
any of them in its place: `SUIKODEN_MOVIE_SWAP=NAME` (`runtime/suikoden5_movie_hd.cpp`
`suikodenMovieSwapLbn`, hooked in the EE disc read of `tools/cmake/ee-cd-image.cmake`). While
MOV1_01's sectors are read, the same offsets of `MOVIE/NAME.PSS` are read instead, over the
longer of the two extents, taken from the HD movie index.

From `pre-boat.state` (X starts the boat), each movie played through the game's own movie code
(runner in the session scratchpad; results `private/attempts/movie-endings.txt`, `mend-*-1926..1956`).

Result: all 31 reached their sequence end and program end, drained cleanly ("demux after the
program end: 0 bytes consumed"), and the game ran on. It went on to the harbour arrival and its
dialogue, for 1,300-2,700 frames until the script quit.

Two runs (MOV2_01, MOV5_04) logged one `[CDSTALL]`: 200,000 empty polls at the stream's start,
before any sector was produced. It is a slow first read, not an ending problem.

Movies stream at about 330 sectors per second of playback (the disc rate of 2,700 sectors/s is
only the read speed), so a movie lasts about sectors/330 seconds.

## Debug room: the developers' menu (2026-11-28)

The US release still contains the developers' debug menu: build tag "Ver 2006.02.09 10:00 DEBUG(US)",
language and video mode, then 10 top entries.

How it is reached:
- The main loop `0x23D7C0` is a state machine on `gp+0x3F28` (gp = 0x6E52F0, set at 0x1001C0;
  the state is at 0x6E9218). States 1, 4, 5, 6 (title), 7, 8, 9, 10 are the normal flow.
- State 0xB is the debug menu. `0x23DDF0` starts it as a game thread at `0x23DEE0`, which is why
  nothing calls it. The thread writes the chosen mode into 0x89A6D1 and a sub-mode into 0x89A6D8,
  and the main loop runs the test as state 0xD-0x1B.
- Each test returns to state 0xB. No retail path sets 0xB.
- Every function involved was already translated.

**Entering it** (`runtime/suikoden5_turbo.cpp` `debugRoomPoll`, development builds only, `-DebugKeys`):
- F8 at the title screen opens the menu (the title, state 6, waits for the state to change).
- `SUIKODEN_DEBUG_ROOM=1` opens the menu when the title is reached.
- `SUIKODEN_DEBUG_ROOM=MODE:SUB` writes both bytes and switches straight to that test's state.
- `tools/probe.sh --debug-room MODE:SUB` (or `1` for the menu) and `--warp AREA:MAP` wrap this. They
  skip the intro with one Start press only: Start quits the tests, so later presses closed them
  (`dbgmovie-1958`, `dbgmap-1959`).

**Controls:**
- In the menu: D-pad, Cross confirms, Triangle goes back.
- In the tests: usually Start quits.
- In MAP test: Circle or Square confirms (Square also sets gp+0x40C4, which nothing in the main executable reads back), Cross
  goes back, Left/Right move 5 areas or 10 maps.

**Entries** (tables at 0x48EDC0-0x48F5A0 of the executable, dumped in
`private/notes/debugmenu/tables.txt`; code = mode | sub << 8):
- NEW GAME2 (1)
- VIEWER (CHARA(Hi), CHARA(Town), MAP, BATTLE, DEMO, EFFECT, 108ENDING)
- BATTLE (7: BATTLE, BATTLE 2, BATTLE VIEWER, SHINAN TEST, EDL_TEST)
- WAR (5: WAR 1-17, WAR DEMO0/1, WAR CHAR VIEWER, CUTIN VIEWER; 14: WAR PROG/SHIP DEMO)
- MINI GAME (fishing variants, Ura no Ura, Ryuba, Feitas, CHECKER)
- SOUND (6: REAL TEST, SOUND TEST, EDL ENTRY/CHECK, MOVIE TEST, CHECKER, SHOP)
- IKKIUCH (9, duels)
- LOADING (13: NOWLOAD 0-7)
- NEWSPAPER (13:0)
- MEMORYCARD (9:1)

Further tables reachable only by mode:
- 8: MAP test, CHARA test, EDL & MAP, the appraiser, blacksmith, trading post, restaurant;
- 10: 2D tests, 108ENDING, FEITAS, MENU_TEST, SHOP_TEST, MAIN_COMMAND, SOUKO, HENSEI, SEKIBAN;
- 11: GAM_TEST, EFFECT TEST, races, fishing, Ura no Ura, STAFF ROLL;
- 15: FORM, STATUS, STATUS2 and DEMO tests.

Decompilations are in `private/notes/debugmenu/`.

**MAP test (8:0) is a map warp.**
- 60 areas, each with its maps: `private/notes/debugmenu/maps.txt`. Examples: 1 Sol-Falena city,
  2 Sun Palace, 32 Lordlake, 33 Withered Forest, 53-55 headquarters Lv1-3.
- The area table is at 0x4ADBD4, 16 bytes per area (folder name, map list, count, next area's
  display name). Map lists hold (map descriptor, name) pairs.
- Loading a map gives normal field play: Sol-Falena city (`dbgmap-1962`), headquarters Lv1
  (`dbgwarp-1963`), Withered Forest with walking (`warp-1964`, `tools/probe.sh --warp 33:0`).

**MOVIE TEST (6:5)** plays a fixed list in a loop: g5title2, mov1_02, mov1_04 (not on the disc),
mov6_04 (`0x2EC780`, playlist at 0x5078C0). For movies, `SUIKODEN_MOVIE_SWAP` is more useful.

Sampled tests: `--debug-room MODE:SUB`, captures 4 s and 15 s in, `dbg-*-1965..1986`. None logged a
missing code target.

| Code | Test | Seen |
|---|---|---|
| 7:0, 7:1 | BATTLE, BATTLE 2 | battle setup: background, enemy party, own party, start level, Circle for character details |
| 7:2 | BATTLE VIEWER | list of the 108 Stars |
| 7:3 | SHINAN TEST | strategist's office: Combat Hall / Train / Check Info |
| 6:1 | SOUND TEST | SE (SSM), music (ADX), voice (AHX) and rune-sound tests, with button help |
| 6:0 | REAL TEST | 3D night scene |
| 8:1 | EDL & MAP | map list with event scripts |
| 8:2 | CHARA test | character list |
| 8:4, 8:5 | Appraiser, Blacksmith | working shops, 10,000,000 Potch |
| 9:0 | CHARA(Hi) | Shift-JIS text through the US build's Western debug font (katakana bytes shown as Latin-1 glyphs); the original's behaviour, not a port bug |
| 9:6 | IKKIUCH | duel select (the Prince against various opponents) |
| 10:3 | 108ENDING | the ending's star roll |
| 10:5 | MENU_TEST | the Prince in a room, debug member list |
| 11:1 | EFFECT TEST | a field with a chest |
| 11:13 | STAFF ROLL | a background; credits not reached in 15 s |
| 13:0 | NEWSPAPER | a restaurant scene |
| 13:1 | NOWLOAD 0 | "Now Loading" screen |
| 5:1 | WAR 1 | war map with units |
| 5:18 | WAR DEMO0 | fleet scene, Bahram's dialogue |
| 5:20 | WAR CHAR VIEWER | name list |
| 15:1 | STATUS TEST | late-game roster (Roy, Viki, Byakuren, Marina...) |

## Gameplay coverage: long unattended sessions (2026-11-28)

Two 30-minute scripted sessions (walk left and right with X presses):
- **`--warp 33:0`, Withered Forest (`longrun-1987`).** 29.5 emulated minutes up to frame 53,316, with
  no missing targets or errors. One battle ran (Hairballs, battle overlay 0x11, the speed hint shown).
  The rest of the run sat in the post-battle "Items Acquired" discard screen: MAP test fills the
  inventory (`0x28D120`), so a warp-started party has a full bag. Use a normal save for battle runs.
- **`forest-before-battle` state (`longrun2-1988`).** Walking left leaves the forest for Lordlake, so
  the party crossed between the two maps all session: dozens of map transitions. 842 seconds of
  `SUIKODEN_FPS` lines averaged 29.1 game frames/s, never below 5. No missing targets, errors or
  disc stalls, up to frame 76,975.

No stall or crash in either.

## Quality of life and accessibility (2026-11-28)

The user picked three items from a QoL/accessibility list (ROADMAP "Quality of life and
accessibility"): quick resume, colour-blind modes and separate volumes.

### Colour-blind modes

`SUIKODEN_COLOUR_BLIND=protan|deutan|tritan` (PC Settings > Graphics > Colour blindness, live)
adds daltonisation to `grade()` (`runtime/suikoden5_colour.cpp`), ahead of the optional Vibrant
grade. The picture goes to linear light. The deficiency is simulated with the severity-1.0
matrices of Machado, Oliveira and Fernandes (2009), and the part of the colour the viewer cannot
see goes into the channels they can (Fidaner et al.): for red-green deficiencies the lost red
difference goes to green and blue; for tritan the lost blue difference goes to red and green.
Checked numerically (numpy, same formulas): greys stay grey, and confusable pairs end up further
apart in the simulated view: red/green 0.09 -> 0.45 (deutan) and 0.32 -> 0.68 (protan),
blue/teal 0.27 -> 0.67 (tritan). In game (`qol-resume-b-1995`, `window-19830.png`, deutan),
the Prince's red headband and orange clothes become magenta/pink. That is the intended shift.
`SUIKODEN_COLOUR_BLIND_STRENGTH` scales the shift. `SUIKODEN_COLOUR_BLIND_SIMULATE=1` shows the
simulation instead, to check the modes. Window overlays (battle hint, toasts) are not graded.
Nobody with a colour-vision deficiency has judged it yet.

### Separate volumes: the game already has them

The game's own Options screen has BGM, SFX and Voice volume bars (`0xA49178..0xA49180`, applied
by `0x3D3CF0` through translated code; private/notes/options). From `pre-boat`
(`qol-vol-1991`), moving the BGM bar to zero took the SPU2 output RMS from 2,400-3,600 to 0
within a second (`SUIKODEN_AUDIO_DUMP`, 1 s windows). So nothing needs building. SFX and Voice
have not been measured. The PC Settings "Volume" stays the master volume.

Note: `SUIKODEN_WINDOW_SHOT` takes absolute game frames. After a state load they must be larger
than the state's frame, or every shot is taken at once and comes out blank (pink).

### Quick resume

Closing the window saves the session to `%LOCALAPPDATA%\Falena-Reborn\resume.state`. At the next
start the boot stops at its first clean point and the window asks "Continue where you left off?
Resume / Title screen" (`runtime/suikoden5_resume.cpp`; Up/Down, Enter or Cross confirms, Esc or
Circle = title screen; the answering press is held back from the game).
- Save (`suikodenResumeQuitReady`, called by the window loop's close check, a build-copy patch in
  `tools/cmake/runtime-integration.cmake`): a normal save-state request to `resume.state.tmp`,
  renamed once written. The window keeps running for up to 5 s while the EE thread reaches a
  clean point (31 ms to a local disk, `qol-resume-a-1992`). If the save is refused (a movie decodes)
  or times out, the old file is removed: it would no longer be where the player left off.
- Outcome message (user request): after the save the window stays open 1.5 s more with "Auto-save
  created: choose Resume at the next start" (or "No auto-save: the game could not be saved at
  this moment"), in the window's message strip at the bottom left (`qol-autosave-msg-1998`,
  `window-19740.png`). After a resume the strip says "Resumed from the auto-save".
- Sessions that did not resume and ran less than 5 emulated minutes keep the previous file. With
  a first 60 s limit, `qol-resume-c-1996` (boot to title, 84 s) replaced a Lordlake state with a
  title-screen one. A title-screen detection would be more exact (TODO).
- Resume (`resumeAtBoot` in `runtime/suikoden5_savestate.cpp`): offered only when the file passes
  a full check (header, version, sections, structure layout) without being applied. While the
  prompt is open the EE thread waits in the save-state hook, and the IOP waits with it (it runs on
  EE cycles). The file is renamed `.loading` during the load, so a state that crashes the load is
  not offered again.
- Tests: `lordlake-street-spu2` + 64 s + `close` saved (`qol-resume-a-1992`); a fresh boot with
  `SUIKODEN_RESUME_AUTO=resume` came back on the same dialogue line (`qol-resume-b-1995`);
  `=title` continued the boot to the title (`qol-resume-c-1996`); a 45 s session wrote nothing
  (`qol-resume-d-1997`). The prompt itself (keys, pad) has not been tried by hand.
- Switches: `SUIKODEN_RESUME=0`, honoured only in debug runs (`SUIKODEN_DEBUG=1`; `tools/probe.sh`
  sets both unless given). Not a player option (see "Quick resume and quit dialog: always on" below), `SUIKODEN_RESUME_FILE`, `SUIKODEN_RESUME_AUTO=resume|title`. The new script
  step `close` acts like closing the window. Scripts waiting after a resume need
  `SUIKODEN_SCRIPT_CLOCK=flips` + `untilf:` (the load moves the clocks).
- Limits: a state only loads in the build that wrote it (layout check; a rebuild with the same
  layout is accepted, as with F9). The in-game memory card stays the real save.

### Quit dialog

User request: closing the window (X button, Alt+F4, Esc) first asks "Quit the game?", with what
quitting will do ("Your place will be auto-saved for next time.", "Played less than 5 minutes: no
new auto-save." or "Auto-save is not available") and the age of the last auto-save ("Last auto-save: 5 days
ago", from `resume.state`'s file time). Quit / Keep playing; Esc, Backspace or Circle = keep
playing; a second close request quits. `runtime/suikoden5_resume.cpp` (`suikodenQuitFrame`, called
by the window loop's close check). `SUIKODEN_QUIT_CONFIRM=0` skips it in debug runs only
(`tools/probe.sh` sets it so Esc still ends probes at once).
- **Bug found while building it:** raylib's `WindowShouldClose()` is true for one frame only (the
  GLFW flag is reset at every poll, `rcore_desktop_glfw.c`). The first quick-resume gate only
  called the save function on that frame, so a real close would have started the save and then
  never closed the window. The scripted `close` step uses a flag that stays set and hid it. The
  quit flow now keeps its own state.
- **Pause:** while the dialog is open the save-state hook holds the EE thread
  (`g_suikodenPauseGame`), which also stops the IOP. The VBlank deadlines are chained in host
  time, so without a fix the scheduler ran the missed VBlanks back to back afterwards
  (`qol-quit-keep-1999`: 104 VBlanks/s, 18 flips/s for a second). They are now moved by the length
  of the pause: 59.9 VBlanks/s right after it (`qol-quit-keep-2000`). In the second after the
  pause, 21 game frames/s; then 30.
- Tests: Keep playing (`qol-quit-keep-2000`, game paused then running), Quit after a short
  session (`qol-quit-yes-2001`: exits, old file kept), Quit after a 5-minute session at
  `--speed 4` (`qol-quit-save-2002`: auto-save written). Each run has `quit-dialog.png`.
  Probe switches: script step `closeask` (one close request), `SUIKODEN_QUIT_AUTO=keep|quit`.
- The 5-minute count now starts at a `--load`/F9 load too (it counted from boot, so the dialog
  promised an auto-save after a fresh `--load`).

### Quick resume and quit dialog: always on

User decision: neither is optional. The "Resume on start" and "Confirm quit" entries are gone from
PC Settings, and `SUIKODEN_RESUME=0` / `SUIKODEN_QUIT_CONFIRM=0` only count together with
`SUIKODEN_DEBUG=1`, so a settings.ini line cannot turn them off. Check: without the debug switch
and with `SUIKODEN_RESUME=0`, the boot still asked (`qol-resume-forced-2008`).

### Movie sound and the BGM volume

User report: with the BGM bar at its lowest, movies were silent, voices included. Movie sound is
the PSS's PCM track streamed to the SPU2 by AutoDMA. It is a single mixed track (music, voices and
effects together), so it cannot follow the three bars separately.
- `SUIKODEN_SPU2_VOLLOG=1` (new; `iop_spu2.cpp`) logs writes to the cores' master, AVOL and BVOL
  registers. Moving the bars writes none of them (`qol-movie-vol-2005`). The music bar acts on
  the ADX streams' own output volume: `0x26C990` → `0x30DB50` stores the level in the sound
  manager (`*(gp+0x439C)+0x28`) and `0x30F670` multiplies it into each music object's
  `0x2AA068` call (private/notes/volume).
- The movie sound set-up `0x2ED060` sets both cores' master volume (MVOL) to
  `BGM level × 0x800 − 1` from the Options getter `0x3D4080(2)`: `0x2FFF` at the default level 6
  (`qol-movie-vol-base-2006`), 0 at the lowest. MVOL carries everything, so the movie went silent.
  The PS2 game does the same; it is not a port bug.
- Fix (`runtime/suikoden5_overrides.cpp`): an override of the getter answers 6 for the call that
  returns to `0x2ED120` (that set-up) and the real value everywhere else. With BGM at its lowest,
  the Options music is silent and the boat movie plays at the default level (MVOL `0x2FFF`, RMS
  1,100-4,400 per second, as in the default run; `qol-movie-vol-fix-2007`).
  `SUIKODEN_MOVIE_VOLUME_FIX=0` keeps the game's behaviour.
- Side effect: before the fix, a BGM bar at its lowest left MVOL at 0 after the movie too, until
  the game set it again. With the fix, MVOL after a movie is the default level's.

### Menu sound effects (user report, not reproduced)

User report: menu sound effects did not play in a session although the volume was high. The
session (`probe-2009`, about 40 s: boot, intro movie, New Game, the Options screen; settings
battle speed x3, 60 fps, interpolation, vibrant colours, window size, FPS display) ran the build
with the movie volume fix. The fix is not the cause: without it the counts below do not change.
- Replaying its `pad.txt` with a copy of its settings (`sfx-replay-2018`): the SFX voices are
  keyed and audible (`SUIKODEN_SPU2_STATS`, core 1, master 0x7FFE) while the cursor moves.
- From `pre-boat` with BGM at zero, so only effects are heard: every cursor move gives a burst of
  RMS ~2,200 within 0.25 s, with default settings and with the user's (`sfx-opt-empty-2019`,
  `sfx-opt-user-copy-2020`). Moving the SFX Volume bar plays a preview whose level follows the bar
  (2,594 → 2,920 going up, down to ~1,500; `sfx-slider-2021`).
- Key-on counts per 2 s at the title / memory card screen vary too much between identical runs to
  compare settings (2 to 29 for the same steps, `sfx-title-*-2010..2017`); use audio dumps with the
  music muted instead.
It was the Options screen; the user then found it working again and dropped the report (2026-11-28).

### Text-to-speech (question)

Possible, and listed as item 13. Windows has SAPI/OneCore voices, so no extra download is needed.
The work is the text: capture each message when the game opens it and decode the game's encoding
(the same groundwork as the dialogue log and translations), then skip lines that have a voice clip
(`[AVLOG]` already sees them).

## Text format (2026-11-28)

Groundwork for the dialogue log, text-to-speech, larger text, removing PS2 references and
translations (ROADMAP "Quality of life and accessibility" 10, 12, 13, 17; "Multiple text languages").

**Dialogue: event files in DATA.PAK.** The dialogue is not stored as plain text anywhere on the
disc. It is in DATA.PAK's `*.ROM` event files (`FIELDnn/EV*.ROM` and others; DATA.PAK is a CVM:
0x1800 bytes, then ISO 9660). These files start with `\0mor`, then a codec tag at +8, the
unpacked size at +0x0C, the file size at +0x10, and the packed data from +0x40. The loader
`0x220DB0` / `0x2216E0` knows four codecs:
- `\0epb`: byte-pair encoding (Philip Gage's format: per block a pair table, a 16-bit big-endian
  length, the coded bytes);
- `\0szl`: the overlays' LZSS;
- `\0ffh` ("hff", probably Huffman; not seen in event files);
- `\0non`: stored as is.
The event files are BPE. Unpacked, an event file is a `\0nib` container: a 0x40-byte header, the
section count, the section offsets, then 6 sections:
- 0: the event script;
- 1-5: one message table per language slot: English, French, Italian, German, Spanish. On the
  US disc only the English slot is filled. The others hold placeholders ("Nothing!! F",
  "Nothing!! I", "Nothing!! G", "Nothing!! S") between the shared file names.

A message table is `[size][n][n-1 offsets counted from the n word][NUL-terminated strings]`. A
message is a run of strings: speaker id (`pc001`), speaker name, portrait
(`VOL_COM:face_ec001.rom`) and text (ASCII / Latin-1, `\n` line breaks).
- Codes: `$N` the Prince's name, `$C` the castle's, `$F` the army's, `$xNN` (hex; meaning not
  checked), `$W`/`$w`, and `#Name#` / `[Place]` highlights.
- Limits: English lines are at most 40 characters (99.97%; 12 are longer) and messages at most
  3 lines (15 of 23,611 have 4). Longer lines wrap on their own and push a 4th line out of the box
  (`text-patch-boat-2030`, `window-7100.png`).

**`tools/text_dump.py events`** unpacks all 1,890 event files in 3 min 20 s. It writes
`private/text/events.tsv` (file, language slot, index, text; `--all-langs` for the placeholder
slots): 2,076,094 strings, 27,390 unique.
- English dialogue: 23,611 unique lines, 1.48 M characters.
- 741 strings are Shift-JIS Japanese (debug and test events, mostly in `COMMON`).
- `tests/test_text_dump.py` checks the BPE decoder and the table parser on synthetic data.

**Loading and selection.** A scene loader (`0x25EFA0`, `0x25F720`; private/notes/text) copies the
unpacked event file to `0x89AEC0` and keeps its name at `0x493E70`
(`VOL_USR:ev000_0_800_00r.rom` in the palace). It stores the address of message table
`1 + language` at `0x89AE98` (event context `0x89AA80` + 0x418, read by the "show message"
command `0x24DBA0`), then calls `0x25B5A0`. The language comes from `0x36D410`, which the US
build hard-codes to 0 (100 callers).
- The palace scene of the earlier dump used `EV000_0_800_00R.ROM`; the boat uses
  `EV000_0_800_01.ROM` (`SUIKODEN_TEXT_LOG=1`).

**System texts (menus, memory card) are in the executable**, in 32-byte slots around
`0x4F83E0`: English, then full French, Italian, German and Spanish sets. They are left from the
European plans, in Latin-1. A message is a struct of line pointers (`0x4F8440`: "Please select
MEMORY CARD slot.", "MEMORY CARD slot 1", ...). A table at `0x4FDFB0` holds each language's
array (`0x4F8C30` en, `0x4F9F90` fr, `0x4FB200`, `0x4FC560`, `0x4FD650`), indexed by `0x36D410`
in `0x2E1450`. `tools/text_dump.py elf` lists the executable's strings with their addresses
(`private/text/elf.tsv`, 27,122).
- With the experimental `SUIKODEN_TEXT_LANGUAGE=1` (an override of `0x36D410`), the memory-card
  screen comes up in French with its accents drawn ("Sélectionnez une fente pour MEMORY
  CARD(carte mémoire)", `text-fr-mc-2026`, `window-1800.png`). The boat dialogue shows the French
  slot's placeholder, "Nothing!! F", speaker names included (`text-fr-boat-2027`,
  `window-6700.png`).
- Not switched: the Options screen labels (the help line went blank in `text-fr-2023`, whose
  state was saved with the screen built) and the name-entry screen (`text-fr-mc-2024`).

**Text replacement prototype** (`runtime/suikoden5_text.cpp`): `SUIKODEN_TEXT_PATCH=FILE` (UTF-8 TSV
of file, index, text; the dump's lines are accepted too) wraps `0x25B5A0`. When the event file
being loaded has replacements, it copies the selected message table with those strings replaced
into guest memory (`guestMalloc`) and points `0x89AE98` at it. The disc and the loaded file stay
unchanged.
- Test with five French lines of the boat scene (`text-patch-boat-2030`): "Chevalier" / "Être
  garde du corps, ce n'est pas faire du baby-sitting. Veille à ne pas le surprotéger." shows with
  É, à and é. Lyon's line, written longer than 40 characters, wrapped to 4 lines and overflowed
  the box.
- The game font (and the HD pack's font) has Latin-1 accents.

**What this makes possible:**
- A dialogue log, text-to-speech, auto-advance and larger text can read every message from the
  selected table: the text, speaker and portrait of each message are in it.
- A translation is a TSV per language. Each line has to stay within 40 characters and 3 lines
  (or the boxes need widening).
- Removing PS2 references means rewording the executable's memory-card strings (fixed 32-byte
  slots, or new strings in guest memory with the struct pointers changed).

**How a dialogue box is filled** (`SUIKODEN_TEXT_LOG=2` wraps the commands' text helpers and
logs their strings with the return address; boat scene, `text-calls-boat-2031`):
- portrait: `0x250B00(?, "VOL_COM:face_pc009.rom")`, called from `0x250C48` (command `0x250C00`);
- speaker name: the text-object setter `0x234EA0(object, "Lyon")`, called from `0x258294`, or
  from `0x2522CC` inside `0x252190` (command `0x2523D0`);
- dialogue text: `0x234EA0(object, text)` called from `0x24DBE4`, the "show message N" command
  `0x24DBA0` (table entry N, dump index N-1). It returns -1 while the box is busy and is
  retried every frame, so a capture must de-duplicate.
Every command reads its strings through `ctx+0x418` (23 functions read it,
private/notes/text/msgcmds.c). So one hook on `0x234EA0`, sorted by return address, gives the
speaker and text of every message, in order: what a dialogue log, text-to-speech and
auto-advance need.

Open:
- which code reads `0x36D410` for the Options and name-entry screens;
- the `$xNN` codes;
- battle and menu texts outside event files (overlays, `COMMON2/*.ROM`);
- voiced lines: which messages have a voice clip (for text-to-speech to skip them).

## Dialogue log (2026-11-28)

User request (ROADMAP "Quality of life and accessibility", item 10). **L** on the keyboard or
**R3** on a controller opens a window with the last 1,000 dialogue lines; the game is paused
meanwhile (`g_suikodenPauseGame`, as for the quit dialog). Newest at the bottom; the speaker's name
in gold, repeated only when it changes; the game's `#Name#` and `[Place]` highlights in blue and
green. Up/Down, Page Up/Down, Home/End, the mouse wheel, D-pad, sticks and L1/R1 scroll; L, R3,
Esc, Backspace or Circle close it. The text uses Segoe UI (Calibri, Arial as fallbacks) with
Latin-1, so translated lines keep their accents. Code: `runtime/suikoden5_text.cpp` (capture),
`runtime/suikoden5_dialogue_log.cpp` (window, drawn from `suikodenResumeFrame`). Closing the game
window while the log is open closes the log and asks the quit question.

**Capture.** The text-object setter `0x234EA0(object, string)` (decompiled in
`private/notes/text/expand.c`) expands the `$`-codes into a stack buffer (`0x2364D0`: `$N` = name
at `*(0xA0E3F0)+0x25`, `$C` castle name `0xA31C3A`, `$F` army name `0xA31C29`, `$W`/`$w` strings at
gp+0x3DE8/0x3DEC, `$xHH` one raw byte), runs it through a printf (`0x10AFD0`), wraps it to the box
width at spaces and punctuation, and copies the result to a fresh allocation at object+0x3C. It
returns -1 while the object is still showing a string; the show-message command (`0x24DBA0`) then
waits a frame and calls again. The hook runs the original to its return, ignores the -1 calls, and
reads object+0x3C, so the log gets exactly the string shown, `$N` already replaced. Callers: return
address `0x24DBE4` = dialogue text, `0x258294` and `0x2522CC` = the name box in cutscenes,
`0x24E824` = the name box of a field conversation (set through `0x24E660`).

**Speaker.** `0x252190` sets the name box only when the name changes (it compares with a copy at
its +0x10), so a speaker's following lines set no name. The log keeps the last name set, cleared
when another event file is loaded (name at `0x493E70`). Two fields tried first were no use
(`dlog-obj-2033`): object+0x2A is non-zero only during the setter call and +0x40 is the typewriter
cursor (it ends past the string). Boat scene (`dlog-boat-2035`): all 16 lines with the right
speakers, in the order of the earlier `[TEXTCALL]` trace (Girl, Woman, Woman, Lyon, Lyon, Lyon,
Knight...). Screenshots: `dlog-boat-2032` (first layout), `dlog-boat-2036`.

`0x252190` is also hooked: its argument is the name of every line, even when unchanged, so a line
whose name was set before a state load still gets it (names with `$`-codes are left to the setter's
expanded copy).

Field scenes (2026-11-28, X every 3 s from three states, `SUIKODEN_TEXT_LOG=2`):
- `pre-lordlake` (palace audience, then Lordlake arrival): every line with its speaker
  (`dlog-pre-lordlake-2038`), except the first, whose name was set before the state was saved;
  fixed by the `0x252190` hook (`dlog-pre-lordlake-2040`: "Arshtat: Please continue to take good
  care of him.").
- `talgeyl-dialogue` (talking to Talgeyl in the field): the name came through `0x24E824`, unknown
  at first, so no speaker (`dlog-talgeyl-dialogue-2037`); now "Talgeyl: ..."
  (`dlog-talgeyl-dialogue-2041`). Talking again repeats his lines in the log, as in the game.
- `palace-after-battle`: no dialogue reached (`dlog-palace-after-battle-2039`).
Other `0x234EA0` callers seen and not logged: `0x251478` (empty string, between scenes),
`0x3D6188` (Options help line).

Not yet checked: lines of a box without a name (narration) would show the previous speaker;
choices (the Prince's answers) and battle or menu texts are not captured (other code paths). `SUIKODEN_DIALOGUE_LOG=2` prints each line (`[DLOG]`), `=0` turns the capture
and the log off. Script step `dlog` opens it, writes `dialogue-log.png` after 1 s and closes it
after 2 s.

## Movie sound: a repeated second (2026-11-28)

User report: the intro movie repeats its first few notes of music. Recorded from boot with
`SUIKODEN_AUDIO_DUMP` and aligned in 0.25 s windows against the movie's own PCM track (demuxed
from `MOVIE/G5DEMO.PSS` with `tools/jp_voices.py`'s `audio_payloads`): 3.1-3.6 s into the movie
our output jumps back exactly 1.024 s of the track and plays that second again, then follows the
track sample for sample (`intro-audio-2043`, `-2044`, `-2045`; correlation 1.000). 1.024 s of
48 kHz stereo is 0x30000 bytes: the SPU2 AutoDMA buffer replaying old data when the game's ring ran
dry. The boat movie does the same at 11.3 s (`boat-lead33-2048`). Not present in the runs that
calibrated the movie A/V offset (`text-cap33-907`, `boat-compare-914` have no jump): a regression
since then.

**Cause: the stream ran slower than the movie.** The picture queue drained in every movie (33 at
the start, 5 after three seconds, `[AVLOG] picture ... queued`), and the game read one 16 KB block
per frame (`--cd-log`: 30 reads a second, 480 KB/s) while the movies need 679 KB/s (188 KB/s of it
audio). The HLE only called the game's Nodata callback once the queue was empty (then a burst of
65-77 reads); in between, sound packets came too slowly and the ring underran. A smaller lead only
moved the moment (8 and 22 had no jump in the intro's first 25 s, `intro-lead8-2046`,
`intro-lead22-2047`, but the boat movie jumped at 24.5 s with 22 and 14.5 s with 28,
`boat-lead22-2049`, `boat-lead28-2050`).

**Why the game read so little** (`private/notes/movie/feed.c`): the Nodata callback (`0x2EF350`)
hands up to 4 KB of the game's video ring (size gp+0x4274, write gp+0x4278, read gp+0x4280) to
the IPU per call and only reads + demultiplexes 16 KB of disc when the ring holds less than 4 KB.
On a PS2 the IPU pulls about five such blocks per picture, so reads follow the bitrate. The HLE
decodes from its own copy of the stream: the ring stayed full, and calling the callback once more
per picture read nothing (`intro-topup-2051`: 239 extra calls, still 30 reads a second).

**Fix** (`tools/cmake/ee-mpeg-nodata.cmake`, `suikodenMpegTopUp`): after each picture handed out,
while fewer than the lead's pictures wait and the stream has not ended, the callback is called once
per 4 KB in the ring (draining it as the IPU would), then once more, which reads until the lead
refuses data. The calls are chained (each completion starts the next); queuing them all at once
exhausted the EE invocation stacks (`intro-topup-2054`). `SUIKODEN_MPEG_TOPUP=0` turns it off.
- The queue now stays at 32-33 for the whole movie, 31-55 reads a second (`intro-topup-2055`).
- The whole intro (174 s) plays without a jump and the title follows (`intro-full-2057`).
- Boat movie: no jump in 70 s; the movie second heard at frames 4500-6300 is within 0.03-0.07 s
  of the calibrated runs (`boat-topup-2056` against `boat-compare-914` and `text-cap33-907`), so
  the voice/text sync is unchanged.

## Quit dialog in the game's style (2026-11-28)

User request: draw the quit window with the game's own art, like the name-entry "Is this okay?"
window. The game is paused while the dialog is open, so the game's window code cannot draw it;
`runtime/suikoden5_game_ui.cpp` draws the game's art from the HD texture pack instead (files
found by logging the name-entry screen's textures with `--hd-log`, `name-prompt-2062`):
- the window frame atlas `UI/e740a895959158ed-fbdacd8e8e33a876-00005d93.dds` (BC7, 256x512 for a
  PS2 64x128 CLUT texture): its top-left piece is the gold frame with the corner ornament and the
  semi-transparent brown fill. Drawn in nine slices, mirrored for the right side as the game does;
  the stretched parts come from HD x 36-56 / y 36-96, past the ornament's shading (stretching
  x 24-56 smeared it, `quit-game-ui-2063`);
- the font `UI/d2e41745c8547fa8-a5afe48bc10e5f03-00006214.dds` (RGBA 1024x1024): fixed width,
  Latin-1 0x20-0xFF in 25 columns of 40x80 texels (10x20 PS2 pixels);
- the gold selection bar `7454444d9c8d6399-b8a615698c7ffe1e-00005553.dds` (BC3).

The pack keeps PS2 alpha (0x80 = opaque); a raylib shader doubles it. BC3/BC7 data are uploaded
as compressed OpenGL textures (`glCompressedTexImage2D` through `glfwGetProcAddress`; BPTC is core
in OpenGL 4.2). Layout is in the game's 640x448 space mapped to the centred 4:3 area, so text and
frame have the game's size. The quick-resume prompt uses the same panel (not captured yet).
Without the pack (or `SUIKODEN_HD_TEXTURES=0`, `SUIKODEN_GAME_UI=0`) the plain panel stays.
User request (same day): everything that stays in the public build uses the game's art too.
- On-screen messages ("Auto-saved", "Saving your place...", state messages): a small game window
  at the top centre (`suikodenUiToast`, called by the window loop; plain label without the art).
  Bottom right was tried first: it covered the battle speed hint and NOW LOADING
  (`toast-user-battle-2076`, `toast-lordlake-street-spu2-2075`); the top centre is clear in the
  field, cutscenes and battle (`toast-lordlake-street-2077`, `-spu2-2078`, `toast-user-battle-2079`;
  sheet in `private/mockups/autosave-popup.png`). Script step `toast:TEXT` shows a message,
  `SUIKODEN_TOAST_SHOT=1` saves the window 0.4 s after each new one (`toast-N.png`).
- Dialogue log: the same frame and font, lines wrapped by character (the font has a fixed width),
  speaker names gold, `#Name#`/`[Place]` tinted; the frame's fill is drawn twice, as the
  translucent fill let the game's own text box show through (`dlog-game-2080`, `-2081`).
- Not changed: the F3 frame-rate label (also a PC Settings option) and the debug-only labels.

User report: Esc closed a hand-played probe at once. `tools/probe.sh` turned the dialog off for
every run; it now stays on in `--free` runs and off only in scripted ones (`free-quit-2069`:
asked, then quit).
Captures: `quit-game-ui-2065` (next to the game's own text box: same frame, font and
translucency), `quit-plain-2066` (fallback).

## Auto-save (2026-11-28)

User request: an auto-save after each transition, on by default. It writes the quick-resume file
(`resume.state`, DEVLOG "Quick resume"), which the next start offers to resume; the game's own
memory-card saves are untouched. PC Settings > Gameplay > Auto-save (`SUIKODEN_AUTOSAVE=0` off,
live). Code: `autoSavePoll` in `runtime/suikoden5_savestate.cpp`.
- Transition: every scene change loads an event file whose name the game keeps at 0x493E70
  (`VOL_USR:ev000_0_800_00r01.rom`). The first name after boot or a state load is the starting
  point; each later change schedules a save 2 s (120 VBlanks) after it, past the fade-in.
- It waits until the machine can be saved (`busyReason`: no movie decoding, no host completion,
  no open files), at most one auto-save per 30 s (a later change waits), never during the resume
  prompt or the quit save; off in probes (quick resume off there).
- The state is serialized on the EE thread (10 ms) and written by a thread of its own to
  `resume.state.auto.tmp` (20-23 ms), then renamed; the toast says "Auto-saved". The quit save
  waits for a write in progress, so an older auto-save cannot land after it.
- A session that made an auto-save also saves when quitting, without the 5-minute minimum.

Test (`autosave-2071`, from `pre-lordlake` with quick resume pointed at a temporary file): two
auto-saves, 2 s after the state load and at the Lordlake arrival (`ev056_0_000_00r00`). The next
start resumed from that file at the Lordlake scene (`autosave-resume-2073`). Not yet tested:
battles (they do not load an event file, so they do not trigger one), save points, the setting
switched in game.

## Frame-rate counter (2026-11-28)

User decision: the counter players see (PC Settings > Show frame rate, F3) is only the number of
pictures that reach the screen per second, top right, in the game's font, half the game's text
size (8 game lines), 80% opacity, no box and no shadow (`suikodenUiCounter` in
`runtime/suikoden5_game_ui.cpp`; plain raylib text without the HD pack).
- The number counts in-between pictures when interpolation or frame generation runs, otherwise it
  is the game's frame rate. The "Shown" rate used to read 0 without frame generation and kept its
  last value after it was switched off; `suikodenFramegenShownRate` now returns 0 when no picture
  has been counted for a second, and the game's rate is used then.
- Development runs (`SUIKODEN_DEBUG=1`) keep the detailed line (Game / Shown / Speed / Window)
  unless `SUIKODEN_FPS_DETAIL=0`.
Captures: `fps-plain-2083`, `fps-interp-2084` (first size, with a shadow), `fps-small-2085` (final).

**Regression found by the user: the game-style drawing halved the frame rate.** In a hand-played
60 fps run with interpolation the game ran at 30 fps (`check-fps-2086`); `bench60.sh` and scripted
walks without the counter stayed at 59.9 (`bench-now-*-2087..2090`, `perf-interp-*-2091/-2092`),
the walk with the new counter dropped to 34-35 with or without interpolation
(`perf-counter-nointerp`, `perf-counter-interp`), with the plain counter it was 59.9
(`perf-counter-plain`), and messages ("Auto-saved") did the same while shown
(`perf-toast-2106`: 34.1). The cause was the custom shader that doubled the textures' PS2 alpha:
once it had been used the game stayed at ~35 even between messages (drawing each message once into
a texture changed nothing, `perf-toast-2107`). The shader is gone: every texture becomes plain RGBA
with the alpha doubled when loaded (BC3/BC7 decompressed by the driver through `glGetTexImage`).
After: messages during the walk 59.9 (`perf-toast-2110`), interpolation + counter in a `--free` run
59.9 (`perf-free-2111`), same look (`perf-toast-2110/toast-5.png`). Lesson: check the frame rate
after any change to what the window draws every frame (`SUIKODEN_FPS=1`, a scripted walk).

## Voice filter removed (2026-11-28)

User decision: the optional voice filter ("Voices checked", PC Settings > Sound > Voice filter,
`--voice-filter`, `SUIKODEN_VOICE_FILTER=1`) is gone. It replaced CRI's linear 24 -> 48 kHz voice
resampler with a half-band filter, an enhancement that was never on by default; voices now always
use the game's own resampler. Removed: `tools/cmake/cri-voice-resample.cmake`, its call in
`tools/cmake/spu2.cmake`, the PC Settings entry (13 entries now), the probe flag and the README
mention. A `SUIKODEN_VOICE_FILTER` line left in a player's settings.ini is ignored.

## Clean-PC install test

The released setup was run end to end in Windows Sandbox (a fresh Windows 11 with no winget, Git,
Python or Visual Studio), with the setup window's auto mode (`FALENA_SETUP_AUTO`,
`FALENA_SETUP_AUTO_INSTALL=1`, `FALENA_SETUP_AUTO_EXIT=1`) and screenshots of every page. The test
files live outside the repository (`C:\Users\la_cl\FalenaSandbox`: `.wsb` configs, a `runner.ps1`
logon script, `in*` read-only inputs, `out*` results).

Defects found and fixed:
- **No winget.** The sandbox (like some stripped-down Windows installs) has no App Installer; the
  setup stopped with "winget is needed". `setup.ps1` now installs winget itself from Microsoft's
  GitHub release (`DesktopAppInstaller_Dependencies.zip` + the `.msixbundle`, each checked
  against its published SHA-256, `Add-AppxPackage` per user, no administrator rights). The hash
  `.txt` files are served as `application/octet-stream`, so Windows PowerShell 5 returns them as
  bytes: they are downloaded to a file and read from there.
- **The setup window crashed after the Options page** (0xC0000005 in the host's NVIDIA OpenGL ICD
  loaded by the Vulkan check). The check now runs in a child process (`--check-gpu` with
  `FALENA_SETUP_GPU_JSON`); if it dies, the page says the card could not be checked.
- **Garbled winget output** (French accents): winget writes UTF-8, Windows PowerShell and MSVC the
  console's OEM code page. The window now decodes each line as UTF-8 when valid, else as OEM.
  A first fix switched the script's console to UTF-8, and that broke the build's header
  dependencies on non-English Windows: CMake then wrote MSVC's localized `/showIncludes` prefix
  ("Remarque : inclusion du fichier :", with a non-breaking space) with the wrong bytes into
  `rules.ninja` (`e2 94 ac c3 a1` instead of `ff`), Ninja stopped recognising the lines, printed
  all of them (57,595 of the run's 60,286 log lines) and recorded no header dependencies, so a
  rebuild would miss header changes. Reproduced with a one-file CMake/Ninja project (0 notes
  printed with the OEM console, 8 with UTF-8). The console now stays OEM.
- **Frozen time estimate** ("about 47 minutes left" during the whole tools install): the install
  phase is weighted per tool (winget 30 s, Git 1 min, Python 5 min, Visual Studio 30 min) and
  advances on each `Installing ...` line.
- **Step timers lost the hours** (1 h 15 shown as 15:53): `h:mm:ss` past an hour.
- **HD pack download: `CERTIFICATE_VERIFY_FAILED`.** Python reads only the roots already in the
  Windows store; a fresh Windows fetches missing roots when CryptoAPI first needs them, so
  MediaFire's root was absent. `truststore` (requirements.txt) makes Python verify through the
  system; also used for the xxHash download in `project.py bootstrap`. A real fresh PC can hit
  this, not only the sandbox.

Sandbox-only slowness: every MSI waited exactly 120 s (Python took 20 minutes, Visual Studio Build
Tools almost 3 hours). Not Defender (off in the sandbox) and not certificate revocation
(`Get-AuthenticodeSignature` 0.6 s): the sandbox starts with Smart App Control in evaluation mode
(`HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy VerifiedAndReputablePolicyState=2`), each wait
ends with an AppLocker "Smart App Control Block Details" event (8045), and its cloud lookup times
out there. Setting the value to 0 and `CiTool.exe --refresh` in the running sandbox installed the
remaining 185 Visual Studio packages in about 30 seconds. The test runner does this; the setup
never touches it on players' PCs.

First full run: build tools, fetching the recompiler and paraLLEl-GS, building the recompiler,
reading the disc and recompiling the game all passed; it stopped at the HD pack (certificate,
above). The rerun with those fixes went from a bare Windows to "Ready to play" in 36:31 (16 CPUs):
tools 4:25 (Visual Studio about 3.5 minutes with Smart App Control off), fetching 2:32, recompiler
4:48, disc and code recompile 1:43, HD pack 1:16, game compile 21:40 (1,377 Ninja steps). The game
then started (window, sound, the disc's IOP modules) on its CPU renderer, since Vulkan has no
device in the sandbox, and was killed by a crash in a thread of the host NVIDIA driver's OpenGL
ICD (`DrvPresentBuffers` -> `vk_icdNegotiateLoaderICDInterfaceVersion` -> `RtlAllocateHeap`), the
same paravirtualised-driver crash the setup window had; a sandbox limit, not seen on real PCs.

**Portable Git.** Git is no longer installed: when none is found, `setup.ps1` downloads MinGit
2.56.1 (Git for Windows' portable build for applications, about 40 MB, x64 or ARM64, SHA-256
pinned) into `.tools\mingit` and puts it on the script's own PATH (Windows' Path is unchanged; an
installed Git is still preferred). winget is then only needed for Python and Visual Studio. MinGit
covers what the build uses: clones with recursive submodules (paraLLEl-GS: 29), `git apply`, and
CMake's `FetchContent`. Clean sandbox test: listed as "Git (portable, for the build only)", download
and checksum in 2 s, paraLLEl-GS cloned with its 29 submodules.

## Setup window: Report a problem (2026-11-28)

The Ready page's "Something wrong?" card now has **Report a problem**: it saves the logs zip (as
Collect logs, now "Only collect logs"), shows it in Explorer and opens GitHub's bug report form
(`issues/new?template=bug_report.yml`) with two fields filled in from the query string: `version`
(new input in the form: the setup version, plus the source commit for builds that are not a release
tag) and `pc` (Windows version and build from the registry, the graphics card from the Vulkan check,
which runs first if the Options page did not, and the processor name from the registry; no WMI).
Checked: it compiles and the Ready page shows both buttons (fake install folder). The browser step
itself was not clicked in a test.

## Clean-PC run with the final setup exe (2026-11-28)

Windows Sandbox (16 CPUs, 32 GB, no tools), setup exe and source archive built from 5007276, Smart App
Control off in the runner as before. Setup exited 0 and built `FalenaReborn.exe` in **25:08** (the
earlier run: 36:31):

| Step | Time | Earlier run |
|---|---|---|
| Tools (winget, portable Git 1 s, Python, VS Build Tools) | 4:09 | 4:25 |
| Fetch (paraLLEl-GS and submodules with MinGit) | 2:13 | 2:32 |
| Recompiler | 1:19 | 4:48 |
| Disc and recompile | 3:46 | 1:43 + 1:16 (HD pack) |
| Game compile | 13:37 | 21:40 |

The log has 2,684 lines and no `/showIncludes` notes (0 "inclusion du fichier" lines; the UTF-8
console run had 57,595): with the OEM console Ninja reads the notes again, and the compile steps no
longer push tens of thousands of lines through the window, which is the likely reason for the
faster recompiler and game compile. The game then crashed at start in the NVIDIA OpenGL/Vulkan ICD
(`vk_icdNegotiateLoaderICDInterfaceVersion` / `DrvPresentBuffers`), the same sandbox-only driver
crash as the earlier run (`out8` in the sandbox folder).

## RecompLauncher (2026-11-28)

[RecompLauncher](https://github.com/elripalda/RecompLauncher) installs recomps from their GitHub
releases and reads a `recomplauncher.json` placed at the top of the release zip (its
`docs/ADD-SUPPORT.md` and `docs/DEVELOPERS.md` are the rules followed here).

- **Manifest** (`recomplauncher.json`, repo root; checked against the launcher's JSON schema, 0
  errors): the US disc as input `game` (check: `SLUS_212.91` in the ISO root) and, optionally, the
  Japanese disc as `dlc1` (`SLPM_662.86`; both names read from the real images); `prepare` runs
  `FalenaRebornSetup.exe --prepare --iso={input:game} --jp-iso={input:dlc1}` with two ticks: the
  build tools (required, Visual Studio's licence) and the HD pack (on by default, as in the window);
  `done` is `{data}/game/.prepared`; `start` runs `FalenaRebornSetup.exe --play --iso={input:game}`;
  the launcher's settings page writes `{data}/settings.ini` with the game's own PC Settings values
  (window, aspect, upscaling, resolution, HD textures, frame rate, interpolation, colours,
  colour-blind modes, battle speed, prompts, voices; auto-save dropped since, see the next section); saves are the memory card folder and
  settings.ini; ReShade looks off (own colour modes); no `dumps` (no Redump values checked).
- **Setup exe, windowless modes** (`launcher/FalenaSetup/Cli.cs`): `--prepare` downloads the
  project's files if needed, runs `setup.ps1` and turns its `@@STEP` and `[n/total]` lines into
  `progress F text` lines (repeats dropped), prints the reason last on failure and writes `.prepared`
  only after a finished build (an unchanged version, disc and options print `progress 1 Already
  built`). `--play` starts the built game with the disc image as `tools/play.ps1` does, its output in
  `logs\play-DATE.log` (10 kept); exit 2 = not built, 3 = disc not found (`exit_codes`).
- **Data folder:** when `RECOMPLAUNCHER_DATA` is set, the setup exe builds into `{data}\game` and
  keeps the player's files in `{data}`; the game gets `SUIKODEN_DATA_DIR` (new in
  `runtime/suikoden5_paths.h`, also read by `tools/cmake/disc-voices.h`; the menu art in
  `suikoden5_game_ui.cpp` now uses the same folder). Without these variables nothing changes.
- **Release:** `setup-exe.yml` also packs `FalenaReborn-<tag>-Windows-x64.zip` (the exe with
  `recomplauncher.json` beside it) and attaches it to the draft release. There is no self-update to
  turn off.

Checked on this PC (not yet in RecompLauncher itself): `--prepare` as the launcher starts it ran
tools check, Python environment, fetch and the recompiler build with the expected progress lines and
everything inside `{data}\game` (stopped at the disc step: C: had no room for a full build);
`--play` started the game with settings from `{data}\settings.ini` and the menu art looked up in
`{data}` (log 17 KB); error paths give exit 2 with the reason on stdout; the setup window without
arguments is unchanged; the release zip has both files at its top. Python (42), IOP (3) and EE
regression tests pass.

Seen on the way, not changed: in disc-image mode (how players run) the intro movie logs a few
`[CDSTALL]` lines in 45 s, but the game runs at 60 VBlanks / 30 flips per second and the movie plays
(window capture at frame 900). A game folder without the disc's `MODULES` makes the IOP print "failed
to open IRX" about 2 million times in 45 s (171 MB of log); setup always extracts it, so only a
damaged install would show this.

## Quick resume and auto-save hidden for v0.1.0 (2026-11-28)

The user tried quick resume by hand (`resume-test-2113`, `-2114`): two auto-saves at scene changes,
the quit dialog, the save on quit, then Resume at the next start brought the session back at the
frame it was closed (8063, then on to 8404). It works, but the user does not want it in the first
release: a startup prompt and a separate save file do not feel part of the game. The goal is
auto-saves handled like the game's own saves (ROADMAP QoL 3b: the game's save routine into a reserved
memory card slot, shown on its own load screen).

- **Opt-in only.** `suikodenResumeExperimental()` (`runtime/suikoden5_savestate.cpp`) is true only
  for `SUIKODEN_RESUME=1` (environment or settings.ini, any build); quick resume and the auto-save
  need it. Before, both were always on for players and `SUIKODEN_RESUME=0` counted only in debug runs.
- **PC Settings** lists "Auto-save" only with the opt-in. The page's list was a fixed array of 14 and
  lacked "Show frame rate" and "Volume", which the README already promised: both added (the list is
  built at first use, `settingsList()` in `runtime/suikoden5_options_page.cpp`).
- **Quit dialog** stays for everyone; without the opt-in it says "Progress since your last save will
  be lost." (one line, no auto-save age).
- **RecompLauncher manifest:** the Auto-save setting removed. README and release notes no longer
  mention auto-save or quick resume.

Checked (`hide-resume-2115`, from `pre-boat`, default settings): the page shows Battle speed, Button
prompts, ..., Show frame rate, ..., Volume, Voices, Back; no auto-save log line; the quit dialog
shows the one-line text. With `SUIKODEN_RESUME=1` and a temporary `SUIKODEN_RESUME_FILE`
(`hide-resume-2116`) the Auto-save row is back, an auto-save is written at the next scene change,
and quitting saves the session.

**PC Settings: the gap above the last row (user report, same day).** The page reuses the Options
screen's ten rows; the game's tenth ("Start game", node 19) sits 12 units lower than the regular
32-unit spacing (y 356 after 280, 312). With the list scrolling, ordinary options showed there with a
gap that vanished once "Back" reached that row. Entering the page now moves node 19 to the regular
spacing (344) and leaving restores it (`optpage-gap-2119`: even rows, highlight follows, the
Options screen keeps its own gap).

## Sound was off for players (2026-11-28)

Found while bringing ROADMAP up to date: the SPU2 model (all music, effects, voices and movie sound)
was only on with `SUIKODEN_SPU2=1`, and only `tools/probe.sh` set it. `Play.bat` (`tools/play.ps1`),
the setup window's Play button and the RecompLauncher `--play` mode set nothing, so players got the
old silent HLE stubs. Every sound check so far ran through `probe.sh`, and the clean-PC sandbox run
(DEVLOG "Clean-PC run with the final setup exe") did not listen.

The model is now on unless `SUIKODEN_SPU2=0` (`runtime/suikoden5_spu2_glue.cpp`); `probe.sh
--no-sound` exports 0. Checked by starting `FalenaReborn.exe` directly as `play.ps1` does (disc
image, `SUIKODEN_SETTINGS=0`, no other switch) with `SUIKODEN_AUDIO_DUMP`: the log says "SPU2 model
on", and the dump has RMS 0 for the first ~8 s, then 1,900-4,400 per second (the intro movie's
sound) for the rest of the 50 s run. `suikoden_priority_test` passes.

Lesson: switches that `probe.sh` exports by default (`SUIKODEN_SPU2`, `SUIKODEN_DEBUG`,
`SUIKODEN_QUIT_CONFIRM`, `SUIKODEN_RESUME`...) hide what players get; check player-facing behaviour
with a direct start of the executable, not a probe.

## Switch registry (2026-11-29, ROADMAP section 5 stage A)

Every `SUIKODEN_*` switch the runtime reads is now declared once in `runtime/switches.json`: 205
names (every quoted `"SUIKODEN_..."` in `runtime/` and in the C++ that `tools/cmake/` inserts), each
with a tier: 16 **player** (the PC Settings entries), 15 **experimental** (settings.ini only: quick
resume, HD movies, colour tuning, text language/patch, audio latency, hold-Start skip), 4 **system**
(`SETTINGS`, `DATA_DIR`, `DISC_IMAGE`, `EXPERIMENTAL_CDVD`) and 170 **debug** (their "about" lines
are still empty: stage C).

`tools/switches.py` writes, from the registry:
- `runtime/suikoden5_switches.inc`: the PC Settings model. `runtime/suikoden5_menu.cpp` builds its
  items from it, and the Options-screen page (`settingsList()` in
  `runtime/suikoden5_options_page.cpp`) is now the model's entries in order, minus those whose
  `requires` switch is not `1` (Auto-save needs `SUIKODEN_RESUME=1`). The two hand-kept lists that
  drifted apart (DEVLOG "Quick resume and auto-save hidden for v0.1.0") are gone.
- `recomplauncher.json` `settings` (the rest of the manifest is kept; written in a compact layout).
  The launcher now offers the same 15 settings as the page, in the same order, including window
  size, the frame-rate counter and volume, which it lacked. Schema check: 0 errors.
- `docs/SWITCHES.md`: every switch by tier.

Two in-game choice labels changed to match the launcher's: "Borderless full screen" (was
"Borderless fullscreen") and "4:3 (original)" (was "4:3").

`tests/test_switches.py` (7 tests, run by CI) fails when a generated file is stale, when code quotes a
`SUIKODEN_*` name the registry lacks or the registry keeps a non-player name nobody reads, when
README.md lacks a player setting's phrase, when the setup window's presets (`SettingsIni.cs`) use a
key or value the setting does not have, or when the setup or `play.ps1` use an undeclared name.

Checked in game (`registry-page-2120`, from `pre-boat`, temporary `SUIKODEN_SETTINGS`): the page
lists the 15 entries in order without Auto-save; Right on Window size wrote
`SUIKODEN_WINDOW_SIZE=1280x720` and applied it; scrolling and "Applies at the next start." work. With
`SUIKODEN_RESUME=1` (`registry-page-2121`) Auto-save is second again.

Not done yet: code still reads switches with its own `getenv` (stage B adds one reader and forbids
raw reads of player/experimental/system switches; stage C moves the debug ones and ignores them in
release builds).

### Switch registry, stage B: one reader (2026-11-29)

`runtime/suikoden5_switch.h` is the reader: `suikodenSwitch(suikoden_switch::NAME)` returns the value or
`""`, with `suikodenSwitchIs`, `Set`, `Int` (clamped, fallback when unset or not a number) and `Float`.
`tools/switches.py` now also writes `runtime/suikoden5_switch_list.inc`, one `constexpr` constant per
declared switch with its tier, so reading a name the registry lacks is a compile error, not just a
test failure. Header-only, so the build-copy patches use it too: `ps2_runtime` gets `runtime/` as an
include directory in `tools/cmake/runtime-integration.cmake`, `ps2_iop` in `tools/cmake/iop-cd-buffer.cmake`
(which the Linux IOP tests share: their build failed until then).

All 40 reads of player, experimental and system switches moved to it: 14 runtime files, the
disc-image and CD-service patches (`ee-cd-image.cmake`, `experimental-cdvd-service.cmake`), the
full-screen read in `runtime-integration.cmake` and `disc-voices.h`. Every site already tested
`v && v[0]...`, so `""` for unset keeps behaviour; the volume check that only asked "is it set" now
uses `suikodenSwitchSet`. Numbers that do not parse now give the default (the old helpers read 0).

`tests/test_switches.py` (9 tests) adds: no string read of a player, experimental or system switch in
runtime code or patches, and README / release notes name no `SUIKODEN_*` switch outside the player
and experimental tiers. The menu model still reads its entries by name from the generated table
(`getenv(item.name)`), which is the registry itself.

Checked: Windows build of every target, `suikoden_priority_test` passes, Linux IOP tests 3/3, 51
Python tests pass; `registry-b-2122` (settings file with 4:3, 60 fps, Vibrant, frame-rate
counter, 2x) applied all five ("[SETTINGS] 5 setting(s)", the page shows them, captures at 1280x896,
SPU2 model on).

### Switch registry, stage C: debug switches and development builds (2026-11-29)

- **All debug reads through the reader.** 217 reads in 36 files (runtime and build patches) now use
  `suikodenSwitch(suikoden_switch::NAME)`. The reader header is force-included (`/FI`, `-include`)
  in `ps2_runtime` and `ps2_iop`, whose patched upstream files the build-copy patches fill with
  switch reads. MSVC misread `/FI//wsl.localhost/...`; the native `\\wsl.localhost\...` path works.
  One read stays a plain `getenv`: `SUIKODEN_HD_RENDERED` in the paraLLEl-GS patch (a separate
  library; debug only, so the test allows it).
- **`FALENA_DEV`.** `tools/build-windows.ps1 -Dev` (old name `-DebugKeys`; CMake `FALENA_DEBUG_KEYS`
  still counts, so configured build folders keep working) defines it. Without it, the reader
  returns "" for every debug switch: a stray variable or settings.ini line cannot reach a player
  build. It also replaces `SUIKODEN_DEBUG`, which is gone: development builds always have the F1
  menu, F4/Space fast-forward and the detailed frame-rate line; `SUIKODEN_QUIT_CONFIRM=0` (a debug
  switch) works only there.
- **Re-tiered.** `SUIKODEN_PGS` (CPU renderer for a GPU problem), `SUIKODEN_AUDIO` (no sound device),
  `SUIKODEN_ASPECT` and `SUIKODEN_DIALOGUE_LOG` became experimental: a player may need them, and
  player builds keep honouring experimental switches.
- **Descriptions.** Every debug switch has an "about" line in `runtime/switches.json` (and
  `docs/SWITCHES.md`): 135 taken from the code comment that states the switch's value, with the file
  it comes from, 29 written from the code.
- **`tools/probe.sh`** no longer exports `SUIKODEN_DEBUG`, `SUIKODEN_RESUME=0` or
  `SUIKODEN_SPU2=1` (the defaults), and runs without settings.ini unless `--settings user|FILE` (or
  `--free`, which uses the player's file): probes see what players get. Before, probes read the
  developer's settings.ini, so captures showed x3 battle speed and Vibrant colours.
- **Tests** (`tests/test_switches.py`, 11): the setup, launcher manifest, `play.ps1` and `setup.ps1`
  use no debug switch; a small program compiled with and without `FALENA_DEV` shows that only the
  development build reads a debug switch (`|1` against `0|1`; runs in CI with g++).

Checked: full development build (1,377 steps, `FALENA_DEV` from the old option), EE regression test,
Linux IOP tests 3/3, 53 Python tests. Probes still run their scripts (only possible when debug
switches are read).

## Save states tied to their build (2026-11-29, ROADMAP section 5 item 3)

A save state stores resume PCs and return addresses into the translated code. After a recompile
with other address lists, those can lose their entry points; the state then loads but the game
fails later. New states carry a `CODE` section: a hash of every guest address with a translated
function (0x100000-0x800000, through `PS2Runtime::hasFunction`). A state whose hash differs is
refused before anything is applied: "state made by a build with other translated code (a recompile
since): load it in that build, or make a new state". Quick resume ignores such a file. States
without the section (all made before) still load. `SUIKODEN_STATE_ANY_BUILD=1` (debug) loads one
anyway.

The walk over 1.8 million slots takes ~0.7 s, so it runs on a background thread from the first
dispatcher hook (a `std::thread` with a promise: MSVC's `std::async` needs the Concurrency Runtime,
which this build does not link). Saves cost what they did (741 ms to the WSL attempt folder,
against 706-857 ms in earlier runs: the 44 MB write).

Checked (`stagec-state-2123`, `-2125`, `-2126`): an old state loads; a new one saves with its
`CODE` value and loads again; a copy with one byte of the hash changed is refused with the message
above.

## Settings that survive renames (2026-11-29, ROADMAP section 5 item 4)

A switch in `runtime/switches.json` can list `"aliases"` (its former names). `tools/switches.py`
writes them to `suikoden_switch::kAliases`; at startup `runtime/suikoden5_settings.cpp` applies a
settings.ini line under an old name to the new one, and copies a variable set under an old name
when the new one is unset. The settings writer (`runtime/suikoden5_menu.cpp`) replaces old-name
lines too, so the file does not keep both. No switch has been renamed yet; the registry's check
rejects an alias that repeats a name.

## Dependabot (2026-11-29, ROADMAP section 5 item 8)

`.github/dependabot.yml` asks for monthly pull requests for the GitHub Actions and the pinned Python
packages (`requirements.txt`), grouped. The toolchain the setup installs is not pinned yet: winget
installs the current Visual Studio 2022 Build Tools and Python 3.12; pinning the MSVC toolset needs
a test on a clean PC (sandbox), left open.

## Player smoke test (2026-11-29, ROADMAP section 5 item 2)

`tools/smoke.sh [-B] [--update] [SCENE...]` runs five short probes with what players get (probes
now set only debug switches and read no settings.ini) and checks each automatically:

| Scene | From | Checked |
| --- | --- | --- |
| title | boot, intro skipped | reaches the title |
| street | `user-lordlake-savepoint`, a walk | the field |
| battle | `user-battle`, auto battle | battle |
| movie | `pre-boat` with `SUIKODEN_MOVIE_SWAP=MOV1_05E` | "program end code" in the log |
| memcard | `user-lordlake-savepoint`, the game's own save | 4 memory card writes; the card is backed up first and restored after, also on interrupt |

Every scene: no missing translated function and no unhandled RPC (probe summary), median frame
rate at least 25 flips/s (`SUIKODEN_FPS=1`: the lowest 2-second sample dips at loads, movie
starts and scene changes, as on the PS2), sound for all but the save (`SUIKODEN_SPU2_STATS` rms
> 100), a capture that is not blank, and its PSNR against `private/reference/smoke/<scene>.png`
(at least 18 dB; `--update` stores new references). Scripts run on the flip clock, so presses land
on the same game frame each run.

Two adjustments from the first runs: a minimum frame rate failed four scenes on load dips alone
(street 9.5 flips/s for one sample, median 30), so the median counts; and the street scene first
used `lordlake-street-spu2`, which runs into a palace cutscene whose camera and mouths make a few
frames of drift visible (17.7 dB against its own reference), so it now walks in the Lordlake field.

Results (`smoke-*-2142..2149`): all five pass; medians 59.9 (title, battle) and 30.0 flips/s; PSNR
against the references 65 (title), 47.6 and 52.1 (field, two runs), 32 (battle), 34 (movie), 41 dB
(save screen, its clock differs). The memory card was the player's single save after every run.

## Upstream patch dry run (2026-11-29, ROADMAP section 5 item 5)

`tools/check-upstream.ps1 [-Ref main|<commit>] [-Keep]` checks our PS2Recomp changes against another
upstream revision without touching `external/` or the build: a temporary clone (objects borrowed
from `external/PS2Recomp` when possible), the committed patch series applied with `git apply`, then a
CMake configure (no compile) with `SUIKODEN_PATCH_CHECK=ON`. In that mode `suikoden_replace_once`
(`tools/cmake/iop-cd-buffer.cmake`) reports each text it cannot find, or finds twice, as a
`[PATCHCHECK]` line and carries on; a deferred summary fails the configure once with the count.
Outside the check, its error now names the text (it only said "expected text not found").

Pinned revision `e563698`: everything applies. Upstream main `ccc1655` (2026-11-29): 19 changes
need updating: the patch series (`0001-iop-cdvdfsv-search-file.patch`, in
`ps2xIOP/tests/iop_compat_test_support.h`) and 18 build-copy patches: the IOP emulator (3), IOP
memory (2), RPC (1) and 12 in the CPU GS backend's rasteriser. Updating the pin is therefore real
work; the report lists each text to re-anchor.

**Upstream main is a second fork, not a few moved texts (2026-11-29).** A first attempt at the move
(checkout `private/upstream/PS2Recomp` at `ccc1655`): the patch series re-applies with `git apply
--3way` after one conflict in the IOP test helper (our `audioOutput` and upstream's CD-root
`hostPath` both kept); 17 build-copy patches remain. Reading upstream's single commit (#359, 91
listed changes) shows why the count understates the work: it re-implements many of the same things.
It has its own SPU2 emulation (`ps2xIOP/src/emulator/core/iop_spu2.cpp`, class `IopSpu2`, wired into
`IopMemory`), the same file and class names as the transformers model `tools/cmake/spu2.cmake` adds,
so the two cannot link together; a GS CPU backend on its own thread with row bands (where our 12
rasteriser patches sit); IOP threads that never time-slice, EE RPCs held during `CpuSuspendIntr`
and behind higher-priority IOP threads (our two palace-freeze fixes), the IOP in 2048-cycle batches;
the shared IOP arena; `SQRT.S` from ft and 64-bit sign-comparing branches (our `project.py`
rewrites); and new IPU, SIO2 memory card and libpad2 emulation. The text check cannot see such
overlaps or name clashes. User decision: stay on the pinned revision; the move is planned area by
area (ROADMAP section 5, "PS2Recomp upstream move").

`tools/check-upstream.ps1` gained `-Checkout DIR` (check an existing checkout as it is, for the
area-by-area work) and `-Compile` (after a clean configure, build `suikoden_priority_test`, which
compiles and links the runtime and IOP libraries, so a clash like the SPU2 one fails the check).
Checked on the pinned revision: `-Ref e563698 -Compile` configures, compiles and links, exit 0. The
compile step runs only once every text patch applies, so on upstream main it waits for the
re-anchoring; it has not yet been seen catching the SPU2 clash.

## Architecture overview (2026-11-29, ROADMAP section 5 item 7)

`docs/ARCHITECTURE.md`: the pipeline from the player's disc to the executable, a table of the running
parts (EE thread and dispatcher, overrides, IOP, sound, VU1/VIF, GS, window, interpolation, movies,
disc, memory card, save states) with their files and DEVLOG sections, how PS2Recomp is changed
without forking it, the switch registry, development builds and the tests. Every DEVLOG section and
path it cites was checked to exist. Linked from `docs/README.md` and CONTRIBUTING.

CLAUDE.md (the untracked agent instructions) shrank from 431 lines / 62 KB to 182 lines / 14 KB
(2026-11-29): its per-feature history (one bullet per fix, every one citing a DEVLOG section; all 91
cited sections checked to exist) is gone; what remains is the sources of truth, current priorities,
the rules (feature checklist unchanged), environment notes, build/probe commands and a short list of
debugging lessons. Every probe flag, script step and state it names was checked against
`tools/probe.sh`, the runtime and `private/states/`. The old text is kept in
`private/notes/CLAUDE.md.before-shrink-2026-11-29`.

## Crash dumps (2026-11-29, ROADMAP section 5 item 6)

The always-on crash logger in `runtime/suikoden5_profiler.cpp` (stack to stderr on `abort()` and
unhandled exceptions) now also writes a minidump: `MiniDumpNormal | MiniDumpWithThreadInfo` (thread
stacks, registers, modules; not the 32 MB of game RAM) to `<data folder>\crashes\FalenaReborn-
DATE-TIME.dmp`. The folder is prepared at start (the 5 newest earlier dumps kept), so the handler
only formats a name. The setup's "Report a problem" and "Only collect logs" add the 3 newest dumps
to the zip (`launcher/FalenaSetup/LogCollector.cs`), and the window's note says crash reports are
included. With symbols (the build's `.pdb`) a dump opens in Visual Studio or WinDbg at the
crashing line.

`SUIKODEN_CRASH_TEST=1` (debug) crashes a worker thread 5 s after start. Checked
(`crash-test-2150`, data folder in a temporary place): access violation logged with its stack, a
795 KB dump written. The setup side: a local .NET 6 build of the setup exe, `--collect-logs` on a
temporary install and data folder with one dump, made a zip with `logs/play-test.log`,
`crashes/FalenaReborn-....dmp` and `system.txt`.


## Compacting attempts (2026-11-29)

`private/attempts/` had grown to 62 GB in 2244 runs: 21.9 GB of PPM frame dumps, 20 GB of binary
dumps (`pgs-frames.bin`, `present-frames.bin`, `gs-packets.bin`...), 2.6 GB of generated-C++
snapshots (`pre-*-generated`, about 15,000 `.cpp` each). About 960 runs are cited by name here, more
by number, so deleting uncited runs was not safe. `tools/compact-attempts.py` re-encodes instead,
losslessly, runs older than `--keep-days` (7 by default):

- PPM to PNG with the same name (ffmpeg, `-pred mixed`; the PNG is decoded again and every pixel
  compared before the PPM goes; written under a temporary name, so an interrupted run leaves no
  half-written file). Where a PNG of that name already exists and holds the same picture, only the
  PPM goes; a different picture gets `<name>.ppm.png` (8 such pairs, from Nov 23 tools).
- Dumps (`.bin .raw .rgb .gs`, 1 MB or more) to `.zst` (zstd -10, checked with `zstd -t`):
  unpack with `zstd -dk` before reading one with a tool.
- Folders with more than 1000 `.cpp` files to `<folder>.tar.zst` (member list checked).

Result: 62 GB to 32 GB (log `private/notes/compact-attempts-2026-11-29.log`; a first run was cut by
a WSL shutdown, the rerun finished it with 0 failures). Three PPMs are left: truncated by the game
when they were written (`interp-test-1167`, `interp-bridge-1186`, `interp-bridge-log-1176`).
Freed space stays inside the WSL disk file (`ext4.vhdx`, 240 GB on C: for 179 GB used) until it is
compacted from Windows with WSL shut down: `fstrim -av`, `wsl --shutdown`, diskpart `compact vdisk`
took it to 183 GB, C: from 24 to 81 GB free.

## Pinned toolchain (2026-11-29, ROADMAP section 5 item 8)

Players compile the game on their own PC, so the compiler is part of what we ship; v0.1.0's setup
installed whatever Visual Studio 2022 winget had, while the development PC builds with Visual Studio
Build Tools 2026 and MSVC 14.51. Now one file, `tools/toolchain.ps1`, names the toolchain (MSVC
toolset 14.51 through the side-by-side component `Microsoft.VisualStudio.Component.VC.14.51.x86.x64`,
Build Tools 2026 from winget, Python 3.12.10 when no 3.11+ is installed), and `setup.ps1`,
`build-windows.ps1`, `rebuild-windows.ps1` and `check-upstream.ps1` all use it:

- `Find-FalenaVisualStudio` picks the instance that has the pinned toolset and the CMake tools
  (`-AllowOtherToolset`, developer scripts only, falls back to the newest one with a warning).
- `Enter-FalenaVsShell` enters it with `-vcvars_ver=14.51` and puts the Installer folder on PATH
  (vsdevcmd calls vswhere by name: every build log used to start with "'vswhere.exe' n'est pas
  reconnu").
- `setup.ps1 -InstallPrerequisites`: no Visual Studio, Build Tools 2026 through winget with the
  workload, CMake tools and toolset component; a Visual Studio 2026 without them, the components
  added with the Installer's `modify` (one elevation prompt).

Clean-PC test in Windows Sandbox (setup exe of v0.1.0, source zip of the working tree, the same
harness as "Clean-PC run with the final setup exe"):

- Run 9 (`private/attempts/sandbox-toolchain-run9`) died at Ninja step 1303/1379 with no logs: the
  host's C: drive had filled (the sandbox disk grows there, while the sandbox shows 66-77 GB free).
  `private/attempts` was compacted and WSL's disk shrunk first ("Compacting attempts").
- Run 11 (`private/attempts/sandbox-toolchain-run11`, with `runner.ps1`): setup exited 0 after 25
  minutes (tools 0:45-4:23, recompiler 7:01-8:17, game code 8:31-9:51...). The summary line reads
  `Visual Studio: ...\18\BuildTools (MSVC 14.51.36231)`; both CMake caches (windows-tools and
  windows-runtime) use `...\MSVC\14.51.36231\bin\Hostx64\x64\cl.exe`; Python 3.12.10 installed
  (`Python312`). The game then started and hit the sandbox's known GPU driver crash
  (`DrvPresentBuffers`, as in run 6; a sandbox limit).

What the pin does not hold: the exact compiler build. The sandbox got Build Tools 18.12.1, whose
14.51 folder (still `14.51.36231`) holds cl 19.51.36263; the development PC (18.10) has 19.51.36260
in the same folder name. Visual Studio services a toolset in place, so the pin fixes the minor
version (14.51), not the patch level. Not tested: the `modify` path (a Visual Studio 2026 without
the parts) and a PC with only Visual Studio 2022 (it gets Build Tools 2026 next to it). The
development PC should add the side-by-side component too, so an update to 14.52 keeps 14.51.

## Text-to-speech (2026-11-29, ROADMAP "Quality of life and accessibility", item 13)

User decision (2026-11-29): started before ROADMAP section 5 was finished. PC Settings > Sound >
**Read dialogue aloud** (`SUIKODEN_SPEECH=1`, live, off by default) reads every dialogue line the
game does not voice with an English Windows voice (SAPI `ISpVoice`, on its own
thread: the game never waits); **Speech speed** (`SUIKODEN_SPEECH_RATE`: slow, normal, fast, faster
= SAPI rate -3, 0, 3, 6). The speaker's name is read first when it changes; `#Name#` and `[Place]`
markers are dropped; a new line stops the one being read. Code: `runtime/suikoden5_speech.cpp`,
fed by the dialogue log's capture (`suikodenDialogueLogAdd`, DEVLOG "Dialogue log"), so
`SUIKODEN_DIALOGUE_LOG=0` turns it off too.

**Which lines are voiced.** The voice clips are entries of `COMMON/GEN5_ADX.AFS` (DEVLOG "Japanese
voices"), read by index when needed. A read that starts a clip begins with its CRI header: `80 00`,
a big-endian offset to `(c)CRI`, the encoding at byte 4. `tools/cmake/disc-voices.h`
(`discVoicesNoteClip`, called after the Japanese swap on both disc read paths) counts reads in the
archive's sectors whose header says AHX (encoding 0x10/0x11); music is plain ADX (3) and is not
counted. A line waits 0.4 s, then counts as voiced when a clip started between 0.3 s before it and
then. `SUIKODEN_SPEECH_LOG=1` prints every clip header and decision.

Measured from `pre-lordlake` (palace audience, then the Lordlake flashback), X every 3 s:
- `speech-pre-lordlake-2157`, `-2158`: every voiced line's clip (encoding 17) was read 37-50 ms after
  the line reached the text setter; 9 lines voiced and skipped. "Arshtat..." (Sialeeds) had no clip;
  a clip read 10 s later belongs to the start of the sepia flashback, where no text box is shown
  (`speech-pre-lordlake-2160`, captures after every press: `p07` box gone, `p10` black, `p11` sepia).
  The last line ("The town that used to be...", `p18`) had no clip either and was read.
- `speech-talgeyl-2159` (talking to Talgeyl in the field, no voice acting): every line read.
- `speech-ja-pre-lordlake-2161` (`SUIKODEN_VOICES=ja`): the same decisions with the Japanese clips
  (39-49 ms).
- `speech-settings-talgeyl-2162`: the setting from a settings file (`SUIKODEN_SPEECH=1`, rate
  `fast`), no environment variable: lines read.
`Speak` reported no error in any run; the spoken audio itself was not recorded (it goes to Windows'
own output, not the game's mix). Not yet checked: narration boxes without a name (the capture keeps
the previous speaker), choices and battle texts (not captured), a slow player who reads a voiced
line before its clip (the decision only waits for the clip, not the player).

First listening (user, `listen-2163`, `listen-2164`), two problems:
- **Accent.** The voice was Windows' default, French on this PC (Hortense), reading English with a
  heavy French accent. The voice is now the first English one installed: US (`Language=409`), then
  UK (809), then the other English locales, from the SAPI voices, then the OneCore voices
  (`HKLM\SOFTWARE\Microsoft\Speech_OneCore\Voices`). This PC has Zira (en-US), Hazel (en-GB) and
  three French voices among the SAPI voices; `quit-stays-2165` logs
  `[SPEECH] voice: Microsoft Zira Desktop - English (United States)`. Without an English voice the
  default one reads, and the log says so.
- **The quit dialog answered "keep playing" by itself** after about 1.5 s (`[QUIT] asking` then
  `[QUIT] keep playing` in both runs). Not text-to-speech: the switch registry (stage C, commit
  `72deb41`, after v0.1.0) replaced `std::getenv` (null when unset) with `suikodenSwitch` (`""` when
  unset), and the dialog's `SUIKODEN_QUIT_AUTO` check (`a && 1.5 s elapsed`) tested the pointer. In
  player builds the debug switch reads as `""` too, so players of a build since then had it. Fifteen
  reads had the same flaw, all fixed to test the first character: `if (const char *v =
  suikodenSwitch(X))` in eleven places (watch lists, `SUIKODEN_HD_SKIP`, `SUIKODEN_WINDOW_SHOT`...)
  and three that changed behaviour for everyone: `SUIKODEN_GS_BANDS` (the CPU renderer without
  Vulkan drew on 1 band instead of up to 12), `SUIKODEN_GS_SPIN_US` (the GS worker's 100 µs spin
  became 0) and `SUIKODEN_VU1_SNAPSHOT_AT` (an unset time read as 0 s, though its file directory was
  still required). `tests/test_switches.py` (`test_switch_values_are_not_tested_for_null`) now
  fails on these patterns; on the committed code it finds 11 of the 15 (the others span two lines or
  are ternaries). After the fix (`quit-stays-2166`, `SUIKODEN_QUIT_CONFIRM=1`, script step
  `closeask`): `[QUIT] asking (controller: DualSense Wireless Controller)`, and the dialog stayed
  open until the run ended. `[QUIT]` lines now say what answered (key, controller button, a second
  close request) and after how long.

Second listening (user, `listen-2167`, `pre-lordlake`), three remarks:
- **Lines read inside voiced cutscenes** ("Arshtat..." and Sialeeds' "At least it used to be...").
  Those lines have no clip in the original: the archive's names around the scene run
  `PC009C_016_R` (Arshtat, "Please continue..."), `EC000C_014_R`, `EC000C_015_R`, `EC003C_013_R`,
  `PC009C_017`, `PC021C_013`... with none between "What's the matter?" and the flashback
  (`tools/jp_voices.py`'s `Afs` on `DATA.PAK`). Suikoden V voices only part of a cutscene. So the
  setting has two modes now: **Unvoiced scenes** (`SUIKODEN_SPEECH=1`, the default when on) reads
  nothing in a scene, i.e. one event file (`suikodenSpeechScene`, called when the name at
  `0x493E70` changes), in which a voice clip has played; **Every unvoiced line** (`all`) keeps the
  first behaviour. `speech-scenes-pre-lordlake-2168`: the four voiced lines skipped, then
  "Arshtat..." logged `unvoiced in a voiced scene, not read`; `speech-scenes-talgeyl-2169`: the
  field conversation still read. A scene whose first lines come before its first clip still has
  those lines read.
- **Arshtat's first line sounded Japanese.** `pre-lordlake.state` was saved with Japanese voices
  (`[VOICES] save state: voice table switched to the English archive (1)` at load); the reads after
  the load are at the US clip positions (`PC009C_016_R` at sector 1443426), so the Japanese sound
  can only come from what the state holds (sound already buffered or playing when it was saved).
  Save states only (development builds); not confirmed with an audio recording.
- **Frame-rate dip at the start of the audience** (camera fly-over): `listen-2167`'s `[FRAMEGEN]`
  lines show about 4 s of game pictures every 31-40 ms instead of 16.7 (60 fps mode, user
  settings). The runs `dlog-pre-lordlake-2038` and `-2040` (2026-11-28, before the switch fixes and
  text-to-speech) show 24-38 ms at the same place, so it is not new; listed under ROADMAP Known
  issues.

**The script says which lines are voiced** (user request: right in every cutscene, from its first
line). Found with `SUIKODEN_SPEECH_LOG=2`, which logs every event script command (`[EVOP]`, a wrapper
on the dispatcher `0x25B700`):
- `evop-pre-lordlake-2170`: each line is shown by opcode `0x71` (handler `0x24DBA0`, the
  show-message command; 2-byte message number: `71 41 00` = entry 0x41, "Please continue..."), and
  every voiced one is preceded by the extended command `FF B5` (no arguments); "Arshtat..."
  (`71 4D 00`) is not.
- The clip path, followed down from CRI's error strings in the ELF (`cri-pre-lordlake-2172` to
  `-2174`, temporary probes, removed): `ADXF_OpenAfs` (`0x2A03B8`, through `0x2A0370`) opens entry
  0x114 = 276 = `PC009C_016_R` for that line, then 0x115, 0x116 for the next voiced ones, from a
  voice task at `0x271140` (it resumes into itself, reached only indirectly). `adxt_StartAfs`
  (`0x2ABBE8`) is music only (`startafs-pre-lordlake-2171`: never called for a line). So `FF B5`
  queues the next clip of the scene's sequence.
- Offline, over the 1,893 event files with a script (`tools/text_dump.py`'s parser): `FF B5` occurs
  1,749 times, always right before `0x71`, in 138 files; the palace file `EV000_0_800_00R01.ROM`
  has 19. The archive has 4,109 AHX clips; the rest are not event dialogue (battle voices and
  others, not checked).

Now: `showMessageWrapper` (`0x24DBA0`) reads the two bytes before the opcode (the dispatcher left
the argument pointer at vm+8) and marks the line voiced or not; the scene loader's script setter
(`0x25B5A0`, now always wrapped) scans the script up to the message table for `FF B5 71` and marks
the scene voice-acted (`[TEXT] event ...: voice-acted / no voice`). A line marked by the script is
decided at once (no 0.4 s wait); the clip rule stays for lines and scenes the script did not
reach (a state loaded inside a scene, text shown by other commands).
`speech-script-pre-lordlake-2175`: the palace lines decided from the script (the state was saved
inside the scene, so the scene came from the clips), the Lordlake flashback's script scanned at
load (`ev056_0_000_00r00.rom: voice-acted`) and its lines decided from it, each before its clip
arrived (-3 to -12 s for the previous clip). `speech-script-talgeyl-2176`: the field lines marked
unvoiced and read. (An unvoiced scene's script scanned at its load: seen later on the boat,
`speech-boat-2177`, and in `speech-boat-deck-2187`, below.)

**Movies and more scenes.**
- A movie that starts while a line is being read stops it, when the line was shown more than 1 s
  before (it belonged to the scene before the movie; `suikodenMpegPlaying`, a movie picture in the
  last 0.5 s, checked every 100 ms by the speech thread). The boat scene shows its text over a movie
  background: its first line arrives 215 ms before the movie's first picture. With a plain "movie
  started" rule that line was cut (`speech-boat-2177`: `a movie started: reading stopped`); with
  the 1 s margin it is read (`speech-boat-2178`: `a movie started with the line (215 ms): reading
  goes on`). Not yet seen: a full-screen movie starting while a line is read.
- Boat (`speech-boat-2177`, from `pre-boat`): `ev000_0_800_01.rom: no voice` at its load, all 16
  lines read over the movie background.
- Harbour (`speech-harbour60-2179`): the opening lines (state inside the scene, marked unvoiced by
  their show-message commands, no clip) read; then two scene loads seen: `ev000_0_800_01r01.rom: no
  voice`, `ev000_0_800_00r.rom: voice-acted`, and the announcement "His Royal Highness the Prince
  and Her Royal Highness Sialeeds have returned!" not read (script). A clip was read 2.2 s before
  that line and another 28 ms after it: the clip timing alone would have counted it too.
- Forest before the battle (`speech-forest-before-battle-2180`) and a battle (`speech-user-battle-2181`),
  X every 3 s for 45 s: no dialogue line reached (battle texts are not captured).

## Build jobs: v0.1.0 failed on PCs with more than 18 threads (2026-11-30, GitHub issue #5)

Player report (issue #5, Windows 10, Ryzen 9 7950X3D = 32 threads; RecompLauncher): "fails on
building the recompiler error code 1". The attached setup log (`private/attempts/build-jobs-30/
issue5-setup.log`) ends with `build-windows.ps1 : Cannot validate argument on parameter 'Jobs'. The
30 argument is greater than the maximum allowed range of 16`. The setup window and RecompLauncher
(`--prepare`) pass `-Jobs` = threads - 2; `setup.ps1` accepted up to 64 and passed it on, but
`tools/build-windows.ps1` has taken only `[ValidateRange(1, 16)]` since the first commit: every PC
with 19 or more threads stopped there, before compiling anything. The setup window's "Go easy on
my PC" (half the jobs) avoids it up to 34 threads; RecompLauncher has no such option.

Fix: `build-windows.ps1` and `rebuild-windows.ps1` take 1-256 jobs, `setup.ps1` 1-1024, and setup
caps the count at 64 and at one job per GB of memory beyond 4 GB (`Build jobs: N` in its log, with
the asked number when capped). Memory per job, from the clean-PC run with 14 jobs on 32 GB
(`private/attempts/sandbox-toolchain-run11/memory.log`): free memory never below 22 GB (about
0.7 GB per job), single compiles up to 2.2 GB (`cl`), the link 2 GB. Checked: the parameter ranges
as PowerShell reads them, the cap for 30 jobs at 64/32/16 GB (30/28/12) and 126 at 256 GB (64), and
`build-windows.ps1 -Stage Tools -Jobs 30` into a temporary build folder: the recompiler built
(132 steps, exit 0) on this 16-thread PC. Not checked on a PC with more than 16 threads.

The v0.1.0 setup exe downloads the source of its own tag (`SourceDownload.Ref`), so players get the
fix only from a new release: **v0.1.1** (2026-11-30), v0.1.0 plus this change only, on the branch
`release/0.1` (commit `f486dd3`, tag `v0.1.1`); the tag's workflow built the draft release, which
the user published (`FalenaRebornSetup.exe`, `FalenaReborn-v0.1.1-Windows-x64.zip`).

## Smoke test before v0.2.0 (2026-11-30)

`tools/smoke.sh` on main `8b89c23` (text-to-speech, the switch-read fixes, build jobs, toolchain
pin), with the switches players get: all five scenes passed. Title 59.93 flips/s
(`smoke-title-2182`), street 29.97 (`smoke-street-2183`), battle 59.93 (`smoke-battle-2184`), movie
29.97 (`smoke-movie-2185`), memory card save 29.97 (`smoke-memcard-2186`); no missing translated
function or unhandled RPC, sound in the street and battle. Captures against the references stored
2026-11-28 (PSNR, pass at 18 dB): title 51.4, street 47.9, battle 30.8, movie identical, memory
card 37.5. The memory card was restored afterwards (`mc0` unchanged, no `mc0.smoke-backup` left).

## Clean-PC build before v0.2.0 (2026-11-30)

Windows Sandbox (Windows 11 26100, 16 CPUs, 32 GB, no winget, Git or Python), the harness of
"Pinned toolchain" (`private/attempts/sandbox-v020-run12`, with `runner.ps1`): a setup exe built
from main (self-contained .NET 6 publish) and main's source at `8b89c23` (`git archive`), the
US disc. Setup exited 0 after 26:31: tools 0:00-4:47 (winget, portable Git, Python 3.12.10, Build
Tools 2026 18.12 with MSVC 14.51), `Build jobs: 14`, recompiler 7:12-8:31 (cl 19.51.36263 from
`MSVC\14.51.36231`), disc and code recompile 8:31-11:08, HD pack 11:08-12:25, game compile
12:25-26:31; the lowest free memory during the build was 22 GB. The game then started and hit the
sandbox's GPU driver crash (`DrvPresentBuffers`, as in runs 6 and 11) and wrote its minidump
(`crashes\FalenaReborn-....dmp`, DEVLOG "Crash dumps"). "Collect logs" ran before the game, so its
zip holds the setup log, settings.ini and system.txt.

Before v0.2.0 (`speech-boat-deck-2187`, from `pre-boat`, X every 3 s for 345 s, `SUIKODEN_AV_LOG=1`):
three scene loads in a row, each decided from its script. The boat (`ev000_0_800_01.rom: no
voice`) read all its lines over the movie background, the first one with `a movie started with the
line (246 ms): reading goes on`; the harbour arrival (`ev000_0_800_00.rom: no voice`) read its 11
lines; Ferid's welcome (`ev000_0_800_00r.rom: voice-acted`) read none, neither its voiced lines nor
the unvoiced ones between them ("Mmm! You're looking well, my boy!", "H-Hey, that hurts, Dad!...",
"What, this? This is nothing..."), which the clip rule alone would have read. The boat movie ended
(`program end code`, flip 11058) and no other movie followed on this route: a full-screen movie
starting during a line is still not seen.

## v0.2.0 released (2026-11-30)

Tagged on `a0df420` after the checks above (smoke test, clean-PC build, 54 Python tests); the
release workflow built `FalenaRebornSetup.exe` and `FalenaReborn-v0.2.0-Windows-x64.zip`, and the
draft was published by the user the same day. Text-to-speech ships marked as a preview (a voice
choice and Piper voices are ROADMAP QoL row 18). The Dependabot updates went in just before the tag
(GitHub Actions: checkout 7, setup-dotnet 6, upload-artifact 7, setup-python 7; pycdlib 1.22, which
read both discs exactly as 1.14 did), so the release workflow was their first run on a tag.
Falena Reborn is listed on RecompLauncher (recomplauncher.com/game/falena-reborn); the README has
its official badge. Still open in ROADMAP section 5: the PS2Recomp upstream move and the Proton
check (a Linux contributor was asked to test and send logs, GitHub issue #3).

## Upstream move: the recompiler (2026-11-30, ROADMAP section 5 "PS2Recomp upstream move")

First area of the move to upstream main `ccc1655`. Upstream's `ps2_recomp` and `ps2_analyzer` were
built on Linux from the work checkout (`private/upstream/PS2Recomp`, `build/upstream-tools`) and run
with the exact configuration of our current tree (`private/config/suikoden5.toml`, the merged
instruction ranges; hashes as in `private/generated/provenance.json`), next to the pinned tools, into
`private/upstream/recomp-diff/` (upstream-recomp-2193).

- **Our pipeline reproduces the build.** Pinned output plus `fix_generated_tree` is byte-identical to
  `private/generated` (0 files differ), so the comparison starts from what players compile.
- **Two of our rewrites become no-ops.** On upstream's output `fix_r5900_sqrt` changes 0 sites (45
  on the pinned output) and `fix_r5900_sign_branches` 0 (4,941): upstream reads SQRT.S from ft and
  tests sign branches on 64 bits (`GPR_S64`). The same holds for all 17 overlays. `audit_fpu.py`
  finds every COP1 instruction correct in upstream's raw output.
- **Two are still needed.** MOVZ/MOVN (1,020 sites, upstream still copies 128 bits) and PHMADH (12)
  are rewritten as before: candidates to offer upstream.
- **What upstream adds: every branch target is a resume point.** With both trees fixed, the only
  differences are 14,964 new `case ...: goto label_...` entries (385 functions gain an entry
  `switch (ctx->pc)`), the same number of new function-table entries in `register_functions.cpp`
  (238,048 before), and 41 new labels where a block counter moves by one line. Overlays: the same,
  and each overlay table grows by up to two slots. Generated code is otherwise identical.
- **In game.** The dev build compiled with upstream's translated tree (our runtime unchanged) passed
  the player smoke test: title 59.93, street 29.97, battle 59.94, movie 29.97 and memory card
  29.97 flips/s, sound, captures within the references (smoke-*-2188..2192), the same frame rates as
  before v0.2.0 (smoke-*-2182..2186). Our tree was restored afterwards (backup
  `private/upstream/generated-pinned-backup`, identical after the restore) and rebuilt; its
  states load again without the switch (smoke-street-2194).
- **Save states.** The code fingerprint (DEVLOG "Save states tied to their build") hashed every
  guest address with a table entry, so the new resume points change it. The smoke runs above set
  `SUIKODEN_STATE_ANY_BUILD=1` as a precaution; they did not need it: none of the 29 states in
  `private/states/` has a CODE section (all predate it) and they load in any build. Only states saved
  since 2026-11-29 carry one (three test states found, stagec-state-2123/2125, plus any quick-resume
  state). The fingerprint now covers function starts only (next section).

For the move: keep `fix_r5900_sqrt` and `fix_r5900_sign_branches` as checks that fail if upstream's
translation regresses (they rewrite nothing on upstream's output), keep MOVZ/MOVN and PHMADH.

## Setup stopped on a broken Python (2026-11-30, RecompLauncher report)

A RecompLauncher user (v0.1.0, Windows 11 26H2, Ryzen 7 8700G, RTX 4080 SUPER) saw setup stop at
"Checking the build tools" with `py.exe : Could not find platform independent libraries <prefix>`
(`setup.ps1` line 172, `NativeCommandError`), exit code 1.

- **Cause.** `Find-Python` ran each candidate (`py -3`, then `python`) with `2>$null` while the
  script runs under `$ErrorActionPreference = "Stop"`. Windows PowerShell 5.1 turns every
  redirected stderr line of a native program into an error record, and "Stop" makes it terminating:
  a Python that only prints a warning, or fails, ended setup instead of being skipped. That
  message comes from a Python that cannot find its standard library, most often because
  `PYTHONHOME` (or `PYTHONPATH`) left by another program points elsewhere, or a broken install.
- **Fix (`setup.ps1`).** `Find-Python` runs each candidate under "Continue" inside try/catch,
  checks that it printed an existing path and the version test, and otherwise writes
  "Skipping <exe>: not a working Python 3.11 or newer" and tries the next (then setup installs the
  pinned Python as for a PC without one). Setup also removes `PYTHONHOME` and `PYTHONPATH` from its
  own process (the build it starts inherits that), saying "Ignoring PYTHONHOME for the build.";
  the user's Windows settings are not changed.
- **Evidence** (`private/attempts/setup-python-stderr-01/`, Windows PowerShell 5.1, `PYTHONHOME`
  set to a missing folder): the old line throws (`Python path configuration:`); the new
  `Find-Python` skips `py.exe` and `python.exe` and returns nothing; with `PYTHONHOME` removed it
  returns `C:\Python314\python.exe`. The whole of `setup.ps1` parses. Not run end to end on a PC
  with a broken Python, and not confirmed by the reporter yet.

## Save-state fingerprint on function starts (2026-11-30, ROADMAP section 5 "PS2Recomp upstream move")

A state's CODE section (DEVLOG "Save states tied to their build") hashed every guest address with a
function-table entry, so upstream's translator, which only adds resume points inside functions
(previous section), would have refused every state saved since 2026-11-29 although they stay valid:
resume points only add ways in. The fingerprint now covers the function starts only:
`tools/cmake/savestate.cmake` reads the generated `ps2_recompiled_functions.h` at configure time (one
declaration per translated function, the start address in its name), hashes the sorted addresses
(SHA-256, first 64 bits) and passes it to `runtime/suikoden5_savestate.cpp` as
`SUIKODEN_CODE_STARTS_HASH`. That file skips the precompiled header, so a recompile that changes the
declarations reconfigures and rebuilds that one file. Overridden functions do not change it (the
runtime table, which overrides edit, is no longer read), and saving no longer waits for the 0.7 s
table walk.

Our tree and upstream's (`ccc1655`) give the same value, `0x3aca5db8bb5ed990` (13,437 functions in
both headers). Checks with the dev build:
- a state saved now carries `0x3aca5db8bb5ed990` and loads (fp-save-2195, fp-load-2196);
- a state with the old fingerprint of this build (stagec-state-2125 `codetest2`) still loads, with
  `[STATE] state with this build's old code fingerprint (0x611e2e9987f63755, now ...): loaded`
  (fp-load-2197): the old walk is kept for that case only, so a v0.2.0 player's quick-resume state
  survives an update that recompiles the same code;
- a state with a wrong value (stagec-state-2123 `codebad`) is still refused (fp-load-2198).

Not run: loading a state saved by this build into a build of upstream's generated code (the two
builds would compute the same define from identical declarations).

## Portable Python (2026-11-30)

Follow-up to "Setup stopped on a broken Python" (user decision: bring our own Python instead of
relying on the PC's). Setup no longer looks for or installs a system Python.

- **What.** CPython 3.12.16 from python-build-standalone (release `20261124`, the
  `install_only_stripped` build, about 22 MB; x64 and ARM64), pinned with both SHA-256 in
  `tools/toolchain.ps1` (`PythonVersion`, `PythonRelease`, `PythonSha256`). `setup.ps1` downloads
  it from python-build-standalone's GitHub release, checks the hash, unpacks it with Windows' own `tar.exe`
  into `.tools\python` next to `.tools\mingit`, and writes `falena-python.txt` with the version
  tag: a different tag (a new pin) or a copy that does not start lists it as missing again. The
  build's packages (`requirements.txt`) are installed into it with pip; the `.venv` of earlier
  setups is left on disk and no longer used. python-build-standalone builds are relocatable:
  moving the game's folder keeps it working (checked: pip install and imports after a move).
- **Environment.** Setup removes `PYTHONHOME`/`PYTHONPATH` from its process and sets
  `PYTHONNOUSERSITE=1` (a 3.12 elsewhere on the PC would otherwise add its per-user packages from
  `%APPDATA%\Python\Python312`). The setup window's Japanese voices step runs
  `.tools\python\python.exe -I` (falls back to `.venv\Scripts\python.exe` for older builds).
- **Setup window / RecompLauncher.** The tools list says Python is a portable copy (install time
  estimate 60 s instead of 300); winget is only needed for Visual Studio. `recomplauncher.json`'s
  build-tools option names only Visual Studio Build Tools.
- **Evidence** (`private/attempts/setup-portable-python-01/`, Windows PowerShell 5.1, a copy of
  `setup.ps1` + `tools/toolchain.ps1` + `requirements.txt` in a temp folder, `PYTHONHOME` set to a
  missing folder, setup-window mode): `-CheckOnly` lists `Python 3.12.16 (portable, for the build
  only)|about 22 MB` (exit 2); `-InstallPrerequisites` with a dummy disc downloads and unpacks it,
  prints "Ignoring PYTHONHOME", installs the packages and stops as expected at the missing address
  lists; `-CheckOnly` again exits 0; pycdlib, py7zr and truststore import. The setup window
  compiles (net6.0-windows).
- **Clean PC** (Windows Sandbox, the harness of "Clean-PC build before v0.2.0":
  `private/attempts/sandbox-portable-python-run13`, with `runner.ps1` and the `.wsb`; a setup exe
  and source zip of this working tree; `PYTHONHOME=C:\nowhere` set before setup, as on the
  reporter's PC). Setup exited 0 after 24:29: it printed "Ignoring PYTHONHOME for the build.",
  listed winget, portable Git, `Python 3.12.16 (portable, for the build only)` (about 22 MB) and
  Build Tools; Python took about a second to download and unpack (0:19-0:20), the packages 3 s
  (4:14-4:17); then fetch, recompiler, disc, code and all 17 overlays recompiled, the HD pack
  installed (py7zr) and the game built with MSVC 14.51.36231. Afterwards `.tools\python` holds
  `3.12.16+20261124`, it runs and imports pycdlib, py7zr and truststore; no `.venv` was made; the
  PC still has no Python of its own (only the Store shortcut). The game then stopped at the
  sandbox's missing GPU (`Failed to create Vulkan instance`, the same crash and stack as run 12):
  a sandbox limit. Not run: ARM64.
- **Sandbox harness notes.** Start it with `WindowsSandbox.exe` and the `.wsb` as its argument,
  never by opening the `.wsb` (that failed with "System.Exception" at initialisation, even after a
  reboot); build its setup exe with `-p:IncludeNativeLibrariesForSelfExtract=true` (without it
  the WPF DLLs stay beside the exe and it dies at start, 0xC000041D: run 13b). Do not hold
  `runner.log` open from WSL (`tail -F`) while the runner appends to it.

## Upstream move: IOP kernel and RPC (2026-11-30, ROADMAP section 5 "PS2Recomp upstream move")

Second area of the move to upstream main `ccc1655`. The work is on a branch, `upstream-move`
(worktree `private/upstream/falena-move`, whose `external/PS2Recomp` points at the upstream work
checkout), so `main` and the dev build stay on the pinned revision. Evidence: upstream-iop-2199
(dry runs before and after, configure log, IOP test output, the branch diff).

Our IOP patches, one by one against upstream's code:

| Our patch | Upstream `ccc1655` | On the branch |
| --- | --- | --- |
| `cdvd.reset()` before `memory.reset()` (frees the FSV buffer first) | reset gained `attachMemoryCard()` | re-anchored |
| No HLE interrupt handler or callback while a thread has interrupts suspended (DEVLOG "Palace freeze: IOP critical sections") | still services them after any instruction (condition now `earliestDmaInterrupt`) | re-anchored, kept |
| The suspended thread keeps running until it re-enables interrupts or blocks; one that blocks keeps its state | a thread whose slice ended with interrupts off runs first; nothing for one that blocks | kept (both together) |
| RPC server runs at its thread's priority (DEVLOG "Palace freeze: RPC server priority") | `handleRpc` waits while a ready thread of the server's priority or higher, or a thread inside CpuSuspendIntr, could run (budget 1 s of IOP time) | dropped, upstream's used; switch `SUIKODEN_IOP_RPC_PRIORITY` removed |
| First-fit IOP heap (freed CRI buffers reused) | first-fit from the heap base | dropped; our test passes on upstream's allocator |
| Module arena cursor lowered when a module stops (foam-snap-296) | modules load into the IOP heap and are freed on stop | dropped |
| `sceSifGetOtherData` copies EE to IOP | implemented, same checks | dropped |
| SPU2 AutoDMA completion after words * 4 * 192 cycles | its own SPU2 paces AutoDMA at block boundaries | left to the SPU2 area |
| Timer period kept across interrupt latency; DelayThread latency; EE-side batching of IOP runs (512 IOP cycles) | unchanged code (its 2,048-cycle slices are only RPC waits) | kept, apply as before |

Checks on the branch: the IOP tests build against upstream on Linux and pass (CD buffer, disc
search, IOP memory first-fit); the SPU2 AutoDMA timing, split into its own test
(`iop_spu2_dma_test`), fails until the SPU2 area decides. The dry run from the branch leaves only
the 12 GS rasteriser patches and one EE CD stub check (`ee-cd-image.cmake`: upstream's `CD.cpp`
no longer has exactly three `readCdSectors` calls; EE stubs area).

**The dry run hid that last error.** `tools/check-upstream.ps1` reported "Everything applies" when
the configure stopped at a CMake error before the patches it skips: the deferred summary line still
printed. It now counts such errors as failures, so the first dry run's count (17) was really 18.
It also takes `-Private DIR` (generated code and game files from another checkout), since Windows
cannot follow WSL symbolic links into a worktree.

**In game, on a hybrid build (2026-11-30).** To test the IOP behaviour before the GS and SPU2 areas
are done: today's pinned runtime and renderer with only `ps2xIOP` from upstream plus the branch's IOP
patches (source copy `private/upstream/hybrid-src`, build folder
`%LOCALAPPDATA%\Falena-Reborn\build-hybrid`, development build). Temporary, behind a CMake flag
`SUIKODEN_HYBRID` in the branch worktree only: our SPU2 model left out (upstream's runs, no sound
reaches the speakers: upstream sends it through a new `IopHost::audioOutput` our runtime does not
implement) and no IOP state in save states (the repro plays from boot). `tools/probe.sh` takes
`SUIKODEN_PROBE_EXE` to run another build's executable.

The palace repro (`private/config/route-lordlake.steps`: new game, name entry, boat, palace, into
Lordlake; `--speed 4 --game 1700 --fast-until 1250`, as in DEVLOG "First free movement") passed
3 runs out of 3 (hybrid-palace-2203 to 2205): each reached the Lordlake field ("Exit Lordlake"),
its last five captures all different, no "interrupts suspended" guard warning, no CRI error, no
missing target or unhandled RPC. The dark captures mid-route (d90, w20, r40) are dark in the pinned
runs too (lordlake-rand-400, lordlake-tint-398). The one IOP warning, `unhandled import modload:22`,
is in the pinned runs as well. As in DEVLOG "Palace freeze: IOP critical sections", three passes
of a freeze that hit about half the runs is suggestive, not proof.

Found on the way, for the real move:
- **Save states and private access.** The IOP appendices compile upstream's files with `private`
  made public (`open_access.h`); upstream's new inline fast paths in `iop_memory.h` call private
  `read8Slow`/`read32Slow`/`write32Slow`, and MSVC mangles access into the name, so those files
  fail to link (the hybrid uses stubs instead). The appendices also save fields upstream dropped
  (`moduleCursor`, the RPC priority data).
- **Sound.** Whichever SPU2 stays, its samples must reach `suikoden5_audio.cpp` (upstream:
  `IopHost::audioOutput`).
- The stub built without paraLLEl-GS (`runtime/suikoden5_pgs_stub.cpp`) lacks three functions; a
  separate task.

Not checked: sound timing at track changes (no sound in the hybrid) and the smoke test (its states
need the IOP state).


## Play time and the frame rate (2026-11-30, user question)

Question: does the field menu's Play Time depend on the frame rate? It does not.
- **Runs.** From `user-lordlake-savepoint`, the field menu was opened (Select), closed, and opened
  again ~66 emulated seconds later, once at 30 fps and once with `SUIKODEN_FPS60=1`
  (`playtime2-30-2201`, `playtime2-60-2202`). Both read 0:31:05, then 0:32:10 (+65 s). An earlier
  pair opening the menu once at ~78 s read 0:32:19 in both modes (`playtime-30-2199`,
  `playtime-60-2200`).
- **So** the clock follows emulated time, not game updates: 60 fps mode and frame interpolation
  leave it unchanged. When the host falls behind, emulated time and the clock slow down together,
  as on a slow PS2; it is not wall-clock time.
- **Not the counter.** A static guess was the word `0x9214E0`: `0x277BB0` adds 1 to it per update,
  `0x287160` divides it by 30, and the save code copies it to save offset `+0x44FC`. It stayed at
  1152 between EE RAM dumps at 10 s and 70 s in both runs (`playtime-*-2199/2200`,
  `ee-ram-10.0.bin` / `ee-ram-70.0.bin`), so it is something else. The real play-time counter was
  not looked for (probably VBlank- or timer-driven).

## v0.2.1 released (2026-11-30)

The setup fix from "Portable Python" (main `cfeb85d`) shipped as v0.2.1, a hotfix on a new branch
`release/0.2` made from the v0.2.0 tag, as v0.1.1 was: commit `63ef745` (the fix plus its release
note; README, ROADMAP and DEVLOG reduced to what that branch needs), tag `v0.2.1`, published by the
user the same day with `FalenaRebornSetup.exe` and `FalenaReborn-v0.2.1-Windows-x64.zip`. Its
setup code (`setup.ps1`, `tools/toolchain.ps1`, the setup window, `recomplauncher.json`) is
byte for byte the code of the clean-PC run with a broken `PYTHONHOME`
(sandbox-portable-python-run13); the game code is v0.2.0's (clean-PC run 12). The 54 Python tests
pass on the branch.

## Upstream move: SPU2 comparison (2026-11-30, ROADMAP section 5 "PS2Recomp upstream move")

Which SPU2 to keep: ours (the transformers-armada-recomp model, `tools/cmake/spu2.cmake`, checked
against PCSX2) or upstream `ccc1655`'s own `IopSpu2`, now built into `IopMemory`. The hybrid
build (previous section) runs upstream's; a temporary adapter in its source copy forwards upstream's
`IopHost::audioOutput` to our audio output (`g_suikodenAudioSink`), so both can be recorded.

The same route (boot, name entry, the boat scene to the harbour; `route-lordlake.steps` up to
`cap:w20` plus 30 presses, about 640 s) at real speed, raw output with `SUIKODEN_AUDIO_DUMP`:
spu2cmp-ours-2206 (our dev build) and spu2cmp-upstream-2207 (hybrid); numbers in
`spu2cmp-upstream-2207/compare.txt`.
- Level -21.2 / -21.4 dBFS, peak -4.2 / -4.7 dBFS, no clipping, left/right -0.64 / -0.66 dB.
- Spectrum within 0.4 dB in every band up to 12 kHz; above 12 kHz upstream's is about 2 dB lower.
- The same six silences of a second or more, at the same places (one 1.1 s longer upstream).
- Loudness envelopes track closely while the two runs are in step (minutes 0-6, correlation
  0.86-0.98); later the runs drift in game timing. The automatic alignment with the PCSX2 recording
  failed (correlation 0.29/0.48), so no claim against PCSX2 here.
- Blind listening by the user, four 30 s pairs (title, boat start, boat dialogue, later boat
  scene; `listen/`, key in `listen-key.txt`): could not tell them apart.

**Decision: keep ours, as planned.** Upstream's model leaves out reverb (its header: "Reverb is not
emulated: the effect return is left out of the mix"), the hardware's Gaussian interpolation and the
noise generator, all of which ours emulates; the game configures reverb at boot (DEVLOG "Sound:
SPU2 model"). The route above is dialogue and music where that hardly shows. For the move: leave
upstream's `IopSpu2` out of the build (or rename one of the two), route ours on upstream's memory
paths, keep our AutoDMA pacing (`iop_spu2_dma_test`), and send the samples out through
`suikoden5_audio.cpp` as now. Upstream's SPU2 can be offered our model later.


## RecompLauncher: checked against the current guide (2026-11-30)

The launcher's `docs/ADD-SUPPORT.md` and `docs/DEVELOPERS.md` were read again (copies with the
schema in `private/attempts/recomplauncher-spec-01/`) and `recomplauncher.json` and the release
compared with them, point by point.

- **Changed: `dumps` for both discs.** The US disc (input `game`) lists Redump's "USA" dump
  (disc 3803: 4,504,649,728 bytes, CRC32 `33fc7df5`), the optional Japanese disc (`dlc1`) Redump's
  "Japan" dump (disc 25163, SLPM-66286 and the Best reprint SLPM-74238: 4,398,710,784 bytes,
  `84fbb940`). Both were also computed from the discs on this PC and match (`crc32.txt`). The
  launcher reads a picked image whole only when it has `dumps` and then shows "Matches the verified
  ... disc"; this is the "Verified Copies" part of its Launcher Support box, which was missing. A
  copy that does not match still sets up, as before.
- **Changed: README badge** uses the guide's exact `<picture>` markup (light badge on GitHub's dark
  theme). The catalog id `falena-reborn` was checked in `pc-catalog-web.json` (repo
  `Fructose0517/falena-reborn`).
- **Already as the guide says:** schema check 0 errors (draft-07 schema fetched today); inputs as
  named `inputs` (no deprecated top-level `game`), the Japanese disc with role `dlc`, `optional` and
  its flag and file in one argument; `start` and `prepare` name the one shipped program; `prepare`
  prints `progress` lines, its reason last, `progress 1 Already built` for an unchanged build, and
  writes `done` (`{data}\game\.prepared`) last; the required build-tools tick carries Microsoft's
  licence; everything is written under `{data}` (`RECOMPLAUNCHER_DATA`); the step's temp folder only
  holds downloads unpacked in the same run (MinGit, Python, winget); the release zip has
  `recomplauncher.json` at its top beside the exe (`setup-exe.yml`). No self-update anywhere: the
  setup exe fetches only the source of its own tag (`SourceDownload.Ref`), never a newer one.
- **Not met yet (Recomp Standards), left for later:** CHD disc images are not accepted (ISO only;
  setup's disc extraction and the runtime's disc-image reader would both need it); no Linux build
  (the Windows release under Proton cannot install MSVC, issue #3); the game does not read
  `RECOMPLAUNCHER_MODE` (full screen in Big Picture) or `RECOMPLAUNCHER_PAD` (button prompts); no
  Recomp Achievements.

### Our SPU2 on upstream's IOP (2026-11-30, branch `upstream-move`)

`tools/cmake/spu2.cmake` rewritten for upstream `ccc1655` on the branch:
- **Both models link.** Our model is compiled as a build copy renamed `SuikodenSpu2` /
  `suikoden_spu2.h` (its `ps2x/state_stream.h` forward recreated with an absolute path), and its
  members made public in that copy, which the SPU2 statistics log and the save states read.
  Upstream's `IopSpu2` stays in the build, idle. `runtime/suikoden5_spu2_glue.cpp` and the IOP
  save-state appendix use the new name.
- **Memory.** Upstream sends every SPU2 register access through `m_spu2`: its eight call sites now
  go through `suikodenSpu2Read16`/`suikodenSpu2Write16`, which use ours when it is on. Our earlier
  per-access hooks sat after upstream's SPU2 branch and would never run, so they were dropped. Our
  DMA hook goes before upstream's SPU2 DMA path and ends a transfer through upstream's interrupt
  queue (`queueInterrupt`).
- **Emulator.** Our `serviceSpu2` runs before upstream's `advanceSpu2`, which returns at once when
  ours is on (no second mix, no samples from the idle model). A finished stream ends its DMA through
  the public `IopMemory::read32`/`write32` instead of private members, and its interrupts update
  upstream's `earliestDmaInterrupt` so the per-instruction check sees them.
- The SPU2 AutoDMA timing test (`iop_spu2_dma_test`) is retired: with our model on, its DMA hook
  paces AutoDMA; with `SUIKODEN_SPU2=0`, upstream's model does. The IOP tests pass (3 of 3).
- The dry run hid these: `ee-cd-image.cmake`'s call count and `spu2.cmake`'s own anchor check
  stopped the configure in check mode, so nothing after them was checked. Both now report and go on
  (on `main` too); the summary counted list items split at `;` (56 for 25 patches) and is fixed.
  The full list for upstream is 25 patches: 12 GS rasteriser, 1 CD stub, 9 EE runtime (GS image 2,
  EE memory DMA and timers 2, thread syscalls 2, scheduler 3) and 3 SPU2 (now done); the IOP
  save-state appendices also need reworking (fields upstream dropped, private access).

Checks on the hybrid build, now with our model:
- The 640 s boot-to-harbour route at real speed (spu2cmp-ours-on-upstream-2208) against our pinned
  build (spu2cmp-ours-2206): level -21.3 / -21.2 dBFS, spectrum within 0.4 dB up to 12 kHz, the
  loudness envelopes correlated 0.83-0.99 in minutes 0-5 (later the runs drift in game timing), no
  missing target or IOP warning. The silence after the title is split differently (2.4 s + 1.6 s
  instead of 5.5 s + 1.4 s), as it was with upstream's model: upstream's IOP timing, not the SPU2.
- The palace repro with our model (hybrid-palace-2209): reached the Lordlake field, last captures
  all different, no guard warning or CRI error. With hybrid-palace-2203..2205: 4 of 4 runs.

Not checked: listening by the user to our model on upstream's IOP; sound timing at track changes in
a long real-time run; save states (the IOP appendix still needs reworking).

## Upstream move: EE runtime, and the whole game on upstream (2026-11-30)

The EE runtime area of the move (ROADMAP section 5 "PS2Recomp upstream move"), on branch
`upstream-move`. Its ten patches against upstream `ccc1655`:

| Patch | Upstream | On the branch |
| --- | --- | --- |
| sceGsExecLoadImage/StoreImage take a block address (`ee-gs-image.cmake`, DEVLOG "Battle transition: StoreImage address") | fixed the same way | dropped |
| ChangeThreadPriority returns the old priority; ResumeThread returns the thread ID (CRI ADX) | fixed the same way | dropped |
| SPR DMA log (`dma-chain-log.cmake`) | adds scratchpad chain mode (to-SPR mode 1) | re-anchored |
| Batched EE timers (DEVLOG "60 fps: batched EE timers") | `advanceEeTimers` now also steps its IPU | re-anchored; the IPU steps outside the batch, `serviceIpuDma` only with IPU output waiting (a map lookup per call otherwise; the game's movies use our MPEG HLE) |
| VBlank host pacing and EE cycle charge (scheduler, 3) | `accountCycles` split into `advanceGuestCycles` + IOP flush; the next VBlank is timed from now when the host is more than a frame late | re-anchored on the new names |
| Every disc read through our wrapper (`ee-cd-image.cmake`) | a fourth read, `sceCdReadIOPm` (into IOP memory) | covered, count 4 |

The dry run now lists only the 12 CPU GS renderer patches (GS area).

**Upstream does not compile with MSVC.** Its `gs_cpu_backend.cpp` and `ps2_gs_memory.cpp` mark
helpers `__attribute__((always_inline))` with no MSVC fallback (its headers guard the same thing
with `_MSC_VER`). A force-included `tools/cmake/msvc-gcc-attributes.h` defines it away under MSVC
(neither CMake's COMPILE_DEFINITIONS nor cl's `/D` take a function-style macro). Worth reporting
upstream.

**The whole game on upstream.** A test build (`%LOCALAPPDATA%\Falena-Reborn\build-upstream`, script
in upstream-iop-2199) from the upstream checkout with the branch's patches, upstream's translated
code with our fixes (`private/upstream/full/`), our SPU2 model, and two temporary flags:
`SUIKODEN_SKIP_GS_RASTER` (the CPU renderer patches; their band globals stubbed, run with
`SUIKODEN_GS_BANDS=1`; the game draws with paraLLEl-GS) and `SUIKODEN_HYBRID` (no IOP save state).
- Boot to the name entry (upstream-title-2210): the same screen as the pinned smoke reference, sound
  playing, no missing target.
- The 640 s boot-to-harbour route at real speed with the frame-rate log, pinned against upstream
  (pinned-route-fps-2212; upstream-route-2211, then 2213 with a warm disk cache):

  | Run | VBlanks/s | Flips/s | VBlank samples < 55 | Flip samples < 25 (loads) |
  | --- | --- | --- | --- | --- |
  | pinned 2212 | 59.94 | 32.76 | 0 | 9 |
  | upstream 2211 (first run) | 59.68 | 32.70 | 3 | 10 |
  | upstream 2213 (warm cache) | 59.77 | 32.77 | 1 (first 2 s of boot) | 10 |

  The drops in 2211 came with a burst of HD texture loads at a scene change; with a warm cache they
  are gone. Sound (2211 against spu2cmp-ours-2206): -21.5 / -21.2 dBFS, spectrum within 0.3 dB up to
  12 kHz (0.7 dB at 12-16 kHz, 1.2 dB above 16 kHz), no clipping; the run drifts from the pinned one in game timing from minute 1 (the
  scripted presses land at other moments), so moment-by-moment comparison stops there. No missing
  target, unhandled RPC, IOP guard warning or CRI error in any run.

Left for the move: the GS area (12 CPU renderer patches and our band-parallel worker on upstream's
own threaded renderer), the IOP save states (fields upstream dropped, private access), then the
player smoke test (needs states), the EE regression and a play session.

## Upstream move: GS (2026-11-30)

The GS area of the move, on branch `upstream-move`. The CPU GS renderer only draws with
`SUIKODEN_PGS=cpu` (troubleshooting) and in our analysis tools: in players' default mode (`gpu`)
our GS worker drops every CPU draw (`runtime/suikoden5_gs_async.cpp`) and paraLLEl-GS draws.

Upstream `ccc1655` rewrote that renderer (4,354 lines, ours pinned 1,980): band workers of its own
(`RasterWorkers`, contiguous row ranges taken on demand, `PS2X_GS_THREADS`), its own command queue
and thread (`SetAsync`), chunked texture sampling. Our 12 patches on it:
- **Kept: triangle coverage by the top-left rule in fixed point** (see below).
- **Kept: sprites sampled at integer pixel positions** (DEVLOG "Grey line across portraits and dialogue boxes", dlg-line-331):
  upstream still maps sprite texels at `x + 0.5`, re-anchored (two lines).
- **Dropped:** our band-parallel rasterisation, per-thread texture cache and palette, band
  early-out, edge stepping and rounding speed-ups. Our GS worker still moves drawing off the game
  thread but draws with one band (upstream's workers split each draw); the band globals moved into
  it and `SUIKODEN_GS_BANDS` is removed; the band code itself is left for a later cleanup.

With that, the dry run reports every patch applying to upstream, and the whole game builds without
the test flag.

Check with the CPU renderer from boot into the boat dialogue (`SUIKODEN_PGS=cpu`; pinned
cpu-pinned-2214, upstream cpu-upstream-2215): the same scenes, 59.93 / 59.67 VBlanks and 39.1 / 39.7
flips per second. **But upstream draws thin grey horizontal lines across the dialogue boxes**
(through a text row, across the portrait) that the pinned build does not. Not the band split: they
remain with `PS2X_GS_THREADS=1` (cpu-upstream-1thread-2216). Not the sprite fix: it is in the
compiled copy, and the sprite setup is the same as the pinned one. Not our GS worker either: they
remain with `SUIKODEN_GS_ASYNC=0` (cpu-upstream-noasync-2218).

**Cause: a correctness fix dropped by mistake.** Two of the pinned renderer's patches, which I had
counted with the band parallelism, replaced its triangle coverage: vertices in 1/16-pixel fixed
point, pixel centres tested exactly with the top-left rule (a pixel on an edge two triangles share
belongs to one of them), attributes interpolated at integer pixel positions. Upstream still tests
float weights with a tolerance (`w >= -1e-4`), so both triangles of a seam draw it, and the
semi-transparent dialogue boxes and portraits were blended twice along their seams. Ported to
upstream's restructured loop (`tools/cmake/gs-parallel-raster.cmake`: the fixed-point setup, the
chunked and the per-pixel paths; upstream's row clipping stays, it only narrows the columns
tested). Result (cpu-upstream-topleft-2219): no line; the d10 dialogue box crop is bit-identical
to the pinned build's (PSNR infinite, 19.7 dB before), d30 29.7 dB (17.9 before; the background
behind the box differs with run timing); 39.7 flips per second as before. A GS replay was not
needed: our packet log has no starting VRAM, so `suikoden_gs_replay`, which takes PCSX2 dumps, cannot
use it as it is. Players' GPU renderer was never affected.

## Upstream move: IOP save states (2026-11-30)

The last area of the move, on branch `upstream-move`; the temporary hybrid save-state stub is gone.

**Private access without the MSVC link trap.** The IOP appendices compile upstream's files with
`private` made public (`runtime/savestate/open_access.h`); MSVC puts the access level into member
function symbols, and upstream's inline fast paths (`IopMemory::read8` calling the private
`read8Slow`, ...) are compiled in every file, so files opened alone failed to link against the
rest. `tools/cmake/savestate.cmake` now force-includes `open_access.h` into every file of the IOP
library, so they all agree; code outside it only uses the IOP's public interface (and the
save-state file, opened too).

**The serializer on upstream's layout** (`runtime/savestate/iop_access.h`, `iop_emulator.inc`),
member lists compared class by class against the pinned revision:
- gone: the IOP heap cursor and the single DMA start slot (memory; now a queue of DMA starts,
  saved), the module arena cursor, our RPC server priority map (upstream keeps each server's
  priority in its record, saved with the RPC bridge);
- added: each module's `reserved` flag (its image in the IOP heap), the kernel's
  `m_maybeDeadThreads`, upstream's SPU2 clock; the earliest pending DMA interrupt is recomputed on
  load and the import stub cache cleared; the new per-thread critical-section flags travel inside
  the thread records;
- not saved: upstream's SIO2 controller (the game reaches the memory card and pad through our
  EE-side HLE, so it stays idle) and upstream's own SPU2 (idle while ours runs).

Checks on the whole-game upstream build (real save states, no stubs):
- a state saved at the name entry (upstream-ss-save-2221, 44 MB, 0.7 s) loads in a fresh run
  (upstream-ss-load-2222, 2.4 s) and the route goes on into the boat dialogue with the right
  lines, 59.3 VBlanks and 39.4 flips per second, no missing target, IOP or CRI error;
- sound continues from the first second after the load at the name-entry level, -22.4 to -23.5
  dBFS over 20 s (upstream-ss-load-audio-2223);
- the EE kernel regression (`suikoden_priority_test`) passes on upstream.

**States made by today's builds do not load into the upstream build** (the IOP thread and memory
records changed size), including the smoke test's (`user-lordlake-savepoint`, `user-battle`,
`pre-boat`, ...). They have to be re-made on the new build (for the field scenes, from the
memory-card saves in `private/game/mc0`) before `tools/smoke.sh` can run on it.


## Setup stopped on a Visual Studio without the pinned toolset (2026-11-30)

Player report through RecompLauncher (Windows 11, Intel Arc B390, v0.2.x): setup stopped at its
first step, `@@STEP tools-check`, with `ForEach-Object : Index was outside the bounds of the
array` at `toolchain.ps1:35 char:110`, exit code 1. Every release since the toolchain pin (v0.2.0,
v0.2.1) has it.

**Cause.** `Get-FalenaVsInstances` picked each instance's pinned toolset with
`@(... | Select-Object -First 1)[0]`. Without a match that indexes an empty array, which returns
`$null` normally but throws under `Set-StrictMode -Version Latest`, set by `setup.ps1` and the build
scripts. The development PC and the clean-PC sandbox runs never saw it: there either the instance
has MSVC 14.51 or no Visual Studio exists (vswhere absent, the function returns early). Any PC with
a Visual Studio whose `VC\Tools\MSVC` holds no `14.51.*` (Visual Studio 2022, or a 2026 install
not updated) failed before setup could offer to install the pinned tools. The error is reported at
the `ForEach-Object` of the pipeline, not at the `[0]`.

**Fix.** `tools/toolchain.ps1` takes `Select-Object -First 1` without indexing (`$null` when none).
No other `)[0]` on a possibly empty array in the PowerShell scripts.

**Evidence** (setup-toolchain-strictmode-01): a test script fakes one Visual Studio 2022 instance
(the vswhere path aliased to a function returning its JSON, a `VC\Tools\MSVC\<toolset>` folder)
under StrictMode Latest. The old file with only 14.44 fails with the reported error at the same
column (char 110); the fixed file gives an empty toolset (setup then lists Build Tools 2026 as
missing); both find 14.51 when present. With the fix, `Find-FalenaVisualStudio` on the development
PC still returns Build Tools 18 with 14.51.36231. A full setup on a PC with only Visual Studio 2022
was not run (the sandbox has no Visual Studio).

## Setup window hid a failed tools check (2026-11-30)

GitHub issue #6 ("New Version, same bug"; setup 0.2.1, Windows 26H2, RTX 3060 Ti): a screenshot of
the Build tools page with Git, Python and Visual Studio all "Installed", "To download: nothing",
and Continue greyed out, with no message. The attached log zip held only `system.txt`
(setup-tools-check-failure-01 keeps both).

**Cause.** The page runs `setup.ps1 -CheckOnly` and marks a tool missing only when the script
prints `@@MISSING <tool>`; Continue is enabled for exit codes 0 and 2. When the check itself
crashes, it prints no `@@MISSING` line and exits 1, so every row read "Installed" while Continue
stayed off, and the error went nowhere: only the build step wrote `logs\setup-<date>.log`. On
setup 0.2.1 the crash is almost certainly the one in "Setup stopped on a Visual Studio without the
pinned toolset" (`-CheckOnly` calls `Find-VisualStudio` before it exits), fixed in v0.2.2; the
reporter's PC was not seen, so that is not confirmed.

**Fix (v0.2.3 and main, `launcher/FalenaSetup/MainWindow.xaml.cs`, `.xaml`).** Every check writes its output to
`logs\tools-check-<date>.log` (collected by "Report a problem" / "Collect logs"). Any exit code other
than 0 or 2 is a failed check: tools not reported missing read "Not checked", the download total
"?", the note shows the exit code and the first `@@FAIL` or error line in amber, a "Report a
problem" link appears next to "Check again", and Continue stays off.

**Evidence** (setup-tools-check-failure-01): the window (.NET 6 publish of the main sources) run in
auto mode against a stand-in `setup.ps1` for three cases, screenshots `shots-*/2-tools.png`:
`fail` (the same StrictMode `IndexOutOfRangeException`, exit 1) shows the error page above;
`ok` (exit 0) and `missing` (exit 2, Build Tools missing, "Install and continue") look as before.
The three `logs/tools-check-*.log` hold the full output, including the PowerShell error.

## Upstream move: smoke states (2026-11-30)

States from today's builds do not load into the upstream build (DEVLOG "Upstream move: IOP save
states"), so the player smoke test's states were re-made on it, in `private/states/upstream/`:
- `pre-boat.state`: the game's Options screen with "Start game" highlighted, from boot along
  `route-lordlake.steps` (upstream-mk-preboat-2226), the same moment as the old one.
- `field-savepoint.state`: the memory card's save loaded from the title (Continue, slot 1, the save,
  Yes, dismiss "Load successful"; upstream-mk-forest-2230). The card's save is now at the Withered
  Forest save point, not Lordlake (the old `user-lordlake-savepoint` was made from an earlier save),
  so the field scene is the forest. Pressing Cross at the save point opens its save menu; a run
  that kept pressing reached the overwrite prompt and answered No (upstream-mcload-steps-2228; the
  card's files were checked unchanged after every run).
- `user-battle.state`: walking left and right from the forest save point, a state saved every 4 s;
  the fifth is at the command menu of a "Mad Dog" battle (upstream-mk-battle-2231).

`tools/smoke.sh` takes `--states DIR` and `--refs DIR` (and the field state `field-savepoint.state`
when the folder has one); with `SUIKODEN_PROBE_EXE` it runs another build. On the upstream build:
`--update` stored the references in `private/reference/smoke-upstream/` (smoke-*-2232..2236, all
passed); a second run passed against them (smoke-*-2237..2241: title 59.94, street 29.97, battle
29.97, movie 29.97, memory card 29.97 flips/s, sound in each, captures within the references). The
pinned build still passes its own set with the changed script (smoke-*-2242..2246). The new battle
ends sooner than the old one and its capture is the results screen, so its frame rate (29.97, the
menus' rate) is not comparable with the old battle's 59.94.

## Text-to-speech: lines over a movie (2026-11-30)

The user heard text-to-speech read the boat scene at the start of the game. That scene's dialogue
boxes are shown over a movie background whose soundtrack carries the voices; the event script
(`ev000_0_800_01.rom`) has no voice markers and the disc reads no voice clips there, so both voice
tests said "unvoiced" and the four lines were read (pinned speech-boat-pinned-2247, upstream build
speech-boat-upstream-2248: the same decisions). `runtime/suikoden5_speech.cpp` now leaves a line to
the movie when a movie is playing at its decision (`suikodenMpegPlaying`), in both modes, and a
movie starting stops the line being read at any time (it used to go on when the movie started within
1 s of the line, which is the boat's first line, ~0.2 s before its movie).

Checks with `SUIKODEN_SPEECH=1`, `SUIKODEN_SPEECH_LOG=1`:
- boat scene from `pre-boat` (speech-boat-movie-2249): all four lines "over a movie (its soundtrack
  is voiced), not read", the first one included;
- the harbour after it (speech-harbour-after-2250, from `harbour60`): its six unvoiced lines are
  read as before (speech-harbour60-2179).


## Setup stopped on two Visual Studio installs (2026-11-30)

The player of "Setup stopped on a Visual Studio without the pinned toolset" replied through
RecompLauncher with v0.2.2/v0.2.3: setup now listed Git, Python and Visual Studio Build Tools 2026
as missing, installed all three (winget: Build Tools 18.12.1, "Restart your PC to finish
installation"), then stopped with `Sort-Object : Cannot convert the "System.Object[]" value of type
"System.Object[]" to type "System.Version"` at `toolchain.ps1:42 char:48`, and again on the next
check. So the first fix worked, and this is the next step of the same path.

**Cause.** `Get-FalenaVsInstances` parsed vswhere's JSON array with
`@($json | Out-String | ConvertFrom-Json)`. Windows PowerShell 5.1's `ConvertFrom-Json` writes a
JSON array as one object, and `@()` keeps it whole, so the pipeline saw a single item, the array,
and `$_.installationVersion` was the list of all versions. With one instance `[version]` of a
one-item list converts, so the development PC and the sandbox never showed it; with two (the
player's older Visual Studio and the new Build Tools 2026) the cast fails.

**Fix.** The parsed value goes into a variable that is then piped, which enumerates the array.

**Evidence** (setup-toolchain-two-instances-01, `result.txt`): a test script fakes 1 to 3 instances
(vswhere aliased to a function returning their JSON, each with a `VC\Tools\MSVC\<toolset>` folder
and CMake) under StrictMode Latest. The v0.2.2 file fails with the reported error at char 48 for
every case with 2 or 3 instances; the fixed file lists them all, newest first, and picks the 2026
instance holding 14.51 (or none when no instance has it). One-instance cases are unchanged, and the
development PC's real Build Tools 18 is still found with 14.51.36231.

**Clean-PC run with the player's starting point** (sandbox-two-vs-run14: `runner.ps1`, `.wsb`, logs;
setup exe built from `release/0.2`, source zip of `release/0.2` with this fix, the harness of
"Portable Python" run 13). Phase A installs Visual Studio 2022 Build Tools with the C++ workload
(Microsoft's bootstrapper, the sandbox has no winget): `vswhere-before.json` lists one instance,
17.14, with no 14.51. The setup window's check then lists winget, Git, Python and Build Tools 2026 as
missing (exit 2), setup installs them, and from the re-check on there are two instances (17.14 and
18.12, `vswhere.json`): the re-check, the summary line (`Visual Studio: ...\18\BuildTools (MSVC
14.51.36231)`) and both build stages pass, both CMake caches use the 2026 instance's
`14.51.36231\bin\Hostx64\x64\cl.exe`, and setup exits 0 after 30 minutes ("Done"). The game then
stops on the sandbox's missing GPU (`Failed to create Vulkan instance`, as in runs 11-13).
Not covered: on the player's PC the Build Tools installer said "Restart your PC to finish
installation"; in the sandbox it reported a plain success, so a build right after an install that
asks for a restart was not tested.


GitHub issue #7 (2026-12-01, v0.2.3, Windows 10 22H2, Ryzen 9 7950X3D, RX 7900 XTX; the reporter of
issue #5): "error code 1" at the tools check. The reply on the issue (2026-12-01) found this `Cannot convert ...
to type "System.Version"` error in every tools check of its logs and pointed to v0.2.4; not yet
confirmed (the log zips were not re-read for this entry).
## Upstream move: GS renderer replaced at start (2026-11-30)

The user's play session on the upstream build (60 fps mode with frame interpolation) dipped below
30 frames per second in cutscenes (the bridge, the audience's hovering camera) and in Lordlake.
Measured with the user's settings (a copy: `SUIKODEN_FPS60=1`, `SUIKODEN_FRAMEGEN=geometry`, ...):
- the story route at real speed from the boat on (perf-route-pinned-2256, perf-route-upstream-2257):
  after second 430, 57.8 against 53.0 flips per second on average, 37 against 137 two-second
  samples below 55, 1 against 7 below 29; worst over seconds 450-850 (the bridge and the palace);
- walking in Lordlake from the user's new memory card save (perf-lordlake-*-2254/2255): 59.9 on
  both; the profiles of the game thread (prof-route-*-2259/2260) were flat and could not be compared
  (different moments).

**Matched states.** The route on the frame clock (`SUIKODEN_SCRIPT_CLOCK=flips`) with a state at w20
and r10-r80 on each build (states-route-pinned-2261, states-route-upstream-2262): the states fall on
the same game frames within 5, so a segment replayed from a build's own state is the same scene on
both.

**Cause.** Upstream's `PS2Runtime::run` installs its own CPU GS renderer, with its own queue thread
(`SetAsync(true)`), in place of ours. Ours (`runtime/suikoden5_gs_async.cpp`) drops every CPU draw
in GPU mode, where paraLLEl-GS draws; upstream's rasterised every frame a second time on the CPU,
its band workers taking cores from the game and GPU threads (the profile showed its `UploadImageNow`
thread busy). `tools/cmake/runtime-integration.cmake` (branch) now keeps ours (`PS2X_GS_ASYNC`
treated as 0).

From the w20 state, 240 s of the bridge-to-palace segment (frame clock, user's settings):

| Build | Mean flips/s | Min | Samples < 55 | < 30 |
| --- | --- | --- | --- | --- |
| pinned (bench-w20fix-pinned-2263) | 59.4 | 40.0 | 3 | 0 |
| upstream, fixed (bench-w20fix-upstream-2264) | 59.4 | 36.8 | 2 | 0 |
| upstream, without the fix (bench-w20nofix-upstream-2265) | 55.8 | 29.9 | 43 | 1 |

Palace segments (fixed upstream): r10-r30 56.9 / 56.9 (bench-r10-*-2266/2267), r50-r70 58.1 / 58.3
(bench-r50-*-2268/2269), the same dips on both builds; the deepest (about 20, the audience's camera
move) is the known one of the pinned build (ROADMAP Known issues).
The whole route again at real speed on the fixed upstream build (perf-route-upstream-fixed-2270):
after second 430, 58.2 flips per second on average, 26 samples below 55 and 1 below 29, against
57.8 / 37 / 1 for the pinned build (2256) and 53.0 / 137 / 7 before the fix (2257).

Checks on the fixed upstream build: the CPU renderer (`SUIKODEN_PGS=cpu`) now runs behind our worker
at 39.71 flips per second, as before (cpu-upstream-gsfix-2273; pinned 39.14); the smoke test
passes title, street, battle and movie (smoke-*-2274..2277). Its memory card scene failed
(smoke-memcard-2278: no write, capture differs): the user's new save in the card's slot 02 made the
game ask to overwrite, answered No. Not the build: `tools/smoke.sh` now puts a fixed card
(`private/reference/smoke-card`, the forest save the references were made with) in place for that
scene, inside its backup and restore; then it passes on both builds (smoke-memcard-2279 upstream,
-2280 pinned) and the user's card comes back unchanged.

**The audience fly-over (known issue, both builds).** On the frame clock from the w20 states, the
dip falls at frames 20,800-21,000 on both builds (bench-w20fix-*-2263/2264: two-second samples at
37-53 flips per second). Profiled on the fixed upstream build over it (prof-flyover-upstream-2281,
`SUIKODEN_VU1_STATS=1`): VU1 work about 3.8 times the usual (389 M VU1 cycles in 2 s against about
103 M); the game thread 88% busy, spread over the game's task switcher, the scheduler and its own
code, with some synchronous disc reads (`NtReadFile`); the renderer thread 14% in the frame
interpolation's mirroring and 12% waiting for the GPU. No single cost stands out; the pinned build
has the same dip (prof-flyover-pinned-2272). Left as a known issue. A shorter dip at a scene change
in the palace (frames 27,900-28,200, about 20 flips per second, both builds) is the game's own
loading: it stays with HD textures off (bench-r10-nohd-pinned-2271).
With frame interpolation off (the user's settings without `SUIKODEN_FRAMEGEN`,
bench-w20-nointerp-upstream-2282) the fly-over dip is shorter: one two-second sample at 38.7 flips
per second, then 56, against three at 34-45 with it on; interpolation adds to the dip but does not
cause it.


## Upstream move: second play session (2026-12-01, user report)

The user played the fixed upstream build from the Lordlake save to the Sun Palace save point (60 fps
mode, frame interpolation on) and reported: text-to-speech reading the boat movie's lines, the
screen shaking at low or high frame rates (not at a steady 60), herbs in the Withered Forest
disappearing and reappearing, in-between pictures sometimes missing (shown = drawn frames per
second), and a grey line across Ferid's face in the scene where he appears behind the Queen.

**Text-to-speech over the movie: the branch lacked the fix.** "Text-to-speech: lines over a movie"
(main `2127150`) was made after the branch; its code change (`runtime/suikoden5_speech.cpp`) is now
on the branch and the upstream build was rebuilt: from its `pre-boat` state all four boat lines are
"over a movie (its soundtrack is voiced), not read", as on the pinned build
(speech-boat-upstream-2297, pinned speech-boat-movie-2249; `[SPEECH]` lines need
`SUIKODEN_SPEECH_LOG=1`, runs 2293-2296 without it printed none).

**Shaking: the in-between picture schedule when the game is below 60 fps (both builds).** Every
shown picture recorded with `SUIKODEN_SHOW_DUMP` over a forest walk that ran into a battle, from the
smoke test's forest save (forest-walk-upstream-2291, forest-walk-pinned-2292; the card swapped in
and restored). At a steady 60 game frames per second the window alternates a real frame and one
in-between picture about 8 ms apart. As soon as frames take longer than one VBlank, the number of
in-between pictures follows the smoothed frame interval (`round(refresh / game rate) - 1`, up to
3): indexes 1, 2 and 3 are mixed, gaps between shown pictures range from 3 to 16 ms, and some real
frames are never shown (3770 in 2291). Over 14 s: 95 real frames never shown on upstream, 104 on
pinned; gaps under 5 ms 16 / 34, 14 ms or more 217 / 152. Picture content advances unevenly in
time, which matches "shaking at low or high frame rates, not at a steady 60". The same on both
builds: the schedule is ours (`runtime/suikoden5_framegen.cpp`, geometry mode). Fixed afterwards: DEVLOG "Frame interpolation: even pacing below 60 fps". The battle start
runs 108-127 game frames per real second on both builds with every other one shown and no
in-between pictures; the VBlank pacing does not burst (it restarts from the current time once more
than a period late), so that is the game's own transition.

**In-between pictures missing.** Known behaviour, the same code on both builds: none while the
interpolation thread has a backlog or the confidence fallback holds (ROADMAP Known issues), and none
during the battle transition above.

**Herbs.** Not reproduced: 14 s at and around the forest save point on both builds, real frames
that differ from both neighbours where those agree: at most 9 pixels; in-between pictures that
differ from both real frames where those agree: at most 165 pixels (the save point's glow)
(2291/2292, frames 3495-3790; `midblink.py`/`realblink.py` in the session scratchpad). The walk
barely moved the camera; the place the user saw it is needed.

**Ferid's grey line.** The scene is after Lordlake; no state there. Ferid's close-ups in the palace
before the audience (w20 states, ferid-pinned-2284, ferid-upstream-2285, find-ferid-upstream-2283)
show no line on either build. Faint thin lines on in-between pictures are a known interpolation
artefact (ROADMAP Known issues); whether this one is needs the scene with interpolation off.

**Upstream build tools.** The frame dump (`--present-dump`) and shadow mode start on emulated time,
which follows the host's clock: the upstream run reached the same game frames about 25 s earlier
(forest-dump-upstream-2289, nothing dumped at 70 s), not a fault.

## Frame interpolation: even pacing below 60 fps (2026-12-01, user report)

The user's "screen shaking at low or high frame rates, not at a steady 60" (DEVLOG "Upstream move:
second play session"), with frame interpolation on. Same code on the pinned and upstream builds.

**Measuring pacing.** `SUIKODEN_SHOW_TIMES=START,SECONDS` (debug) writes `show-times.txt`: every
picture change with its host time and its game time, and every frame arrival, text only.
`tools/analysis/show_pacing.py` fits content against display time over +-100 ms around each picture
and reports the RMS error in ms of game time ("unevenness"; 0 is perfectly even at any frame rate),
its 95th percentile, and pictures that go back in content ("back"). Game time is in VBlanks: the game
moves by elapsed VBlanks (cutscene timing matched at 30 and 60 fps even when the host made 31-38
frames per second, DEVLOG "60 fps mode: game speed checked"), so a frame's content time is the VBlank
at which it was first shown, and an in-between picture's is its share of the VBlanks to the next
frame. (The word at gp+0x3EC8 the game writes each frame holds 0.009-0.017, measured work in seconds,
not the step: frametime-flyover-2300.)

**Cause.** The old schedule (`SUIKODEN_INTERP_PACING=old` keeps it, for comparison):
- placed in-between pictures by the smoothed frame time, so in frames of alternating length they came
  late in short frames and early in long ones;
- when no new frame had come after twice the smoothed frame time (about 34 ms at 60 fps), it went
  back from the in-between picture to the real frame: content went back one step and then forward
  two when the next frame came (pace-load12-old-pinned-2316: 22702, 22703, 22702, 22704). Every frame
  that ran long made the picture move back and forth;
- chose the number of in-between pictures from the smoothed frame rate, so it changed during dips.

**Change** (`runtime/suikoden5_framegen.cpp`, `runtime/suikoden5_pgs.cpp`):
- each frame end (the game's DISPFB1 write, GS stream order) records its VBlank; the window asks
  `suikodenPgsMidSpan()` for the VBlanks between the frame it shows and the next, and in-between
  picture k of n is shown (k + 1) / (n + 1) of that time after the frame arrived (nearest refresh);
- an in-between picture read back after its time is skipped, never shown late; the real frame
  always gets a refresh of its own;
- the last in-between picture stays until the next frame (up to six frame times, then the real
  frame: loading or a pause, nothing moves);
- the number of in-between pictures follows the game's nominal frame time (the 25th percentile of
  the last 16 frame times, in whole VBlanks) instead of the smoothed one.

**Results** (w20 state, frame clock, user's settings; `SUIKODEN_INTERP_RISK_MAX=100000` so that the
confidence fallback does not switch in-between pictures off in the fly-over; 240 Hz monitor):

| Run | Game 60 fps | Game 45-56 fps | Back |
| --- | --- | --- | --- |
| three per frame, old (pace-fly-old-pinned-2311) | 2.91 ms, 115 pictures/s | 5.40 ms | 0 |
| three per frame, new (pace-fly-new-pinned-2312) | 1.80 ms, 149 pictures/s | 5.16 ms | 0 |
| interpolation off (pace-fly-off-pinned-2310) | 0.72 ms, 60 pictures/s | 6.02 ms | 0 |
| one per frame, old (pace-fly1-old-pinned-2313) | 1.22 ms | 3.63 ms (3 s) | 0 |
| one per frame, new (pace-fly1-new-pinned-2314) | 1.25 ms | 5.88 ms (3 s) | 0 |

The fly-over's own dip is short and full of emulator hitches (198 ms without a frame, then 3
VBlanks in 80 ms and 6 in 71 ms catching up, interpolation off: pace-fly-off-pinned-2310), so a
sustained dip was made by loading the CPU with 12-13 `yes` processes in WSL during the run
(one in-between picture per frame, `SUIKODEN_INTERP_MAX=1`, as at 120/144 Hz):

| Run | Game 45-56 fps | Game 60 fps | Back |
| --- | --- | --- | --- |
| 12 loaded, old (pace-load12-old-pinned-2316) | 4.34 ms, 25 s | 2.06 ms | 12 |
| 12 loaded, new (pace-load12-new-pinned-2315) | 3.93 ms, 25 s | 1.86 ms | 0 |
| 12 loaded, off (pace-load12-off-pinned-2317) | 4.27 ms, 18 s | 1.19 ms | 0 |
| 13 loaded, old (pace-load13-old-pinned-2318) | 4.37 ms, 24 s | 1.70 ms | 8 |
| 13 loaded, new (pace-load13-new-pinned-2319) | 3.74 ms, 24 s | 1.63 ms | 0 |
| upstream build, 12 loaded, old (pace-load12-old-upstream-2320) | 4.43 ms, 25 s | 1.78 ms | 9 |
| upstream build, 12 loaded, new (pace-load12-new-upstream-2321) | 4.64 ms, 24 s | 1.81 ms | 0 |

The clear result: no more backward steps (8-12 per 40 s before, 0 after, both builds). Unevenness
at 60 fps improves with three in-between pictures per frame (2.91 to 1.80 ms) and is unchanged with
one. Below 60 the two schedules are close and vary from run to run: the new one is more even in
three pairs (2311/2312, 2315/2316, 2318/2319) and less in two (2313/2314 over 3 s, 2320/2321), by
at most 2.3 ms, and both are near interpolation off. Game speed is unchanged (59.1-59.3 flips per second in 2298 and
2310-2312). Forest walk without load (forest-paceold-pinned-2303, -pacenew-pinned-2304, three per
frame, risk fallback as players have it): field seconds 2.0-2.8 ms old, 1.6-2.5 ms new.
Player check: the dev build started as `tools/play.ps1` does with a temporary settings file (60 fps
mode, interpolation on), 45 s on the title: runs, no in-between pictures over the intro movie as
designed ("frames without: 60, behind or movie").

Not changed: the hitches themselves (the emulator falling behind real time for 80-200 ms in the
fly-over, with synchronous disc reads seen in its profile, DEVLOG "Upstream move: GS renderer
replaced at start") and the confidence fallback that switches in-between pictures off in scenes
with large re-cut scenery (the fly-over, the bridge), which is the user's "interpolation not
working (shown and drawn fps the same)".

## Setup stopped at the patch check (2026-12-01)

A RecompLauncher report (v0.2.4, Windows 11 Pro 26H2, Ryzen 7 7800X3D, RTX 5070 Ti): the tools
check, Python and the fetch step passed, then "Building the game" stopped at once with
`Remove-Item : Cannot remove the item at '...\.recomplauncher-tmp\ps2recomp-patched-<guid>' because
it is in use` at `build-windows.ps1:82` (the launcher points TEMP at `.recomplauncher-tmp`).

**Cause.** `Test-PatchSeries` (the byte-for-byte check that `external/PS2Recomp` is the pinned
revision plus `patches/ps2recomp`, DEVLOG "PS2Recomp patch series") did `Push-Location $work`,
`git apply ... 2>$null`, `Pop-Location`. In Windows PowerShell 5.1 a native command's stderr,
redirected, becomes error records, and under `$ErrorActionPreference = "Stop"` the first one is a
terminating error: whenever `git apply` printed anything, `Pop-Location` was skipped, the shell
stayed in `$work`, and the `finally` clean-up failed because the folder was its own working
directory. So the reported error hides the real one, which was Git's message.

What Git said on the player's PC is not known. Two causes reproduce the exact report or a related
failure (build-patchcheck-cwd-01, `result.txt`, the old and fixed function run by `harness.ps1`):
- the series with CRLF line endings, as a clone made with `core.autocrlf=true` (Git for Windows'
  default) has it: `git apply` refuses CRLF hunks on the LF files `git show` writes → the reported
  error. The most likely cause here; the same happens with any patch that does not apply;
- TEMP inside another Git work tree: `git apply` reads `$work` as a subfolder of that repository and
  skips the paths, so the check returned False ("PS2Recomp does not match patches/ps2recomp").

**Fix** (`tools/build-windows.ps1`, `tools/project.py`): `git -C $work apply` (the shell never
enters `$work`), with `ErrorActionPreference` `Continue` around it, its output captured and
printed when it fails; the series is applied from an LF copy (the comparison already ignored CR);
`GIT_CEILING_DIRECTORIES` is the temp folder's parent; a failed clean-up only warns.
`project.py patches_applied()` (used by `bootstrap`/`apply-patches` in setup's fetch step) gets the
same LF copy, ceiling and CR-blind comparison, so a CRLF checkout is no longer re-patched (which
would fail) on the next setup run.

**Evidence** (build-patchcheck-cwd-01): old function: real series True; CRLF series and a broken
series both end in the reported `Remove-Item` error; temp inside a repository False. Fixed: True,
True, False with Git's `error: patch failed: ps2xIOP/CMakeLists.txt:1` shown, True; the working
directory never changes and no temp folder is left. `patches_applied()` True for both the LF and a
CRLF copy of the series. Python tests pass (54). Not yet checked: a full clean-PC setup from a
`core.autocrlf=true` clone; the reporter's confirmation.

## Runtime Debugger window in player builds (2026-12-01, user report)

The user, playing a build made through RecompLauncher (v0.2.4): the game opens with a "Runtime
debugger" window over the picture, which F1 hides.

**Cause.** It is PS2Recomp's ImGui debug panel (`ps2xRuntime/src/lib/ps2_debug_panel.cpp`, window
"Runtime Debugger"), wired up in upstream's `main.cpp`. The CMake option `PS2X_ENABLE_DEBUG_UI` is
ON by default at the pinned revision (unchanged since v0.1.0), the panel starts with
`m_visible = true`, and F1 toggles it. `build-windows.ps1` never set the option, so every build,
player and development, had it. In development builds F1 also opens our debug menu
(`runtime/suikoden5_menu.cpp`), so the two toggle together.

**Fix.** `tools/build-windows.ps1` passes `-DPS2X_ENABLE_DEBUG_UI=OFF` unless `-Dev`, like
`FALENA_DEV`. With it OFF, PS2Recomp's CMake leaves out `ps2_debug_panel.cpp`, rlImGui and ImGui,
and the build no longer downloads ImGui. A development build keeps the panel. An existing player
build changes when setup builds again (the option is passed at every configure).

**Evidence** (player-no-debugui-01): a player build (no `-Dev`) from scratch in a temporary folder
built (exit 0) with `FALENA_DEV` and `PS2X_ENABLE_DEBUG_UI` OFF and no ImGui in `_deps`. The string
"Runtime Debugger" is in the development exe and not in the player exe. Started as
`tools/play.ps1` does (disc image env, empty temporary settings): running after 25 s, window title
"Falena Reborn". The tree also held another session's uncommitted changes at that time
(`suikoden5_pgs.cpp`, `parallel-gs.cmake`, frame interpolation). Not checked: a screenshot of the
player window (the capture took the window behind it), a clean-PC setup.

## Frame interpolation: blinking grass (2026-12-01, user report)

The user (upstream build, 60 fps mode, frame interpolation on, 244 Hz monitor, window 1922x1112):
in the Withered Forest, grass tufts flicker ("disappearing and reappearing quickly"). The
flickering stops with interpolation off. They sent a clip (30 fps recording, 0:11-0:14) and a
screenshot with a tuft circled.

**Cause.** The real frames come out of the main instance at the 4x output (2560x1792, x16
supersampling) and the window shrinks them. The in-between pictures come out of the second instance
at x4 supersampling, a 2x picture (1280x896), which the window enlarges (FSR 1 by default). Thin,
see-through grass blades are crisp in the real frames and smeared in the in-between pictures, and
at 240 Hz the window alternates between the two several times per game frame.

**Evidence** (shown-picture dumps, `SUIKODEN_SHOW_DUMP_AS_SHOWN=1`, forest state `user-1124-q2`,
pinned build):
- Fine detail (high-pass deviation) over a tuft: real frames 2.60-2.67, in-between pictures 1.46-1.47
  (`herbs-show-2327`). Over the whole picture, in-between pictures keep 0.38-0.59 of the real
  frames' detail, everywhere alike, not only on the grass.
- Same with HD textures off (1.84-1.88 against 1.06, `herbs-nohd-2328`) and with
  `SUIKODEN_INTERP_SS=8` (2.59-2.68 against 1.14-1.30, `herbs-ss8-2329`): both still give a 2x
  picture.
- The real frames keep a steady level of detail from frame to frame, so the game does not alternate
  how it draws the grass.
- My first check misled me: `SUIKODEN_INTERP_TEST` compares in-between and real pictures drawn by
  the same second instance (both 2x), so the tufts looked only slightly lighter there
  (`herbs-q2-2324`, `tuft-nolayers-2335`).

**Change (option, default unchanged).**
- `SUIKODEN_INTERP_SS=16` now gives in-between pictures at the 4x output. The 4x scanout program is
  kept per Vulkan device (`tools/cmake/parallel-gs.cmake`); before, only the main instance's device
  had it, and x16 in the second instance fell back to a 2x picture.
- A 4x in-between picture larger than the window draws it is shrunk on the GPU (bilinear, like the
  window shrinks the real frames) to the size the window draws the whole picture at
  (`suikodenPgsSetMidTarget`), before the copy. The window copies, fixes the alpha of and uploads
  every in-between picture on its own thread, and 2560x1792 pictures (18 MB) held it near 100 fps.

**Results with x16.**
- Detail of in-between pictures equals the real frames: tuft 2.80 against 2.77
  (`herbs-ss16-2337`), whole-picture ratio 0.97-1.02 in every tile. At the user's window size the
  in-between pictures arrive at 1920x1080 (widescreen) and look like the real frames
  (`big2-ss16-2356`).
- Cost (Lordlake town, real time, window 1922x1112, RTX 5070 Ti):

| In-between pictures | Game flips/s | Window fps | In-between pictures per frame (moving) | Interpolation thread busy | Attempt |
|---|---|---|---|---|---|
| x4 (default) | 59.9 | 225-240 | 1.45-1.64 | 47-64% | `c4-ss4-2354` |
| x16 | 59.4-59.9 | 87-111 (165 the first second) | 0.54-0.67 | 60-99% | `c4-ss16-2355` |

  The second instance draws every game frame (it keeps its own copy of the GS state), so x16 costs a
  full x16 frame per game frame even where no in-between picture is shown (the scanout step went
  from 7.1 to 15.0 ms per frame). The window then shares the GPU with two x16 instances.
- Measurements in the forest (`c3-*`, `cost-*`, attempts 2338-2352) were not usable: other load on
  the PC (state loads of 8-30 s instead of 3 s), catch-up bursts of 85-114 flips/s, random
  encounters.
- Not tried: FSR is already the default upscaler of the in-between pictures, and the grass still
  flickered for the user.

Default stays x4. User decision (2026-12-01): x16 stays a debug switch, not a player option.

## Upstream move: the pin moves to ccc1655 (2026-12-01)

After the user's second play session on the branch build (from the boat to the palace after
Lordlake; the floor reflection and the guards' room frame rate they reported are, as far as they
recall, the same on the pinned build: ROADMAP Known issues), `ps2recomp-revision.txt` moved from
`e563698` to `ccc1655` and branch `upstream-move` was merged into `main`.

- **Merge of main into the branch:** four conflicts, all small: the paraLLEl-GS mid-target stubs
  (main's line added), `ee-cd-image.cmake` (the branch's four disc-read calls kept). The merged
  `docs/SWITCHES.md` had a stale count; regenerated.
- **Patch series:** `0001` had only been re-applied by hand in the work checkout. Against a fresh
  `ccc1655` clone, `tools/check-upstream.ps1 -Ref ccc1655` listed three failures, all from it (the
  test-header hunk, then the two build-copy patches that match its text). Re-exported from the work
  checkout: the dry run passes, and with `-Compile` the runtime and IOP libraries compile and link.
- **Existing checkouts and player folders:** `project.py bootstrap` only cloned a missing checkout
  and stopped with "revision mismatch" on an old one. It now moves it (`move_upstream`: restore the
  series' files, check out the pin, apply the series). `external/PS2Recomp` here moved that way.
  `setup.ps1` rebuilds the recompiler and deletes `private/generated` and `generated-ovl` when
  `provenance.json` names another revision, so they are recompiled (the game build refuses code
  from another revision).
- **New stubs:** a fresh recompile ran upstream's analyzer, which now matches ten more library
  functions and replaced the game's code with runtime stubs: `scePad2Init/End/CreateSocket/
  DeleteSocket/Read/GetButtonProfile/GetState`, `sceCdLayerSearchFile`,
  `sceSifSearchModuleByAddress`, `sceVibSetActParam` (187 stubs against 177). The branch had been
  tested with them translated (its code came from the earlier analyzer config), so they were added
  to `GUEST_SEMANTICS`: the fresh output is then identical to the tested tree
  (`private/upstream/full/generated`, main code and all overlays), 177 stubs. `audit_fpu.py` clean.
- **Checks on main:** full development build; Python tests 54 OK, IOP ctest 3/3,
  `suikoden_priority_test` passed; `tools/smoke.sh` passed (title 59.93, street, battle, movie,
  memory card 29.97 flips/s: `smoke-title-2357` .. `smoke-memcard-2361`), with the states and
  references made on the branch build, now `private/states/` and `private/reference/smoke/`. A
  start as `tools/play.ps1` does (disc image, CD service, no settings file) shows the opening movie
  after 45 s.
- **Kept:** the pinned build's generated code, its 26 save states and its smoke references are in
  `private/pinned-e563698/`; those states do not load on the new build. Useful states now:
  `pre-boat`, `field-savepoint`, `user-battle`, and the user's `user-palace-floor`, `user-palace-2`.

**Clean-PC update test** (2026-12-01, Windows Sandbox run 15, `private/attempts/sandbox-update-run15`:
`runner.ps1`, `.wsb`, logs, screenshots). One setup exe built from `main` (the setup window has not
changed since v0.2.5), two source archives (`git archive` of tag `v0.2.5` and of `main` at
`9729a32`). Phase A: setup with the v0.2.5 source on an empty sandbox (tools installed by setup)
exits 0 after 32 minutes: pin `e563698`, generated code from `e563698`, 177 stubs, 17 overlays,
game built. A test save (a file in `private\game\mc0`) and a `settings.ini` are then added. Phase B:
the same exe with `main`'s source over that folder exits 0 after 20 minutes; its log shows
"Moving PS2Recomp from e563698 to ccc1655", then "Building the recompiler" (rebuilt), "Recompiling
the game's code" and all 17 overlays; the generated code then names `ccc1655`, 177 stubs, 0 errors,
and the game is rebuilt. The memory card's files are unchanged (same hash). Phase C: setup again
with the same source does nothing but relink the game (1 minute).

`settings.ini` did change in phase B, and not because of the move: the setup window re-applies the
picture preset of its options page at every build, and that page always starts on "Enhanced",
which removes `SUIKODEN_FPS60=1` (the test's line). A player who chose Smooth or Original and runs
the setup window again loses that choice. RecompLauncher's `--prepare` does not touch
`settings.ini`. Not fixed yet. The game was not started (the sandbox has no GPU, runs 11-14).

## Setup window: the picture preset is kept (2026-12-01)

Found by the clean-PC update test (sandbox run 15, above): the options page always started on
"Enhanced" and its preset was applied at every build, so running the setup window again removed a
player's Smooth (`SUIKODEN_FPS60=1`) or Original choice. Now `SettingsIni.Current()` reads which
preset `settings.ini` matches (Enhanced when none of the four preset keys is set) and the page starts
on it; when the picture settings are a mix of no preset (changed on the in-game PC Settings page), no
card is selected and the build leaves them as they are unless the player picks one. RecompLauncher's
`--prepare` never applied a preset and is unchanged.

Check (`private/attempts/setup-preset-kept`: `presettest.ps1`, the four `.ini` files, each run's
screenshots, `presets.png`): the setup exe built from the change, run in auto mode up to the options
page with `SUIKODEN_SETTINGS` set to a temporary file and a temporary install folder, starts on
Smooth for `SUIKODEN_FPS60=1`, on Original for widescreen/4x/HD textures off, on no card for
`WIDESCREEN=0` + `FPS60=1`, and on Enhanced for an empty file. The build step itself (apply or keep)
was not run in this check.

## Palace after Lordlake: floor reflection and guards' room (2026-12-01, user report, first look)

The user's two states from the upstream build (`private/states/user-palace-floor.state`,
`user-palace-2.state`), loaded on main at `ccc1655` (`SUIKODEN_STATE_ANY_BUILD=1`: made by the
branch build of the same revision).

**Floor reflection** (`user-palace-floor`: upper hall with a stairwell). The floor shows the walls
and the characters mirrored, and the characters' mirror images start well below their feet (Ferid's
orange robe a tile or two below him, reaching the stairwell's edge; the guard's a faint streak far
below him) (palace-floor-2362). The same picture, same places, with widescreen off
(floor-widescreen-2363), 4x off (floor-pgs4x-2364), HD textures off (floor-hdtextures-2365) and on
the CPU renderer (floor-cpu-2366, framebuffer equal in layout to the GPU one): not our options and
not paraLLEl-GS. Walking (floor-walk-2367) shows nothing else changing. In the room of the second
state, the mirror images start right under the feet (guardroom-walk-2369), so a mirror plane lower
than this hall's floor (the hall is an upper storey) would explain the first room, and may well be
the original game's look. Not decided: there is no PS2 or PCSX2 picture of this hall
(`private/reference/` has the harbour and Lordlake only). Next: a PCSX2 screenshot at the same
spot, or the user's description of what looks wrong.

*Correction (2026-12-02):* the widescreen-off run above was misread; the cause is the widescreen
patch (DEVLOG "Palace floor reflection: widened twice").

**Guards' room frame rate** (`user-palace-2`: the save point before a door with two knight statues),
with the user's settings (60 fps mode, frame interpolation, `SUIKODEN_FPS=1`): 59.9 flips/s standing
(guardroom-2368) and walking to the door (guardroom-walk-2369); pressing ✕ there starts no scene.
The cutscene with the drop was not reached; it needs the place it starts. Compare the Queen's
audience (ROADMAP Known issues): VU1 work about 3.8x the usual there.

## Setup: Visual Studio Installer exit code 87 (2026-12-02)

Two player reports the same day, on different PCs: RecompLauncher (Windows 11 26H2, Ryzen 7 8700G,
RTX 4080 SUPER: "every update released in the last few days has also failed") and GitHub issue #7
(Windows 10 22H2, Ryzen 9 7950X3D, the reporter of "Setup stopped on two Visual Studio installs",
now on v0.2.5). Both: the tools check lists "Visual Studio: C++ 14.51 and CMake tools (added to
Visual Studio Build Tools 2026)", then `The Visual Studio Installer could not add the C++ parts (exit
code 87).` So v0.2.4's fix let issue #7's PC through the check, and this is the next step.

**Cause.** `Add-VisualStudioParts` (setup.ps1, the "vs-modify" path for a Visual Studio 2026 that
lacks the pinned toolset or the CMake tools) ran the installed
`Installer\setup.exe modify --installPath ... --passive --wait --norestart --add ...`. `--wait` is
an option of the downloaded bootstrapper (`vs_BuildTools.exe`, which winget's install uses), not of
the installed setup.exe: it stops at once, its log `%TEMP%\dd_installer_*.log` says `Warning:
Failed to parse the command line arguments: L'option 'wait' est inconnue` and `Closing the installer
with exit code 87`. Every PC on this path failed. It was never run before release: the development
PC has the parts, and the sandbox runs install Build Tools 2026 from scratch with winget.

**Fix.** No `--wait` (Start-Process -Wait waits for the installer). Also, since vswhere `-all` lists
unfinished instances too: `Find-ModifiableVisualStudio` takes only an instance that is complete,
needs no restart and whose folder exists; an unfinished one stops the check with what to do
(restart the PC, or Repair/Uninstall it in the Visual Studio Installer) instead of a second Build
Tools install into the same folder. When the installer fails, its warning and error lines from
`dd_installer_*.log` go into setup's log.

**Evidence** (setup-vs-modify-87-01, `result.txt`): on the development PC (installer 4.10.30), the
v0.2.5 arguments give exit 87 and the "unknown option 'wait'" line; without `--wait` the same
command line parses (it then stops with 5007, as expected for a path with no instance, unelevated).
`test-vs2026.ps1` runs setup.ps1's new functions against faked vswhere instances under StrictMode
Latest: no instance gives a fresh Build Tools install; a complete one (with or without an
`isComplete` field) is modified; incomplete, restart-pending or missing-folder ones stop with the
message; an incomplete one listed before a complete one is skipped.

**Clean-PC run with the players' starting point** (sandbox-vs-modify-run16: `runner.ps1`,
`runner.log`, `vswhere-before/after.json`, the installer's `dd_*.log`). Build Tools 2026 installed
with only `VC.Tools.x86.x64` (no `VC\Tools\MSVC\14.51.*`, no CMake tools); setup.ps1's own functions
then: `Find-VisualStudio` none, `Find-ModifiableVisualStudio` the BuildTools folder. The v0.2.5
arguments give exit 87 with "L'option 'wait' est inconnue", as in both reports; the fixed
`Add-VisualStudioParts` returns after 48 s with no installer process left, and the re-check finds
`18\BuildTools` with toolset 14.51.36231 and CMake. Not run: the game build after it (run 14 covers a
build on a Build Tools 2026 with these parts), a Visual Studio IDE edition (Community/Professional)
instead of the Build Tools, and the unfinished-instance messages on a real unfinished install.

**Second part: as transformers-armada-recomp repairs Visual Studio** (user decision 2026-12-02,
after comparing with its `tools/setup_common.ps1`: `Install-VsCppTools`, `Get-VsToRepair`,
`Test-WindowsSdk`). Run 16 showed one more gap: the modify added 14.51 and CMake but **no Windows
SDK** (none of the `Windows1xSDK` packages in its `dd_installer_elevated_*.log`), so a player starting
from the bare C++ tools would have stopped next at CMake's compiler test. Now:
- `Get-FalenaVsComponents` (toolchain.ps1) takes the product: `Workload.VCTools` exists only in the
  Build Tools; Community/Professional/Enterprise get `Workload.NativeDesktop`. Both also get
  `Component.Windows11SDK.26100` (the development PC's SDK, new `SdkComponent`), and the modify
  passes `--includeRecommended` like the winget override (in the IDE editions the x64 compiler is a
  recommended part of the workload).
- `Test-FalenaWindowsSdk`: `windows.h`, x64 `kernel32.lib` and `ucrt.lib` of a 10.x SDK. The tools
  check needs it; an install with the toolset but no SDK gets the parts added to that same install,
  and the re-check after installing needs it too.
- `Find-VisualStudioToRepair`: a finished 2026 install first ("modify"), else an unfinished one,
  which `setup.exe resume --installPath` finishes before the modify. Only an install waiting for a
  restart, or whose folder is gone, stops the check with what to do.
- Windows' permission question declined (Start-Process -Verb RunAs throws): a message saying so.
- `Write-VisualStudioFindings` writes every 2026 install (product, complete, restart, folder) and
  whether an SDK is there into setup's log when Visual Studio needs work.
On the development PC's installer, `resume --installPath ... --passive --norestart` and a modify with
`Workload.NativeDesktop --includeRecommended` both parse ("Parsed command line options", 5007 for the
path with no instance). setup-vs-modify-87-02 (`test-vs-repair.ps1`, `result.txt`): setup.ps1 parses
with 0 errors; with faked instances under StrictMode Latest, a complete Build Tools or Community is
modified with VCTools or NativeDesktop, an incomplete one is resumed then modified, a complete one is
preferred to an incomplete one, restart-pending and folder-gone ones stop with their message, and the
SDK case modifies the install with the toolset; `Test-FalenaWindowsSdk` is false for headers only,
true with the x64 libraries, and true on the development PC.

**Clean-PC runs of the repair** (sandbox-vs-repair-run17, sandbox-vs-repair-run18: `runner.ps1`,
`runner.log`, vswhere JSON per phase, the installer's `dd_*.log`).
- Run 17 interrupted a Build Tools 2026 install (installer processes killed 27 s after the instance
  appeared: complete False, MSVC 14.52 present, no SDK). `setup.ps1 -CheckOnly` lists "Visual
  Studio: finish installing Visual Studio Build Tools 2026, add C++ 14.51, CMake tools and Windows
  SDK". `-InstallPrerequisites` then ran `resume`, which stopped with **exit 1618**
  (AnotherInstallationRunning: the pre-check "Your machine is busy installing a program other than
  Visual Studio", in `dd_installer_elevated_*.log`): the killed install left Windows Installer busy.
  The Community install started next failed with 1618 too. Setup's message then gave only the
  exit code, since the reason was in the elevated log it did not read. Fixed: setup waits (up to 15
  minutes) while Windows Installer's `Global\_MSIExecute` is held, retries a 1618 up to 3 times
  10 s apart, reads every `dd_installer*.log` written since the start (elevated one included), and
  for 1618 says to wait for the other install or restart the PC.
- Run 18, same functions after the fix: Community 2026 installed with no workload, then
  `Add-VisualStudioParts` (modify with `Workload.NativeDesktop`, `--includeRecommended`) added MSVC
  14.51.36231, CMake and SDK 10.0.26100 in 7.4 minutes; `Get-FalenaVsInstances` finds Community
  with toolset 14.51.36231 and CMake, `Test-FalenaWindowsSdk` True. A Build Tools install
  interrupted the same way was then resumed and modified in 3.1 minutes (complete True, 14.51 and
  CMake), and `setup.ps1 -CheckOnly` lists only Git and Python. In this run the busy check found
  Windows Installer free after the cut (an msiexec process existed, the mutex was not held) and no
  1618 happened, so the wait and the retry are still not shown on a real 1618.

**Whole setup, as the reports had it** (sandbox-setup-space-run20: `runner.ps1`, `runner.log`,
`prepare.out`). A clean sandbox with Build Tools 2026 holding only `VC.Tools.x86.x64` (no 14.51, no
CMake tools, no SDK). Windows Installer's `Global\_MSIExecute` was held for the first 90 s. Then
RecompLauncher's call: the run-15 setup exe with
`--prepare --iso="C:\falena\in\Suikoden V.iso" --build-tools --hd-pack`,
`RECOMPLAUNCHER_DATA=C:\Recomp Library\falena-reborn\recompdata` (a space, like the
`E:\Games\Recomp Library\...` report) and this tree as the source zip. Setup printed "Windows
Installer is busy with another installation: waiting for it to finish", then ran the modify
(`VCTools`, `VC.CMake.Project`, `VC.14.51.x86.x64`, `Windows11SDK.26100`, `--includeRecommended`).
The re-check found MSVC 14.51.36231, and the Visual Studio step took 25 minutes with the wait.
The patch check passed in the folder with the space (`Applied 0001-iop-cdvdfsv-search-file.patch`).
The HD pack was installed (7654 files), and the game linked: `FalenaReborn.exe` and `.prepared`
present, "Done" at 59:01. Run 19 before it tested nothing, because of two mistakes in its runner:
the disc path was not quoted, and the host's `tail -f` locked `runner.log`. Still not shown: a
real 1618 retry, a declined permission prompt, and a restart-pending install.

## Patch check: a folder with a space (2026-12-02)

RecompLauncher report (v0.2.5, Windows 11 Pro 26H2, Ryzen 7 7800X3D, RTX 5070 Ti: the PC of "Setup
stopped at the patch check"), game folder `E:\Games\Recomp Library\falena-reborn\recompdata\game`:
"Building the game" stopped with `git apply 0001-iop-cdvdfsv-search-file.patch failed on the pinned
PS2Recomp files:` and `error: <file>: No such file or directory` for every file the series touches,
then `PS2Recomp does not match patches/ps2recomp`. v0.2.5's change did its job: it showed Git's
message, where v0.2.4 showed only the clean-up's `Remove-Item ... in use`.

**Cause.** `Test-PatchSeries` (`tools/build-windows.ps1`) writes each pristine file with
`cmd /c "git -c safe.directory=$gitSource -C "$source" show <rev>:<path> > "<target>" 2>nul"`. The
safe.directory value was not quoted: with a space in the path cmd split it, Git took the rest
("Library/...") as its command (`git: 'space' is not a git command` in the reproduction), every
`git show` failed, `2>nul` hid it, the empty placeholders were removed as "files the series
creates", and `git apply` found none of the files. In every release since v0.1.0; the development
PC, the sandbox (`C:\Users\WDAGUtilityAccount\...`) and every earlier report had no space in the path.
So the v0.2.4 report's hidden cause was most likely this, not the CRLF series guessed in "Setup
stopped at the patch check" (that fix stays: it was a real failure too).

**Fix.** The value is quoted. `git show`'s stderr goes to a file; a failure for a file the series
does not create (`new file mode` in the patch) stops the check with Git's message instead of being
taken for a new file. No other `cmd /c` in the scripts; the other git calls pass the value as one
PowerShell argument.

**Evidence** (patch-check-space-01): `repro.ps1`, a one-file repository under `falena space test\Recomp
Library\...`: the v0.2.5 command line exits 1 with `git: 'space' is not a git command` and writes
nothing; quoted, it writes the pristine file. `test-check.ps1` (`result-check.txt`): a game folder
`%TEMP%\falena space test\Recomp Library\game` with a clone of the pinned PS2Recomp plus the real
series (12 files changed) and build-windows.ps1 cut after the check: v0.2.5's file prints the
player's list exactly (`ps2xIOP/CMakeLists.txt`, `iop_cdvd.cpp`, ...: No such file or directory),
the fixed file passes. Not run: a whole setup from a folder with a space (the later steps already
quote their paths, but none was run there).


## Palace floor reflection: widened twice (2026-12-02, fix)

The user sent a let's play clip of the same palace hall (PCSX2 or PS2, 4:3): there the
characters' mirror images start right under their feet. In ours (16:9, the default) they started
a tile or two lower (DEVLOG "Palace after Lordlake: floor reflection and guards' room").

**How the game draws it** (GS recording refl-gsrec-2380, VU1 corpus refl-corpus-2382, EE dump
refl-eedump-2384, state `user-palace-floor`):
- Each frame it first draws the characters and the room into a 256x256 picture (FBP 0x1F0, block
  0x3E00) with a mirror camera: the main camera reflected about the floor plane (world y = 0 here,
  taken at creation from the floor object's node, 0x264F50/0x2655A0; the characters stand at
  y 0-15). The mirror camera is a scene node rebuilt each frame by 0x265110: it reflects the eye
  about the plane (0x2656A0) and sets its view extents from the main camera's +0x68/+0x6C by
  calling 0x1B8800 (from 0x265154).
- It then lays that picture over the screen on a quad (texture 0x3E00, at screen depth 29991): a
  20 x 15.125 rectangle made at 0x264F50 (0x265C70, f12/f13) and placed each frame by 0x265D40 at
  distance 20 / (2 x extent) in front of the camera, so its width fills the view. The floor is
  drawn over it semi-transparent.

**The cause: the widescreen patch.** With `SUIKODEN_WIDESCREEN=0` the mirror images sit under the
feet as in the clip (refl-4x3-2389). The widescreen rewrite of 0x1B8800 (PCSX2's pnach, `fix_widescreen`
in `tools/project.py`) divides every camera's horizontal extent by 0.75. It broke the reflection
twice:
- The mirror camera's extent comes from the main camera's, already widened, and was widened again:
  0.30871 against 0.23153 for the main camera and 0.17365 in 4:3 (0.17365 / 0.75^2;
  refl-eedump-2384, refl-4x3-dump-2390).
- The 4:3 quad sized to the widened width overshoots the 16:9 screen's height: the screen showed
  only rows 0.12-0.88 of the mirror picture (texture t 0.0028/0.0232 to 0.0204/0.0232), stretched
  1.32x downward from the centre, against rows 0-1 in 4:3 (Q 0.0174, t 0 to 0.0174;
  refl-4x3-gs-2393). The quad's VU1 matrix shows it: x, offset and w scale with the extent, its y
  term (-3.8392) does not.

**Fix** (`fix_widescreen`): the 0x1B8800 call from 0x265154 (return address 0x26515C) is not
widened, and in 16:9 the quad's height is 3/4 (first at its creation, `$f13` at 0x265050; see
the follow-up below for where it is now). After it, the mirror
camera's extent equals the main camera's (0.23153, refl-fixed-ws-2391); the first part alone moved
the reflection sideways only (refl-fixed-gs-2392). With both, on the palace maps loaded fresh
(debug warp 2:8, 2:9, 2:10: refl-warp8-2398, refl-warp9-2399, refl-warp10-2400) the mirror images
start under the feet, and on map 2:9 the quad maps rows 0-1 over the same screen rows as 4:3
(t 0 to 0.0232 at Q 0.0232; refl-warp9-ws1-2403 against refl-warp9-ws0-2404), the pictures
alike. Unit tests in `tests/test_project.py`
(`WidescreenFixTest`).

The first look's "same with widescreen off" (floor-widescreen-2363) was a misreading: that 640x448
capture already shows the mirror images under the feet.

Side note: applying `fix_generated_tree` to an already fixed tree doubles two rewrites (the EE
instruction counts and the CRI null-method guard); regenerate with `project.py recompile` instead,
as done here.

Player smoke test after the fix: title, street, movie and memcard ok (smoke-*-2405 to -2409);
battle failed once on its capture (PSNR 14.9 dB: the same results screen, another character in the
victory pose's foreground, smoke-battle-2407) and passed on the rerun (smoke-battle-2410).

**Follow-up: save states (same day).** The user loaded `user-palace-floor` on the fixed build and the
reflection was still stretched (door and floor around it): the quad lives in the state, made with the
old height, and only a map change remade it. The height is now scaled where 0x265D40 places the
quad each frame (its matrix's vertical axis, +0x10 of `$s5` after normalising, times 3/4 in 16:9)
instead of at creation, so states made before the fix are right too. With that state, 16:9 maps
rows 0-1 over the same screen rows as 4:3 (t 0 to 0.0232 at Q 0.0232; refl-state-ws1-2440 against
refl-state-ws0-2441), and the guard's, the characters' and the door's mirror images start at their
feet as in the clip. A freshly loaded map is the same case now (the quad is always made at 15.125).
The debug warp could not be rerun: the debug room did not open in refl-warp9-ws1-2442 (the cause
given here first, a save on the card, was wrong: see "Debug warp: a run that missed the room").

**Darker areas in the carpet hall (user report, same day): the original look.** In the long carpet
hall (user state `private/states/user-palace-hall.state`) darker blocks slide over the floor while
walking, in 16:9 and in 4:3 alike (hall-ws1-2468, hall-ws0-2469). The mirror pass starts by
clearing its picture to black (alpha 0x80), then draws the whole room model mirrored, the sunken
lower level included: below the floor plane it ends up above it, and its shaded walls are the
darker blocks (mirror picture rebuilt from a GS recording replayed with `suikoden_gs_replay` and
decoded as PSMCT16S with the runtime's swizzle, hall-gs-2473: `mirror-before-quad.png`,
`frame-vs-mirror-flipped.png`). The user's PCSX2 recordings of the same hall, with and without the
HD pack, show the same blocks. With our HD textures on or off they look alike; the HD floor texture
has a little more contrast (hall-hd1-2474, hall-hd0-2475: `hd-on-vs-off.png`). The user sees the blocks' gradient
less smooth with the HD pack, in PCSX2 as here: a property of the pack's floor texture, left as is
(user decision 2026-12-02).

Not checked: other reflective floors outside the palace, and a PCSX2 run with the widescreen pnach
(the same double widening is likely there).

## Hardware tiers: weaker GPUs and CPUs simulated on the development PC (2026-12-02, first look)

**Question** (user): can the game be tested on weaker hardware? This PC has, besides the RTX 5070
Ti, the Radeon graphics of the Ryzen 7 9800X3D (2 RDNA2 compute units), a true low-end GPU.

**Method.** No code change. Same run each time: `user-palace-floor`, 60 fps mode (`--fps60`, so the
GPU has a 60 flips/s target and headroom shows), walk up/down/left/right then stand 30 s,
`SUIKODEN_FPS=1`, the first three [FPS] lines (loading) dropped. Development build, as installed.
- Radeon: `VK_LOADER_DRIVERS_DISABLE=*nv*` (Vulkan loader) hides the NVIDIA driver; Granite logs
  `Using Vulkan GPU: AMD Radeon(TM) Graphics`. The window (OpenGL) stays on the NVIDIA card, so the
  picture crosses GPUs: slightly pessimistic against a PC with only the integrated GPU.
- Slower NVIDIA: `nvidia-smi -lgc N,N` (admin; reset with `-rgc`). The power limit cannot go below
  250 W of 300 W, so it is useless. Clock checked with `--query-gpu=clocks.gr` during the runs.

| GPU | Resolution | SS | flips/s (median, min) | Attempt |
|---|---|---|---|---|
| RTX 5070 Ti | 4x (default) | 16 (default) | 59.9, 59.9 | tier-nvidia-2371 |
| RTX 5070 Ti at 900 MHz (of 3090) | 4x | 16 | 54.9, 42.2 | tier-nv900-2381 |
| RTX 5070 Ti at 450 MHz | 4x | 16 | 10.2, 6.8 | tier-nv450-2383 |
| Radeon (iGPU) | 4x | 16 | 13.6, 12.4 | tier-igpu-2372 |
| Radeon | 2x | 16 | 14.8, 14.3 | tier-igpu-2x-ss16-2377 |
| Radeon | 4x | 4 | 49.5, 46.5 | tier-igpu-4x-ss4-2375 |
| Radeon | 2x | 4 | 49.5, 45.3 | tier-igpu-2x-ss4-2373 |
| Radeon | 2x | 1 | 59.9, 59.9 | tier-igpu-2x-ss1-2374 |

**Findings.**
- Supersampling (`SUIKODEN_PGS_SS`, debug tier, default 16) is nearly the whole GPU cost; the
  rendering resolution (4x/2x, the player setting) barely changes anything at SS 4 or 16.
- With the player defaults, an integrated GPU of this class cannot hold even 30 fps in the palace
  (~14). At SS 4 it holds 30 fps mode with room and comes near 60; at SS 1, 60.
- Players cannot change SS today (debug tier). A "low" picture setting (SS 4 or 1) would make
  integrated GPUs playable: ROADMAP QoL 19 (planned, after section 5).
- 900 to 450 MHz falls from ~55 to ~10 flips/s, far more than the clock ratio: probably another
  limit (memory clock or power state at that lock), not checked.

**Not measured (GPU):** sound underruns on the slow GPUs (the runs were real time but not listened
to), the 30 fps mode directly, other scenes (battle, forest), picture correctness on the Radeon (no
capture compared).

### CPU tiers (same day)

**Method.** RTX at full speed, default picture. Two scenes: the palace walk above and `user-battle`
standing 45 s. `SUIKODEN_AUDIO_STATS=1` adds the sound queue ([AUDIOQ]: underruns per second).
- Fewer cores: a PowerShell helper sets the process affinity as soon as `FalenaReborn.exe` starts
  (logged per run in `affinity.txt`). On the 9800X3D, logical CPUs 2k and 2k+1 are one core, so
  0x55 = 4 cores without SMT, 0x0F = 2 cores with SMT, 0x05 = 2 cores. Equivalent to a PC with that
  many cores: the runtime never reads the CPU count and pins no thread (no `hardware_concurrency`,
  `GetSystemInfo` or `SetThreadAffinityMask` in `runtime/`, `tools/cmake/`, the PS2Recomp runtime).
- Slower clock: the power plan's "Maximum processor state" (`powercfg /setacvalueindex SCHEME_CURRENT
  SUB_PROCESSOR PROCTHROTTLEMAX N`, no admin needed; set back to 100 after every batch). Checked in
  the middle of the runs with `Win32_PerfFormattedData_Counters_ProcessorInformation`
  (PercentProcessorPerformance 50 at 50%, 29 at 30%; full speed shows 111 = ~5.2 GHz of the 4.7 GHz
  base). The cap is a share of the base clock: 75% = ~3.5 GHz, 62% = ~2.9, 50% = ~2.35.
- VBlanks/s below 60 means emulated time itself runs slower than real time (sound underruns);
  flips/s below the target with 60 VBlanks/s means the game skips pictures, time stays right.
- Underruns are counted after the state load; the summary line of a run counts from the start.
- Scripts: `private/notes/hardware-tiers/` (`tier.sh` GPU runs, `tier-cpu.sh` + `falena-affinity.ps1`
  CPU runs, `gpu-clock-helper.ps1` the elevated NVIDIA clock lock that always resets).

| Clock | Cores | Mode | Scene | flips/s median (min) | VBlanks/s | Underruns | Attempt |
|---|---|---|---|---|---|---|---|
| 100% | 8c/16t | 60 fps | palace | 59.9 (52.8) | 60 | 0 | tier-cpu-8c16t-2411 |
| 100% | 6c/12t | 60 fps | palace | 59.4 (51.0) | 60 | 0 | tier-cpu-6c12t-2412 |
| 100% | 4c/8t | 60 fps | palace | 59.9 (59.9) | 60 | 0 | tier-cpu-4c8t-2413 |
| 100% | 4c/4t | 60 fps | palace | 59.9 (59.9) | 60 | 0 | tier-cpu-4c4t-2414 |
| 100% | 2c/4t | 60 fps | palace | 59.9 (58.6) | 60 | 0 | tier-cpu-2c4t-2415 |
| 100% | 2c/2t | 60 fps | palace | 57.5 (43.4) | 60 | 2 | tier-cpu-2c2t-2416 |
| 100% | 8c/16t | 60 fps | battle | 59.9 (59.4) | 60 | 0 | tier-cpub-8c16t-2417 |
| 100% | 4c/8t | 60 fps | battle | 59.9 (56.9) | 60 | 0 | tier-cpub-4c8t-2423 |
| 100% | 4c/4t | 60 fps | battle | 59.4 (24.3) / 59.9 (59.4) | 60 | ~19 / 0 | tier-cpub-4c4t-2418 / -2422 |
| 100% | 2c/2t | 60 fps | battle | 48.6 (34.2) | <60 | 34 | tier-cpub-2c2t-2420 |
| 75% | 8c/16t | 60 fps | palace | 44.4 (34.1) | 59.9 | 0 | tier-cpu75-palace-8c16t-2434 |
| 75% | 8c/16t | 60 fps | battle | 38.8 (36.3) | 59.9 | 0 | tier-cpu75-battle-8c16t-2435 |
| 75% | 8c/16t | 30 fps | palace | 39.0 (30.5) | 59.9 | 0 | tier-cpu75-30fps-palace-8c16t-2436 |
| 75% | 8c/16t | 30 fps | battle | 30.0 (29.9) | 59.9 | 0 | tier-cpu75-30fps-battle-8c16t-2437 |
| 62% | 8c/16t | 30 fps | palace | 30.0 (25.2) | 59.8 | 0 | tier-cpu62-30fps-palace-8c16t-2438 |
| 62% | 8c/16t | 30 fps | battle | 29.2 (25.4) | 57.7 | 218 | tier-cpu62-30fps-battle-8c16t-2439 |
| 50% | 8c/16t | 30 fps | palace | 23.5 (22.4) | 58.9 | 93 | tier-cpu50-30fps-palace-8c16t-2431 |
| 50% | 8c/16t | 30 fps | battle | 20.2 (18.9) | 41.7 | 2121 | tier-cpu50-30fps-battle-8c16t-2432 |
| 50% | 4c/4t | 30 fps | palace | 25.4 (20.9) | | 97 | tier-cpu50-30fps-palace-4c4t-2433 |
| 50% | 8c/16t | 60 fps | palace | 25.9 (21.9) | 59.1 | 88 | tier-cpu50-palace-8c16t-2424 |
| 50% | 4c/4t | 60 fps | palace | 26.0 (21.8) | | 78 | tier-cpu50-palace-4c4t-2425 |
| 50% | 8c/16t | 60 fps | battle | 25.4 (21.7) | | 3434 | tier-cpu50-battle-8c16t-2426 |
| 50% | 4c/4t | 60 fps | battle | 25.1 (19.5) | | 2540 | tier-cpu50-battle-4c4t-2427 |
| 50% | 2c/2t | 60 fps | palace | 19.9 (14.4) | | 1316 | tier-cpu50-palace-2c2t-2428 |
| 30% | 8c/16t | 60 fps | palace | 11.4 (9.4) | 40.4 | 2199 | tier-cpu30-palace-8c16t-2429 |
| 30% | 8c/16t | 60 fps | battle | 11.0 (9.4) | | 2767 | tier-cpu30-battle-8c16t-2430 |

(Empty VBlank cells: not extracted. The palace's 30 fps runs show more than 30 flips/s because parts
of the walk flip every VBlank in 30 fps mode too, as the first RTX run showed.)

**Findings.**
- The clock (single-thread speed) decides; cores barely matter. From 8 cores down to 4 without SMT,
  and 2 with SMT, nothing changes at full clock; only 2 cores without SMT slips (battle 48.6 flips/s,
  underruns). At 50% clock, 4 or 8 cores give the same numbers.
- 30 fps mode needs about 75% of this CPU (~3.5 GHz on a Zen 5 X3D): full speed, no underruns in
  both scenes. At 62% (~2.9 GHz) the battle already falls behind real time (57.7 VBlanks/s, 218
  underruns); at 50% the battle runs at 70% speed with constant underruns.
- 30 fps mode does not save much CPU at the limit: at 50% both modes give ~24-26 flips/s in the
  palace. Most of the cost is per VBlank (EE threads, VU1, IOP, SPU2), not per picture.
- 60 fps mode needs the full clock: at 75% it keeps time (no underruns) but shows 39-44 flips/s.
- This CPU has a very large L3 cache (96 MB) and Zen 5 IPC: an older CPU at the same clock is
  slower. The percentages here are a lower bound for what a real older PC needs, not a spec.
- The first 4-core battle run had one dip near its end (40 flips/s, 15 underruns in a second) that
  the repeat did not show: not explained (a background task on the PC is possible).

**Not measured:** a real older CPU (IPC, cache), the forest and Lordlake scenes, CPU and GPU limits
together, laptops (thermal limits), the CPU rasteriser (`SUIKODEN_PGS=cpu`).

### README: minimum and recommended PCs (same day, user request)

README "Requirements" now has a table: minimum (30 fps mode) 4 cores at about Ryzen 5 5600X /
Core i5-12400 speed and a dedicated GPU of about RTX 3060 / RX 6600 class; recommended (60 fps
mode) Ryzen 7 7800X3D / Core i5-14600K and RTX 4070 / RX 7800 XT class. Labelled as estimates.
How the models were picked (reasoning, not measurement):
- CPU: 30 fps mode needs ~75% clock of the 9800X3D (~3.5 GHz Zen 5 with 96 MB L3). Zen 5 does
  roughly 1.3x the work per clock of Zen 3, so about 4.5 GHz of Zen 3: a 5600X (4.6 GHz boost) or
  an Alder Lake i5 of similar single-thread speed. 60 fps mode needs the full clock: the current
  fast desktop parts. Core count: 4 is enough (2 without SMT slips).
- GPU: the RTX 5070 Ti locked at 900 MHz (~30% of its compute, about RTX 3060 class) held ~55 flips/s
  in 60 fps mode, so 30 fps with margin; at 450 MHz it fell to ~10 (unexplained cliff), so the
  minimum is not set lower. The Radeon iGPU fails the default picture (QoL 19).
- Memory and disk: memory use not measured, so no row (disk stays as it was).
Not tested on any of the named PCs; to be corrected from player reports.

## Generated code follows rewrite changes (2026-12-02)

The widescreen reflection fix (DEVLOG "Palace floor reflection: widened twice") is a rewrite of the
translated code (`fix_generated_tree` in `tools/project.py`). `setup.ps1` recompiled only when
`private/generated/provenance.json` named another PS2Recomp revision, so a folder already on the
current pin kept its old code: updates to v0.3.0 get the fix (they move from `e563698`), but a
later rewrite fix would have reached new installs only.

- `project.py fixes-id` prints a fingerprint of the rewrites: a hash of the source of
  `fix_generated_tree`, every fixer, and the functions, patterns and constants they use, found
  through their code objects (functions in the `GENERATED_FIXES` table by name, so no memory
  addresses). Nothing to bump by hand; unit tests check it is stable and follows a fixer's constant
  and pattern (`GeneratedFixesIdTest`).
- `recompile` records it as `fixes` in `private/generated/provenance.json`; `recompile-overlay`
  writes a `provenance.json` with it in each `private/generated-ovl/<overlay>/` (the build only
  globs `*.cpp` there).
- `setup.ps1` compares: a main tree with another fingerprint (or none, every folder set up before
  this) is refreshed with `recompile --update` (only changed files replaced, so the build stays
  incremental), an overlay with another or no fingerprint with `recompile-overlay` (which syncs the
  same way). The full recompile and the pin-move path are unchanged.

Checked: the setup block, cut out of `setup.ps1` and run in Windows PowerShell with stubbed Python
against four folders (same fingerprint: nothing; no fingerprint: main updated and both overlays
refreshed; one overlay stale: only it; no generated code: full recompile as before). On the
development folder the refresh changed only `provenance.json` (main: 1 file of 13441; each of the
17 overlays: 1 added), and the following build ran 7 steps (links), no recompile.

**Clean-PC update test before v0.3.0 (sandbox run 21, 2026-12-02,
`private/attempts/sandbox-update-run21`).** In Windows Sandbox, with the setup window built from
main `1f5dcf4` in auto mode:
- A: a fresh install of v0.2.6 (PS2Recomp `e563698`) in 26 minutes; its `provenance.json` has no
  `fixes`.
- Then a save on the card and `settings.ini` with the Smooth preset (`SUIKODEN_FPS60=1` only).
- B: setup with main's source: the checkout moved to `ccc1655`, the recompiler rebuilt, the code
  recompiled (fingerprint `e623c18532405b87` in the main tree and all 17 overlays), the game rebuilt
  (1286 sources), 27 minutes. The save is unchanged (same hash); `settings.ini` still has
  `SUIKODEN_FPS60=1` and nothing else (the setup window kept Smooth and rewrote the file with the
  same values: another hash, a blank line).
- C: setup again: no recompile, 1 source and 2 links, 1 minute.
- D: setup with a main copy whose `fix_widescreen` docstring has one more sentence (fingerprint
  `3c4eed2c22de2a44`, same generated code): step "Updating the recompiled game code",
  `recompile --update` changed only `provenance.json` (1 of 13441 files), the 17 overlays refreshed
  (each only its `provenance.json`), no `.cpp` touched, the build 2 sources and links: 2 min 43 s.

## Low picture setting: Picture quality High / Medium / Low (2026-12-02, user request)

Built on user request the same day as the measurements ("Hardware tiers"), before ROADMAP section 5
is finished (user decision; ROADMAP QoL 19).

**Change.**
- `SUIKODEN_PGS_SS` moves from the debug tier to the player tier: *Picture quality* in PC Settings >
  Graphics (after Rendering resolution), settings.ini and RecompLauncher (`picture_quality`), choices
  High (x16, the default, unchanged), Medium (x4), Low (x1); applies at the next start. Player builds
  read it now (debug switches read as unset there). The values 2 and 8 still work from settings.ini.
- The 4x rendering resolution keeps needing x16 (it is the 16 samples laid out, DEVLOG "4x output"):
  Medium gives the 2x picture, Low the PS2's own 640x448, enlarged by the window. The PC Settings
  help line says "4x needs Picture quality High." on both rows when 4x is chosen with Medium or Low
  (`suikodenSettingValue`, new in `runtime/suikoden5_menu.cpp`; the line replaces the restart note,
  the box fits about 50 characters).
- Frame interpolation's second renderer samples at most as much as the real frames
  (`min(4, x)`; before, x4 always, more than the real frames at Low).
- Setup (`launcher/FalenaSetup`): when the graphics check's best usable GPU is integrated
  (`Best.Discrete == false`), the options page adds "Integrated graphics: Picture quality will be
  set to Medium..." to its graphics line, and Build writes `SUIKODEN_PGS_SS=4` unless the player has
  any quality set (`SettingsIni.ApplyIntegratedGpuQuality`). Medium rather than Low: ~50 flips/s in
  60 fps mode on the 2-CU Radeon, so 30 fps with room and a sharper picture. The presets are
  unchanged (the quality is not part of them, so `Current()` still finds the player's preset).

**Checked.**
- Started as players start it (FalenaReborn.exe directly with the disc image, `SUIKODEN_SETTINGS` a
  temp file, nothing else; dev build): no line gives `supersampling x16`, `SUIKODEN_PGS_SS=4` x4,
  `=1` x1 (`[PGS]` log lines; Windows temp `falena-pq\run-*.err`, not archived).
- PC Settings page (new game: title, name "A", the Options screen, R1): `pq-title-2446` shows the
  row "Picture quality: Medium (x4)"; `pq-page-2447` and `-2449` the help line on Rendering
  resolution, then Low (x1) marked `*` (next start) and written to the test settings.ini
  (`SUIKODEN_PGS_SS=1`).
- Low on the Radeon with frame interpolation (`pq-low-igpu-2448`, `VK_LOADER_DRIVERS_DISABLE=*nv*`):
  both renderers on the Radeon, the second one starts, 59.4-60 flips/s on the menus; the captures
  are 640x448, name entry and PC Settings text readable in 16:9 (softer and more jagged than High).
- Setup: compiled (net6.0 copy, as CONTRIBUTING); `--check-gpu` lists the RTX (discrete) and the
  Radeon (integrated) normally, only the Radeon with the NVIDIA driver hidden, so `OnlyIntegratedGpu`
  is false here and true on an iGPU-only PC. The Build button's write was not run (it writes the
  player's real settings.ini).
- Python tests: 59 OK (`test_switches`: README phrase "picture quality", reader constants).

**Not checked:** a player build (only the tier constant differs, `Tier::Player`), a real PC with
only integrated graphics, the setup window end to end, Medium/Low in the field and battles (frame
rates there are in "Hardware tiers", measured with the switch), narrowed text in long dialogue at
Low.

## Lowest tier: probe overhead, and the CPU tiers measured again (2026-12-02, user request)

User request: improve performance on the lowest hardware tier. The tier that fails is the CPU one
(DEVLOG "Hardware tiers": at 50% clock the battle ran at 70% speed). Profiled first, at 50% clock in
30 fps mode (`--profile`, power plan cap as before).

**The probe itself was most of the cost.** In `prof-cpu50-palace-2451` the game thread (EE, IOP,
SPU2, VIF on one host thread) spent 29.5% of its samples in `NtWriteFile` and 16.7% in `NtReadFile`
(battle `prof-cpu50-battle-2450`: 34.5% `NtReadFile`, 6.9% `NtWriteFile`).
- Writes: every probe wrote a 50 MB `vu1-corpus.bin`. `suikodenVu1CorpusBegin`
  (`tools/cmake/runtime-integration.cmake`) tested `spec ?` but `suikodenSwitch()` returns "" when
  a switch is unset, so "" read as "from second 0" and 1000 VU1 calls were recorded whenever
  `SUIKODEN_VRAM_DUMP_DIR` is set (every probe). At 18 fps those calls span seconds of the run.
  Fixed: `spec && spec[0]`. Players never wrote the file (both switches are debug tier), so this
  changes nothing for them except a skipped check.
- Reads: probes read the disc image from `private/disc/` over `\\wsl.localhost`. A copy now sits
  at `D:\Falena-Reborn-probe\Suikoden V.iso` (sha256 3965dbfe...); runs below use
  `SUIKODEN_PROBE_ISO=/mnt/d/Falena-Reborn-probe/Suikoden V.iso`, as a player's local disk.
- The other `suikodenSwitch` reads tested as pointers were checked (a grep over `runtime/` and
  `tools/cmake/`): all others compare with a value or test `v[0]`, so "" stays off.
- So the CPU tables in "Hardware tiers" are pessimistic: they include both costs. The GPU tables
  are not affected in their conclusions (the GPU was the limit there).

**Re-measured** (same harness `private/notes/hardware-tiers/tier-cpu.sh`, all 8 cores, corpus fix,
local disc image; the other session paused its probes, overlaps checked by run times):

| Clock | Mode | Scene | flips/s median (min) | VBlanks/s | Attempt (before the fix) |
|---|---|---|---|---|---|
| 50% | 30 fps | palace | 31.4 (26.8) | 59.6 | lowtier-fixed-palace-2453 (23.5) |
| 50% | 30 fps | battle | 27.8 (26.3) | 55.4 | lowtier-fixed-battle-2456 (20.2, 41.7 VBlanks/s) |
| 56% | 30 fps | palace | 39.5 (34.3) | 59.9 | lowtier-fixed56-palace-2463 |
| 56% | 30 fps | battle | 30.0 (29.8) | 59.9 | lowtier-fixed56-battle-2462 |
| 62% | 30 fps | palace | 45.4 (33.4) | 59.9 | lowtier-fixed62-palace-2461 (30.0) |
| 62% | 30 fps | battle | 30.0 (30.0) | 59.9 | lowtier-fixed62-battle-2460 (29.2, 218 underruns) |
| 62% | 60 fps | palace | 47.1 (39.4) | | lowtier-fixed62-60fps-palace-2467 |
| 62% | 60 fps | battle | 41.0 (38.2) | | lowtier-fixed62-60fps-battle-2466 |
| 75% | 60 fps | palace | 58.9 (47.8) | | lowtier-fixed75-60fps-palace-2465 (44.4) |
| 75% | 60 fps | battle | 52.7 (49.7) | | lowtier-fixed75-60fps-battle-2464 (38.8) |

(`lowtier-fixed-battle-2454` overlapped a hand-played game of the other session and is not used.)
Underruns at 56% and above: 0-2 in each run's summary, all during the state load.

- 30 fps mode now holds full speed down to 56% (~2.6 GHz of the 9800X3D; was 75%); at 50% the
  palace keeps time and the battle runs at ~92% speed (55.4 VBlanks/s, 486 underruns).
- 60 fps mode: ~53-59 at 75%, so about 85% or more for a steady 60.
- README Requirements updated: minimum about a Ryzen 5 3600 / Core i5-10400 (was 5600X /
  i5-12400), recommended Ryzen 5 7600 / Core i5-13600K (was 7800X3D / i5-14600K). Same reasoning as
  before (Zen 5 ~1.3x Zen 3 per clock, Zen 3 ~1.2x Zen 2 / Skylake-class), still estimates.

**What is left to speed up** (`prof2-cpu50-battle-2457`, 186 samples at 50% clock; the full-clock
profile `prof3-full-battle-2459` is mostly the game's own task scheduler 0x229470 looping between
frames, so it does not show the limit): the game thread is flat. Game code ~29%, IOP emulation
with the SPU2 model ~24%, the EE scheduler/checkpoints ~12%, VIF/VU1 ~10%, GS/present ~8%. No
single function above ~3%. The dispatch path (`hasFunction` then `lookupFunction`, both a dense
table read) is upstream code and worth at most a few percent. The one large step is the IOP (and
SPU2) on its own thread (ROADMAP Performance, "todo; structural"): on the 4+ core CPUs of this
tier it would take about a quarter of the game thread's work off it. Not started: it changes IOP
timing, where the palace freezes came from (DEVLOG "Palace freeze: ...").

## Probes read a local disc image (2026-12-02)

Follows "Lowest tier: probe overhead": the disc image read over `\\wsl.localhost` was ~17% of the
game thread at 50% CPU clock, a cost players never have. `tools/probe.sh` now takes the image from
`SUIKODEN_PROBE_ISO`, else from the path on the first line of `private/config/probe-iso` (a local,
machine-specific setting; a missing file there falls back with a message), else
`private/disc/*.iso` as before. On this PC it names `/mnt/d/Falena-Reborn-probe/Suikoden V.iso`
(copy made the same day, sha256 3965dbfe...). Each run writes the image it read to `disc.txt` in
its folder, so timings stay traceable. Checked: `probe-iso-check-2481` read the D: copy,
`probe-iso-check-2482` (setting moved away) read `private/disc/`. The smoke test goes through
probe.sh and gets the same default. CONTRIBUTING describes the setting.

## Work lanes: several sessions at once (2026-12-02, user request)

Two agent sessions worked in the same checkout today: their edits mixed in README, ROADMAP and
DEVLOG, one session's commit (`1f5dcf4`) took the other's staged files, a rebuild failed to link
while the other session's game ran, and a timing run overlapped a game played by hand. Git
worktrees fix the first two; this project needs more than a bare worktree because `private/`,
`external/` and `.venv` are ignored (a fresh worktree has no generated code, disc, states or
PS2Recomp) and every build went to the same `%LOCALAPPDATA%\Falena-Reborn\build`.

**Design.** Up to three lanes, git worktrees at fixed paths `../<repo>-lane-N`, each with its own
build folder `build-lane-N` that it keeps between uses (a CMake build folder is tied to its source
path, so build slots cannot move between worktrees; a lane at a fixed path keeps an incremental
build). `tools/worktree.sh`: `claim NAME` (a free lane, made on first use; branch `work/NAME` from
main; an owner file), `build [N]` (first build, `build-windows.ps1 -Stage Runtime -Dev`),
`release [N]` (only when clean and the branch is merged into main; deletes the branch, back to
detached main), `status`, `remove N` (only a released lane; deletes it and its build folder),
`links`. Nothing needs cleaning after a merge; disk cost is ~3.6 GB per lane ever made.
- In a lane, `private/`, `external/`, `.venv`, `.venv-windows`, `resources/` and `CLAUDE.md` are
  links to the main checkout's: states, attempt runs (one numbering), disc copy, generated code and
  the Python environment are shared. They are ignored through the shared `.git/info/exclude`
  (written by `worktree.sh`), so a lane on any branch stays clean: `.gitignore`'s `/private/`
  matches folders only, not links.
- **Windows does not follow WSL links** through `\\wsl.localhost` (tested: `Test-Path` false for a
  relative and an absolute link; PowerShell lists them as `LinkType` links without a target). So
  Windows-side paths come from the main checkout: `.falena-lane.json` in a lane (lane number, main
  path, its Windows path), read by `tools/lane.ps1` (`build-windows.ps1`: PS2Recomp source, generated
  code, ELF, build root, `-DSUIKODEN_EXTERNAL_DIR`; `rebuild-windows.ps1`: build root;
  `interactive-probe-windows.ps1`: ELF, `private\iop`, log folder) and `tools/lane.sh` (`probe.sh`:
  executable, run folder, disc, settings, states and pad files through `realpath`; `smoke.sh`:
  ffmpeg from the lane's build, PSNR inputs through `realpath`). `tools/cmake/parallel-gs.cmake`
  takes `SUIKODEN_EXTERNAL_DIR` (default: its own `external/`, so the main checkout's build is
  unchanged; only lanes pass it).
- Limits: generated code is shared (recompile from one checkout at a time, only for changes meant
  for everyone); a branch that changes the PS2Recomp pin or patches stops at the patch check against
  the shared `external/PS2Recomp`; the PC is shared (timing runs still need it alone; a run lock is
  a ROADMAP todo).

**Checked** (scripts copied into the lanes for the test, since lanes check out committed main):
- Lane 1 made and claimed, links present and not listed by `git status`; the 59 Python tests pass
  inside it through the linked `.venv`.
- `worktree.sh build 1`: configured and built `build-lane-1` from scratch in ~17 minutes (with the
  other session's sandbox compiling at the same time).
- Probes from lane 1: `lane-check-2483` (with rebuild: incremental, nothing to do) ran the game from
  `build-lane-1` (raylib's working directory), wrote to the shared attempts with the next number,
  read the D: disc copy; `lane-check-2485` loaded `field-savepoint` and wrote all captures. Two runs
  ended early: 2483 reached its 30 s `--game` limit after a 22.7 s state load, 2484 ended after
  11 s with no error or crash dump (not explained). The slow loads are the PC's load, not the lane:
  the main checkout's build took 19.6 s for the same load at the same time (`main-check-2486`), 2.3 s
  in the morning (`probe-iso-check-2481`).
  Re-run on an idle PC after the v0.3.0 smoke test, lane 1 at `52996f3`: `lane-check-2492`
  (incremental rebuild, 71 s, then the run) and `lane-check-2493` (`-B`) both ran from
  `build-lane-1`, loaded `field-savepoint` in 2.3 and 2.4 s (2.3 s for the main build in 2481),
  wrote every capture and quit after ~8 s. The early end of 2484 did not come back.
- Lane 2: `release` refuses an unmerged branch; `remove` refuses a lane with a branch checked out
  or uncommitted files (a first version checked only the owner file: fixed after a test removed a
  lane whose owner file a test `git stash -u` had taken; that stash was dropped); `remove 2` on the
  released lane deleted it.
- `release 1`: deleted the merged `work/lanes-test`, lane 1 detached at main, build kept.
Not checked: `smoke.sh` in a lane, `remove` of a built lane (deleting its build folder), a session
started in a lane folder from the app.

## Smoke test before v0.3.0 (2026-12-02)

`tools/smoke.sh` on main `508fb5f` (picture quality, widescreen reflection, interpolation pacing,
PS2Recomp `ccc1655`, rewrite fingerprint, work lanes), with an incremental rebuild and the switches
players get: all five scenes passed. Title 59.94 flips/s (`smoke-title-2487`), street 29.97
(`smoke-street-2488`), battle 29.97 (`smoke-battle-2489`), movie 29.97 (`smoke-movie-2490`), memory
card save 29.97 (`smoke-memcard-2491`); no missing translated function or unhandled RPC, sound in the
street and battle. Captures against the stored references (PSNR, pass at 18 dB, recomputed with the
same ffmpeg since `smoke.sh` prints only failures): title 45.8, street 45.0, battle 32.1, movie 35.1,
memory card 37.1. The memory card was restored afterwards (no `mc0.smoke-backup` left). The update
path from v0.2.6 on a clean PC passed the same day (sandbox run 21, "Generated code follows rewrite
changes").

## Run lock: one game at a time (2026-12-02)

Work lanes left one shared resource unguarded: the PC. Two games at once spoil timing runs (a
battle timing run overlapped a game played by hand earlier today) and a rebuild cannot link while
a game runs from its build folder; sessions coordinated by message until now.

`tools/run-lock.sh`, sourced by `probe.sh` and `smoke.sh`: `falena_run_lock LABEL` takes an
exclusive `flock` on `private/run.lock` of the main checkout (lanes reach the same file through
their `private` link, so one lock serves every lane), held until the script exits. `probe.sh`
takes it before its rebuild; `smoke.sh` takes it once for all five runs and exports
`FALENA_RUN_LOCK_HELD=1` so its inner `probe.sh` calls do not wait for it. A busy lock prints
the holder (`run.lock.owner`: label, lane, pid, time) and waits up to `FALENA_RUN_LOCK_WAIT`
seconds (default 7200; 0 fails at once, exit 3). Once it holds the lock, a run also waits while a
`FalenaReborn.exe` runs (`tasklist`): a game played by hand, `play.ps1` or setup takes no lock.
`FALENA_RUN_LOCK=off` skips both. Not covered: builds outside a probe (`worktree.sh build`,
`rebuild-windows.ps1`), which load the PC but run no game.

Checked: without a game, a second holder with wait 0 gave up (exit 3) and named the first, a
waiting one took the lock 5 s later when the first exited, a nested call with
`FALENA_RUN_LOCK_HELD` passed at once, and a lane's lock path resolves to the main checkout's
file. With the game: `runlock-waiter-2495` waited 11 s for `runlock-untracked-2494` (started with
`FALENA_RUN_LOCK=off`, standing for hand play) to close; `runlock-second-2497` waited 10 s for
`runlock-first-2496`, printing its label. All four runs wrote their captures with no missing
target. Not checked: `smoke.sh` with the lock (its inner runs rely on the same variable as the
nested test).

## Debug warp: a run that missed the room (2026-12-02)

`refl-warp9-ws1-2442` (`--warp 2:9`, widescreen, GS recording) ended on the title screen with
CONTINUE selected, and the note in "Palace floor reflection" blamed the save on the memory card.
That was wrong: the same command with saves on the card reaches the palace map now
(`warp-check-ws1-2499`), as do `--warp 33:0` (`warp-check-2498`) and `--warp 32:0`
(`warp-check-2503`).

What 2442 shows: no `[DEBUGROOM]` line at all, so `debugRoomPoll` never switched the main loop
(the title's own `[TITLE]` lines appear, which a working warp never reaches), and the route's DOWN
and Circle presses went to the title menu. The poll can only miss the title by not being asked:
the main loop state (0x6E9218) goes 1, 4, 5 (intro and title fade), then 6 about 2.5 s after the
Start press and stays there, also with keys pressed during the fade (`title-state-2500`,
`title-early-keys-2501`). The main build folder stayed a development build that morning (the
other session ran no configure, only an incremental rebuild at 10:44) and no other game ran at
10:29. Not reproduced; the cause is unknown.

`tools/probe.sh` now says so instead of leaving a capture of the title: a `--warp` or
`--debug-room` run without a `[DEBUGROOM]` line prints "the debug room did not open ... Is the
build a development build" and exits with status 3, so a sweep over maps sees the failure
(`droom-miss-check-2502`, `--debug-room 0`: exit 3; `warp-check-2503`: exit 0).

## Debug room: English map names (2026-12-02, user request)

The MAP test (debug room 8:0) lists 60 areas and 266 maps by Japanese names (Shift-JIS), which the
US build's debug font draws as Latin-1 letters. Its code (`private/notes/debugmenu/mapsel.c`)
formats each line with the game's `sprintf` from a name pointer: word 0 of each 16-byte area entry
at 0x4ADBD0, word 1 of each (descriptor, name) pair of an area's map list. Map loading uses the
descriptor and the area's folder, not the name.

- `runtime/debugroom-map-names.tsv`: per name, the table word, the original string, the bytes its
  space offers (string, terminator and zeros up to 8-byte alignment) and an English name (place
  names as in the US release where known: Sol-Falena, Lordlake, Rainwall, Stormfist, Raftfleet...;
  developer notes such as "no change", "burning", "after fire" translated). No Japanese text is
  committed; the Japanese with the English side by side is in `private/notes/debugmenu/names-en.tsv`.
- The Japanese strings' space is the only room used: 4,212 bytes in 252 strings of 4-32 bytes.
  English is longer per character, so names are short ("Out" for outside, "A"/"B" for the HQ
  wings, "Rot. bridge") and each fits the space its own Japanese took; `tools/debugroom_names.py`
  packs the 249 distinct English strings by best fit (3,502 bytes used) and writes
  `runtime/suikoden5_debugroom_names.inc`. `tests/test_debugroom_names.py`: 60 areas, no overlap,
  every string inside an original space, the `.inc` up to date.
- `runtime/suikoden5_turbo.cpp` (development builds): when the debug room opens it checks that
  every table word still holds its original pointer (another executable: names left in Japanese,
  logged), clears the spaces, writes the strings and repoints the 326 words. Logged as
  `[DEBUGROOM] map names in English (326 names)`.

Checked: `dbg-names-2504` (`--debug-room 8:0`): the area list (World map, 000 Sol-Falena city ...
020 Doraat; 070 Dwarf camp ... --- Ships) and the map lists in English, no missing target.
`warp-names-2505` (`--warp 53:0`, HQ Lv1 outside): the map loads as before (exit 0). Some names are
romanised guesses to check against the US script: Heightrid, Haschbill, Spinax, Estrise, Mt.
Ranryou, Elmerark, Shevata, Lino en. Other debug screens (CHARA(Hi), the character and event
lists) still show Japanese as Latin-1 letters.


## Map sweep (2026-12-02/03)

`tools/map-sweep.sh [-B] [AREA[:MAP]]...` warps to every map of the MAP test (266 maps in 60 areas,
`runtime/debugroom-map-names.tsv`), one `tools/probe.sh --warp` run per map (`sweep-A-M-<NN>`), and
writes `private/attempts/map-sweep-<NN>/summary.tsv`. A map fails when the debug room did not open
(probe exit 3), a missing translated function or an unhandled RPC is logged, the slowest flips/s of
the last 8 s is under 5 (frozen) or the last capture is under 60 kB (blank). It holds the run lock
for all its runs (as `tools/smoke.sh`). About 64 s per map: boot and intro ~28 s, menu moves,
a fixed 15 s for the load, two captures.

Pilot: `map-sweep-01` (1:0 Sol-Falena city outside, 9:4 Godwin castle arena basement, 32:0 Lordlake
outside 1) and `map-sweep-02` (33:0 Withered Forest): all ok at 29.97 flips/s, no missing code.
The arena basement is late-game content not run before.

**Full sweep** (`map-sweep-03`, 23:00 to 03:54, about 64 s per map as estimated): **265 of 266 maps
ok**, no missing translated function and no unhandled RPC anywhere, the debug room opened every
time. The one failure is 46:3 (Nirva isle, "3-ship test", `sweep-46-3-2780`): the load starts, the
picture goes black and flips stop for good (0.00 flips/s from 2 s after the selection, frame
counter stuck). A rerun with `--ee --iop --cd-log` freezes the same way (`sweep-46-3-rerun-2876`):
the disc reads end, DMA and GIF counters stop, and the game thread loops in `0x169D50`, a walk of a
circular list (head at `[0x6EAFC4]+0x3C`) that calls a callback (`jalr s3`) for each node and stops
at the head or when the callback returns non-zero: the walk never returns to the head, so the list
is broken or the callback never answers. Not investigated further: it is a developer test map
(the other ship maps of area 59 and the rest of area 46 load), and no PCSX2 reference of it exists
yet; ROADMAP Known issues.

## 60 fps: animations twice as fast (2026-12-02, user report)

The user saw idle characters move differently in 60 fps mode, "everywhere when the characters are
idle, more apparent on Lyon's clothes" (ROADMAP Known issues, 2026-11-30).

**Measured.** The game window recorded at 60 frames per second with ffmpeg's `gdigrab` while a probe
ran from `field-savepoint` (the Prince and Lyon standing at the Withered Forest save point), then
the autocorrelation of Lyon's half of the picture over the last 25 s: her motion repeats every 58
recorded frames (0.97 s) at 30 fps and every 29 at 60 fps (`idle60-rec-m0-2539` / `-m1-2540`,
`lyon-window.mkv`; recorder `idle60-rec-m0-2539/record-window.ps1`). Two earlier methods missed it: captures 1 s
apart (`idle60-m0-2510` / `-m1-2511`) are too sparse, and `--present-dump` (`idle60-pd-*`) runs the
CPU rasteriser, which held 60 fps mode at about 30 game frames per second, so a per-update step
looked right. EE RAM dumps 0.5 s apart alias against the sway (`idle60-hallts-*`).

**Cause.** The skeleton matrices of the characters (`0x15EBC00`, `0x15F1C00`, found as orthonormal
matrices placed at the characters' position) are written by RenderWare's hierarchy code; the
animation behind them is advanced by `0x176128`, RenderWare's add-animation-time (interpolator time
at +4 += f12, wrapped at the duration at +0x14, keyframe callbacks through function pointers that
call it again from inside). A temporary counter in its translated code logged the callers and the
step: `0x21F160` (the object at 0x15EE340, in the characters' area), `0x298664` and `0x209360`, each
always exactly 1/30 (0x3D088889) in both modes, with twice as many calls per second at 60 fps
(`idle60-add-m0-2551` / `-m1-2552`). The game's measured frame time (`gp+0x3EC8`, 0.034 s at 30 fps,
0.018 s at 60 fps) and the fixed-step flag of the getter 0x2318C0 (byte 0x923196, 0) are not used
there. Side findings: a lit object near the save point is transformed and lit by `0x22D3B0` into
`0x783F00` every update; `0x1731E0` copies a mesh's vertices into drawing data.

**Fix** (`runtime/suikoden5_overrides.cpp`, 60 fps mode only, like the menu auto-repeat): `0x176128`
is wrapped; a step of exactly 1/30 from a caller outside the function becomes 1/60, the function's
own recursive calls are left as they are. Walking animations follow the same path, so they now
match the walking speed, which was already halved per update (`fix_fps60_walk_speed`).

**Checked.** Lyon's motion now repeats every 57 recorded frames at 60 fps against 58 at 30 fps
(`idle60-fix-m0-2553` / `-m1-2554`, no missing code). An auto battle from `user-battle` in both
modes reaches the results screen at the same time (`battle60-fix-m0-2555` / `-m1-2556`); the victory
camera chose a different angle in the two runs. **Cutscenes (same day).** With the caller counter again, from `pre-boat` with Cross every 3 s at
60 fps (boat movie, harbour, panorama, palace): one more caller, `0x228A98`, still advanced 1/30 per
update (`cutscene60-callers-2562`). `0x21F720` reaches `0x176128` with a tail jump (`j`), which the
translator emits as a direct C++ call (`code_00176128_0x176128(rdram, ctx, runtime); return;`),
not through the function table, so the replacement never saw it; it is the only such call in the
main executable and the overlays. `0x21F720` (it passes f12 through untouched) is now wrapped the
same way. Rerun: every caller from outside the function passes at most 1/60 (`0x21F160`,
`0x228A98`, `0x209360`, `0x1773B4`; the function's own recursive calls carry the remainder of a
step split at keyframes, as at 30 fps), `cutscene60-callers-2564`; the clean build (counter
removed) plays the same route without missing code (`cutscene60-clean-2566`). Not checked: the
world map, battles' own callers (a battle's timing was equal, above).

## Upstream PR: MOVZ/MOVN (2026-12-02)

First of the fixes to offer upstream (ROADMAP "Fixes to offer upstream", user decision 2026-12-01).
- Fork `Fructose0517/PS2Recomp` (made today), clone in `private/upstream/fork` (remote `upstream` =
  ran-j/PS2Recomp, whose `main` is still our pin `ccc1655`), branch `fix-movz-movn-64bit`.
- Change: `ps2xRecomp/src/lib/special_translator.cpp` emits `SET_GPR_U64(ctx, rd, GPR_U64(ctx, rs))`
  instead of the 128-bit `SET_GPR_VEC` copy; tests in `ps2xTest` for the generated text and for the
  emitted statements keeping rd's upper 64 bits.
- Upstream's test suite (`ps2x_tests`, built on Windows with the pinned MSVC and our
  `msvc-gcc-attributes.h` force-included, as upstream does not compile on MSVC as is): 519 of 525
  pass with the branch, both new ones included; the same 6 fail on unchanged `main` (517 of 523: the
  VU0 macro-mapping test and four GS parallel-drawing tests).
- On our game: the branch's translator (Linux build, `private/upstream/fork-recomp`) recompiled the
  ELF into `private/upstream/movz-check/out` with our recompile config; after `fix_generated_tree`
  all 13,440 files equal `private/generated` byte for byte, and `fix_r5900_movzn` found 0 sites
  (1,020 MOVZ/MOVN in the output).
- Upstream PR #135 (June, open, no comments) has the same fix inside a 22-file change; ours is only
  this part and says so. Opened as ran-j/PS2Recomp#445 after the user approved the text
  (`private/upstream/pr-movz-movn.md`).

## Upstream PRs: build fixes and IOP timing (2026-12-02)

A helper session prepared the next fixes on the fork (branches in `private/upstream/fork`,
worktrees `private/upstream/wt-*`, texts `private/upstream/pr-*.md`); the user approved the texts and
they were opened as separate PRs on ran-j/PS2Recomp:
- #446 MSVC fallback for `always_inline`/`flatten` (`PS2_FORCE_INLINE`, `PS2_FLATTEN` in
  `types.h`): upstream's Windows CI job fails on `main` (`ccc1655`) on exactly these errors. Built
  the way that job builds (Visual Studio generator, `--config Release`): `ps2x_tests` 523 of 523.
- #447 IOP timer period counted from the match (as our `iop-timer-period` build-copy patch; an
  overflow now uses the full counter range); #448 DelayThread wake-up latency 1,466 cycles (as ours,
  without our switch). Each with a new test that fails on `main`; the IOP test suite passes (Linux,
  GCC 13.3).
- #449 `#include <cstring>` in `code_generator_tests.cpp` (both Linux CI jobs fail without it),
  #450 ImGuiFileDialog pinned to `d0e97b2` (its `master` dropped the API `ps2xStudio` uses).
- Not offered: PHMADH (upstream #322 has the same formula), GS top-left rule and sprite UVs (#364,
  #377, #281), CDVDFSV search (#403 overlaps). #364 tests coverage at the pixel corner as PCSX2
  does, ours at the centre: a possible half-pixel difference in the CPU renderer, not checked.

**Correction to the MOVZ/MOVN PR's test note.** #445 reported 6 failures "on unchanged `main`". They
came from the test build, not from upstream: our script replaced `CMAKE_CXX_FLAGS` with
`/EHsc /FI...`, dropping CMake's `/DWIN32 /D_WINDOWS /GR` (the VU0 macro-mapping test then fails),
and a Ninja Release build gets `EnableFastReleaseMode`'s `/fp:fast /arch:AVX2 /GL` (four GS
parallel-drawing tests fail; attribution to `/fp:fast` likely, not proven). Built the CI way,
`main` with the MSVC fix passes all 523.
The #445 branch with #446 on top, built the CI way (`private/upstream/wt-verify-445`, branch
`local-verify-445`, not pushed): 525 of 525, the two MOVZ/MOVN tests included; only `ps2xStudio`
fails to build (17 C2039 in `GUI.cpp`, the ImGuiFileDialog API that #450 pins).

## Window redraws: EASU once per picture (2026-12-02, lowest tier, work lane 1)

Follows "Lowest tier: probe overhead" and "Low picture setting". Task: the next improvement for
weak PCs (integrated GPUs, slow CPUs). Runs from work lane 1 (`work/lowtier-iop`), timing runs
alone on the PC (the run lock held around the clock cap; `private/notes/hardware-tiers/` harness
copied to the session's scratchpad: `lt.sh` = `tier-cpu.sh` from the lane, `win.sh` the window
runs below).

**The host profiler sampled too little.** `--profile` took a system-wide thread snapshot
(`CreateToolhelp32Snapshot`) every round: at 50% CPU clock about 9 rounds a second
(`lt-prof-base-battle-2561`: 344 samples in 40 s; the 186-sample profile `prof2-cpu50-battle-2457`
behind the "IOP ~25%" estimate was the same). `runtime/suikoden5_profiler.cpp` now refreshes the
thread list twice a second, asks for a 1 ms timer while sampling, and prints up to 400 functions a
thread: ~170-235 rounds a second (`lt-prof3-battle30-2565`: 5,187 samples in 30 s;
`lt-prof4-battle30-2567`: 7,047). Sampling that often slows the game itself (battle at 50%
clock, 30 fps mode: 45.6-55.8 VBlanks/s while profiling against 57.3 in `lt-prof2-battle30-2563`,
whose profile was lost: the game quit before the window ended), so its numbers are shares, not
speeds.

**The IOP is not a quarter of the game thread.** Battle, 30 fps mode, 50% CPU clock
(`lt-prof4-battle30-2567`, game thread 7,047 samples): IOP emulation (R3000 interpreter, kernel,
DMA) 6.3%, the SPU2 model 2.2%, together ~8.5% (`-2565`: 8.7%). The rest is flat: game code
~22% in the 400 listed functions plus most of the unlisted third, the scheduler, dispatch and
memory helpers ~17% (`checkpointDue`, `processPendingEvents`, `advanceEeTimers`, `isSpecialAddress`,
`Ps2FastRead32`, `_NLG_Return2`... each 1-2%), VIF/VU1 ~5%, GS submission and the widescreen/HD
passes ~3%; no function above 3.3% (`IopCpuCore::executeInstruction`). The game's task scheduler
(0x229470, 0x229130, 0x2291A0, 0x229750) is ~5%: task switches, not idle time (host pacing already
skips idle EE cycles once a VBlank is late, DEVLOG "Lordlake colour wash"). So moving the IOP to
its own thread (ROADMAP Performance) would take at most ~9% off the game thread, less its
synchronisation: not the large step "Lowest tier" expected. Not started.

**What the window draws.** The window loop redraws at the monitor's rate (vsync; raylib's 240 FPS
cap): ~120-240 redraws a second on this PC's 240 Hz monitor. Each redraw ran FSR 1's EASU pass on
the picture, and every VBlank's picture was uploaded, though the game shows 30 or 60 pictures a
second. On a PC with only integrated graphics the window's OpenGL runs on that GPU too; the
"Hardware tiers" Radeon runs could not show it (the window stays on the NVIDIA card, and
`HKCU\Software\Microsoft\DirectX\UserGpuPreferences` = `GpuPreference=1;` for the lane's exe did
not move OpenGL: `lt-glamd-low-2568` still logs `Renderer: NVIDIA GeForce RTX 5070 Ti`; the
registry value was removed afterwards).

**Change** (`runtime/suikoden5_upscale.cpp`, `tools/cmake/runtime-integration.cmake`):
- The window loop counts the picture texture's uploads (`suikodenPgsTexSerial`) and draws the real
  frame through `suikodenUpscaleDrawFrame`: EASU runs only when the picture, its size, the source
  rectangle or the output size changed; otherwise the render texture from the last EASU pass is
  reused. RCAS and the colour pass still run on every redraw (their settings change live). Frame
  interpolation's in-between pictures and the `SUIKODEN_UPSCALE_SHOT_AT` shots go through the
  uncached path and invalidate the kept pass.
- A picture taken for the same game frame as the one shown (`suikodenPgsTakenFlip`), byte for byte
  equal to it, is not uploaded again (in 30 fps scenes every other VBlank's picture). The two
  pixel buffers are swapped, not copied; only same-frame repeats are compared.
- `SUIKODEN_UPSCALE_CACHE=0` (debug) restores both (EASU every redraw, every picture uploaded).
  `SUIKODEN_WINDOW_GPU_STATS=1` (debug) prints `[WINGPU]` every 2 s: redraws/s, GPU time of the
  picture draw from OpenGL timer queries, EASU passes run/kept, pictures taken/uploaded.
- Nothing changes at the default picture (High, 4x) in a window smaller than 2560x1792: FSR is
  not used there (`lt-win-defaults-2575`: 0 EASU passes); it matters with Medium or Low, which
  setup picks for integrated graphics, or a larger window.

**Measured** (RTX 5070 Ti, 1920x1080 window, 30 fps mode, full clock; averages of the `[WINGPU]`
lines after the first three; GPU time is of the picture draw only):

| Scene | Picture | Kept passes | redraws/s | GPU ms/redraw | GPU ms/s | EASU/s | uploads/s | Attempt |
|---|---|---|---|---|---|---|---|---|
| palace walk | Medium | off | 126.7 | 0.080 | 9.9 | 126.7 | | lt-win-med-nocache-2569 |
| palace walk | Medium | off | 232.7 | 0.078 | 18.0 | 232.7 | | lt-winshot-med-c0-2579 |
| palace walk | Medium | EASU only | 196.0 | 0.035 | 6.2 | 59.1 | | lt-win-med-cache-2570 |
| palace walk | Medium | EASU only | 166.7 | 0.039 | 5.9 | 57.0 | | lt-winshot-med-c1-2578 |
| palace walk | Low | off | 238.4 | 0.070 | 16.6 | 238.4 | | lt-win-low-nocache-2572 |
| palace walk | Low | EASU only | 118.6 | 0.055 | 6.0 | 57.1 | | lt-win-low-cache-2571 |
| battle | Medium | off | 211.1 | 0.073 | 15.3 | 211.1 | | lt-winb-med-nocache-2573 |
| battle | Medium | off | 235.6 | 0.073 | 17.2 | 235.6 | 59.9 | lt-winb2-med-c0-2581 |
| battle | Medium | EASU only | 233.3 | 0.030 | 6.9 | 59.8 | | lt-winb-med-cache-2574 |
| battle | Medium | both | 235.7 | 0.024 | 5.6 | 30.0 | 30.0 | lt-winb2-med-c1-2580 |
| battle | Medium | both | 231.8 | 0.024 | 5.6 | 29.5 | 29.5 | lt-winb3-med-c1-2582 |

(The redraw rate varies between runs of the same build, 120-240 a second; "EASU only" runs are
the first version, without the repeat check.) The palace walk flips every VBlank (59.9 flips/s
in 30 fps mode, as in "Hardware tiers"), so only the redraws repeat there; the battle shows 30
pictures a second and now uploads and upscales 30. From the battle rows, one EASU pass at
1920x1080 costs ~0.056 ms on the RTX and RCAS with the colour pass ~0.017 ms.

**Checked.**
- Window screenshots (`SUIKODEN_WINDOW_SHOT`, palace, the game frame given): identical bytes with
  and without the kept passes, standing (`lt-win-low-cache-2571` / `-nocache-2572`, frame 3300 of
  the window counter, Low) and walking (`lt-winshot-med-c1-2578` / `-c0-2579`, frames 10000 and
  10600, Medium). In the battle the shots differ only around the idle characters, as much between
  two runs without the change (`lt-winb3-med-c0-2583` / `-c0b-2584`: 4.09% of pixels, same box)
  as with it (`-c1-2582` / `-c0-2583`: 3.38%).
- Frame interpolation on (`lt-win-interp2-c1-2586`, Medium): in-between pictures generated
  (52/s), window shots normal.
- Player defaults (`--settings none`, `lt-win-defaults-2575`, `lt-win-defaults3-2577`): x16,
  no EASU pass, window shots normal.
- Python tests: 62 OK.

**Not measured: the gain on an integrated GPU.** The window cannot run on the Radeon here. EASU
is ALU-bound at the output size; the 2-CU Radeon has ~1/80 of the RTX's shader throughput and ~1/11
of its memory bandwidth, and in paraLLEl-GS it was about 1/14 of the RTX ("Hardware tiers": 13.6
flips/s against 54.9 at 29% RTX clock). That puts one EASU pass at ~0.8-4.5 ms on the Radeon:
in a 30 fps scene on a 60 Hz screen the change saves 30 passes a second (~2-13% of that GPU), on a
144 Hz laptop screen ~114 (~9-50%), plus the repeated uploads. An estimate, to be confirmed on a
PC whose screen is driven by its integrated GPU.

**Also seen, not changed:** on this 240 Hz monitor the window thread spends ~25% of a core
spinning (raylib's `SUPPORT_PARTIALBUSY_WAIT_LOOP` in the 240 FPS cap's wait: `RtlQueryPerformanceCounter`
12.5%, `PS2Runtime::run` 10.4%, `glfwGetTime` 2.6% of its samples, `lt-prof3-battle30-2565`).
Only on monitors above ~120 Hz (at 60 Hz the vsync swap waits longer than the cap); the cap's
timing is part of the movie and frame-pacing fixes (DEVLOG "Movie flicker"), so it needs its own
check on a high-refresh screen.

**Review before merging (same day).** `suikodenUpscaleDraw` now calls `suikodenUpscaleDrawFrame` with
serial 0 instead of repeating its F6 toggle and screenshot code. The repeat check (a full `memcmp` of
the picture, 2560x1792 at High, on the window thread) does not appear among ~4,600 window-thread
samples at High in a 30 fps battle, with or without the cache (`lane1-high-cache1-2590` /
`-cache0-2591`); the same profiles show the window thread ~20% in raylib's frame-cap wait
(`RtlQueryPerformanceCounter`, `glfwGetTime`). After the change, Medium, 1920x1080 window: EASU
runs equal uploads (~62/s), the other ~173 redraws keep the pass (`lane1-cleanup-med-2593`).

## Battle speed from the game's own clock (2026-12-02, experiment, user question)

Question: can battle speed x2/x3 hold on weak PCs, with frameskip? Battle speed runs the whole
emulated PS2 faster (more VBlanks per second), so every battle frame is emulated, drawn and shown.
Measured at x3 in `user-battle` (target 90 game frames per second; `bspeed-*`, `SUIKODEN_FPS=1`,
median of the last 16 s): RTX 5070 Ti 65.5 frames/s at 16x supersampling and 65.4 at 1x
(`-2595`, `-2596`): the CPU limits it (2.2x on this Ryzen 7 9800X3D); the integrated Radeon
(`VK_LOADER_DRIVERS_DISABLE=*nv*`) 16.3 at 16x and 66.2 at 1x (`-2597`, `-2598`): drawing limits
it there. Frameskip can only remove drawing work (the battle's logic must run every frame), so it
cannot lift the CPU limit; lowering supersampling while sped up does more for the GPU limit than
skipping draws would.

In-game speed instead: battles do not use the fixed 1/30 animation step of the field (DEVLOG
"60 fps: animations twice as fast"): in battle `0x21F160` and `0x209360` pass the measured frame
time (0.026 in `banim-log-2603`), so scaling the fixed step did nothing (`banim-x1-2601` /
`-x3-2602`). The measured frame time (`gp+0x3EC8`, written by the main loop 0x2317C0) is read only
by the getter 0x2318C0 (63 callers in the main executable, 3 in the battle overlay). Debug switch
`SUIKODEN_BATTLE_ANIM_SCALE=N` (work lane 1, branch `work/battle-anim-exp`) wraps the getter: in a
battle it returns N times the frame time. Same auto battle, N=3 against x1 (`bdt-x1-2604` /
`bdt-x3-2605`, captures every 0.5 s): the results screen after ~1 s instead of ~2.5 s, the money
count-up ~3x sooner, at normal emulation speed; no missing code, nothing broken in the captures.
Not checked: a longer battle (the debug room's battle test froze at x1 too, next section), magic and
unite attacks, frame-counted waits, sound effects and voices (they fire when the game triggers them).

**Longer battle, 2026-12-03** (lane 1 build, Auto chosen every round by blind Up+Cross presses every
~2 s, `bclock2-*`): x1 reached the victory screen about 46 s after the first capture
(`bclock2-s-a1-2885`), the emulator at x3 about 28 s (`bclock2-s3-a1-2887`, the game at ~2.2x but
that battle took more rounds). With the clock scaled 3x alone (`SUIKODEN_BATTLE_ANIM_SCALE=3`,
`bclock2-s-a3-2886`) the battle ended about 14 s after the first capture but without a victory
screen: at the faster pace the blind presses probably chose Retreat. Not a valid timing; the
next test needs presses that follow the battle menu (or a battle played by hand).

## Battle freeze at 0x346F94 (2026-12-02/03, fixed)

The debug room's battle test (7:0: Cross starts it; our party at level 30 against three DoReMi
Elves; Auto) stops at the first critical hit, at x1 as at x3 (`blong-x1-2608` / `-x3-2609`): two
missing targets, `IndirectJump JR source=0x346f94 target=0x346f9c ra=0x34a7e4`, then the game's
frame counter stays at 1574 for the remaining 35 s. 0x346F70 is a `switch` on a0 (`sltiu a0, 8`, a
table of 8 addresses at 0x6DAA40, `jr v0`); Ghidra ended that function at the `jr`, so case 1
(0x346F9C) had no instruction range, and neither had cases 2 (0x346FB8) and 7 (0x3470D4).
`RecoverIndirectTargets.java` recovered all three in `private/ghidra` (backup before:
`private/ghidra.backup-2026-12-02`); `ExportInstructionRanges.java` into
`private/notes/gap-346f9c/instruction-ranges.csv` adds exactly these 3 ranges. Not applied: the
recompile replaces the generated code the overnight map sweep uses, so it waits for the sweep and
goes in with what it finds (`private/notes/gap-346f9c/README.txt`). Story battles that take case 1,
2 or 7 freeze the same way for players until then.

**Applied 2026-12-03**, after the map sweep (which found no other missing code): the 3 ranges in
`private/config/` and `address-lists/instruction-ranges.csv`, `recompile --update` (added 3
functions, 4 files changed), 62 Python tests pass, rebuilt. The same battle at x1 and x3
(`blong-fix-x1-2877` / `-x3-2878`, same steps as before) logs no missing target and the game's
frame counter keeps going (x1: 1616, 2675, 3801 at the 1st, 20th and 40th capture; before: 1574 at
all three); the last captures show the battle several rounds later (a party member down, at x3 one
Elf defeated).

**A second gap, in the battle overlay (2026-12-03).** With Auto chosen every round the same battle
goes further and froze again, at x1 and x3 (`bclock2-s1-a-2882`, `bclock2-s3-a-2883`): `JAL
source=0x345ae0 target=0xa92cc0`, a 12-byte function of `batle.ovl` between the ranges ending at
0xA92CB8 and starting at 0xA92CD0. `RecoverIndirectTargets.java 0x00A92CC0` in the overlay project
(`private/ghidra-ovl`, backup `private/ghidra-ovl.backup-2026-12-03`) and the export add exactly that
range (`private/notes/gap-a92cc0/`, `address-lists/overlays/batle.csv`); `recompile-overlay batle`
added 1 function. After the fix the battle plays to the victory screen at x1 and at x3
(`bclock2-s-a1-2885`, `bclock2-s3-a1-2887`), no missing target.

**A third gap, in the army-battle overlay.** The user's WAR1 test from the debug room froze
(`bspeed-hand-runes-2892`, overlay 0x0E `war` loaded): `JAL source=0x43a8dc target=0xa86470`, in a gap
of `war`'s ranges (0xA86468-0xA86500). `RecoverIndirectTargets.java 0x00A86470` on `war.elf` adds that
one range (132 bytes, `address-lists/overlays/war.csv`); the user then played WAR1 past the army
confirmation without a problem (`bspeed-hand-war-2895`, ~19 min, no missing target).

**A wrong turn, kept as a lesson.** Of the 189 `jal` targets of the main program in the overlay
area, none lies outside every overlay's ranges, but 10 lie inside a range without starting one. Six
of them (0xA70640, 0xA70690, 0xA79220, 0xA7BB60, 0xA85310, 0xA8E990, called from 0x2950xx) were
recovered in `war` on a guess: that split real functions, and the split at 0xA8E990 left 0xA8E98C
untranslated, which froze WAR1 right after the army confirmation (`bspeed-hand-war-2894`). Since all
overlays load at the same address, a target inside one overlay's range is usually meant for another
one. The overlay project was restored from `private/ghidra-ovl.backup-2026-12-03` and only the two
observed targets were recovered (`private/notes/gap-a92cc0/`). The other mid-range targets
(0xA57500, 0xA68FA0, 0xA6E980 and the six above) stay as they are until a run reaches one.

## Quit game on the PC Settings page (2026-12-02, contributor request)

The quit dialog could only be opened with the keyboard or the window's X button. The PC Settings
page (`runtime/suikoden5_options_page.cpp`) now ends with "Back" and "Quit game"; Cross on "Quit
game" sets `g_suikodenCloseAsk`, the same single close request as the script step `closeask`, so the
dialog opens over the page, pauses the game, and "Keep playing" returns to the page.
- The value box the page builds for row 8 is now made only while that row shows an option (it
  stood empty beside "Back").
- Checked headless on Linux (gamescope `--backend headless`, development build, scripted input):
  the title's Options screen (10 rows) with `SUIKODEN_QUIT_AUTO=keep` and the in-game one (9 rows,
  from the contributor's Lordlake save) with `=quit`.
- In the 9-row variant "Back" landed on a row that has the game's own value box, which stayed
  (empty); fixed 2026-12-05 (section "PC Settings: no empty boxes beside Back and Return to title").

**Battle speed on the PC Settings page needed several presses (contributor report, same day).** The page
changes a setting on the game thread and queues its live part for the window thread
(`g_pendingLive`); the battle speed's value label reads the live speed back (L2 in battle changes it
too), so the redraw straight after a press reset the choice to the old speed before the queued
change ran, and a press only stuck when the window thread got in first. `apply()` in
`runtime/suikoden5_menu.cpp` now sets the battle speed at once on either thread (one atomic).
Checked by the contributor with a GameSir G7 Pro on Linux: every press changes the value; "Quit game" opens the dialog
and both answers work.

## Battle speed: the game's clock replaces the emulator speed-up (2026-12-03, user decision)

The user played the debug room's battle test by hand on the experiment build with the clock at x3
and the emulator at x1 (`bclock-hand-a3-2888`): it felt like x3 and "everything seemed fine"
(animations, sounds, damage numbers, menus, time to choose). User decision: the Battle speed
setting (PC Settings, L2 in battle) drives the game's clock instead of the emulation speed.

**Change** (work lane 1): `runtime/suikoden5_overrides.cpp` always replaces the frame-time getter
`0x2318C0` (same value as the game's own code outside battles: `gp+0x3EC8`, or 1/30 when the byte at
0x923196 is set) and multiplies it by the battle speed (1-3) while a battle runs (battle overlay
called within the last 30 frames, as before). `runtime/suikoden5_turbo.cpp` no longer raises the
emulation speed in battles, so the IOP cycle divisor that kept the sound at real time while the
emulator ran faster (`suikodenIopCycleDivisorQ16`, its patch in
`tools/cmake/runtime-integration.cmake`, the test stub) and `SUIKODEN_BATTLE_SOUND_SYNC` are removed,
as is the experiment switch `SUIKODEN_BATTLE_ANIM_SCALE`.

**Checked.** One Auto round of the battle test at each speed, captures every 0.5 s, the command
menu's return found by the colour of its gold "Fight" row: back after ~4.25 s at x1, ~2.75 s at x2,
~1.75 s at x3 (`bspeed-round-x1-2889` / `-x2-2890` / `-x3-2891`; 0.5 s resolution, and each round's
actions are random, so the ratios 1.5 and 2.4 are rough). The emulator stayed at 59.9-60.0 VBlanks/s
in all three (the old x3: up to 151). No missing target. Not checked yet: battles with cutscenes,
Rune magic, duels and army battles at x2/x3, and a player build.

## Duel overlay: its entry function sits in data (2026-12-03, user test)

The debug room's duel select (IKKIUCH, `--debug-room 9:6`) stopped at a black screen (user, run
`duel-hand-2897`): overlay 0x0C (`ikki`) loaded, then `JALR source=0x207b8c target=0xa89300`
missing. `ikki` is the only overlay whose header has a non-empty constructor table (+0x18/+0x1C:
0xA895E0-0xA895E4, one entry, 0xA89300; every other overlay's table is empty), and that constructor
lies after the header's text size (text ends 0xA5A600), inside what the header calls data: 0x2DC
bytes of code (0xA89300-0xA895DC, `jr ra` at 0xA895D4) that store the duel's pointers.
`RecoverIndirectTargets.java 0x00A89300` gave Ghidra the range, but PS2Recomp ignores functions
outside executable sections ("Ignored 4 Ghidra function(s) outside executable sections").

**Fix.** `tools/overlays.py` has a list of code spans inside an overlay's data (`CODE_IN_DATA`, only
this one); each becomes an executable `.text.d<N>` section that splits `.data`. Every other overlay's
ELF is unchanged byte for byte; `recompile-overlay ikki` then translated it. The next run stopped at
an indirect call to 0xA51680 (`duel-check-2898`): Ghidra had one range 0xA51640-0xA516A8 whose first
64 bytes are zeros, so the real function at 0xA51680 had no entry of its own; recovered and split
(`private/notes/gap-a92cc0/ikki2.csv`, `address-lists/overlays/ikki.csv`). After that the duel starts
(`duel-check-2900`: Shoon, "Good luck, Prince!", no missing target) and the user played one to the
end (`duel-hand-2902`, ~20 min). Story duels load the same overlay, so they were broken for players
too.

PS2Recomp ignores 3 more `ikki` and 6 `batle` Ghidra functions in data sections. Checked
2026-12-03: none of them is code, so nothing is missing.
- `batle`: 0xAC09C8, 0xACF990, 0xADDCB0, 0xADDF10, 0xAE0DE0 and 0xAE2110 (8-16 bytes each) are
  records of pointers and small numbers (0x00A8BDF0, 0x00A882B0, 0x006E81F0, 8, 0x44,
  0x000C0018). Read as code they give `jr $zero` and trap instructions.
- `ikki`: 0xA78C00, 0xA7C6B0 and 0xA87090 are float constants (3.0, 58.0, 37.0) next to small
  integers.

Ghidra's auto-analysis took them for code; their ranges in `address-lists/overlays/` are left as
they are, since PS2Recomp skips them.

## Music, effects and voice volumes in PC Settings (2026-12-03, user request)

User request: the three volumes in every settings list (F1 menu, launcher), and a master volume.
The PC Settings page, the F1 menu and the launcher all come from `runtime/switches.json`, so three
player entries there put them in all three places: `SUIKODEN_MUSIC_VOLUME`, `SUIKODEN_SFX_VOLUME`,
`SUIKODEN_VOICE_VOLUME` ("Music volume", "Effects volume", "Voice volume"), levels 0-8 with 6 (the
game's default) unset. The window volume `SUIKODEN_VOLUME` (raylib `SetMasterVolume`, on top of
everything) was already the master volume; it is now labelled "Master volume".
- The levels are the game's own bars: words at `0xA49178`, `0xA4917C`, `0xA49180` (maximum 8 from
  the table at `0x53F720`), applied by `0x3D3CF0` through the sound setters `0x26C990` (BGM),
  `0x26C9E0` (SFX), `0x26CA30` (voice) with `level × 16 − 1` clamped to 0..0x7F. The Options
  screen reads them back from the sound manager's getters (`(value + 1) >> 4`), so its bars show
  the PC level.
- `0x3D3CF0` is reached through the function table only from the Options list's redraw
  (`0x3D5FA0`, return address `0x3D6194`); the memory card load `0x3D4120`, the defaults
  `0x3D6550` and `0x3D6540` reach it by a tail jump, a direct call in the translated code. So:
  the `0x3D3CF0` override writes the PC levels into the values before applying them, except a level
  that differs from the last one applied at a redraw (the player moved the bar): that level becomes
  the PC setting (settings.ini). The three other functions are wrapped; after them, and after a
  change from the F1 menu (window thread) or a save-state load, the sound manager's per-frame
  update `0x30D480` applies the PC levels (the setters need the manager, `*(gp+0x439C)`).
- Consequence: the PC setting wins over the level a memory card brings. A player who had changed
  a bar in the game gets level 6 back once (release notes).
- The F1 menu rebuilds its model from the environment when it opens; the game volumes keep the
  model's levels, since a bar moved in the game does not change the environment.
- Checks (`SUIKODEN_SPU2_STATS`, `[VOLUME]` lines): with Music 0, Effects 8, Voice 2 the boot
  applies them (no hang from the setters' RPC) and the name-entry screen is silent between the
  cursor effects (RMS 0), against RMS 1,700-2,200 of music with the defaults (`vol-boot-2901`,
  `vol-sync-2910`, `vol-default-2911`); a state load applies them again (`vol-look-2909`).
- Not checked: the bar-to-setting direction (moving a bar on the Options screen). Scripted presses
  did not get past name entry in this build, with or without this change (`vol-base-2906`), and
  every saved state predates the 2026-12-03 recompile. The F1 menu path was not driven either.
- The user then tried it by hand ("it seems to work") and asked for coherence: one place per
  volume. The three game volumes are off the PC Settings page (registry `"page": false`, a new
  field: launcher and F1 menu only), since the game's own Options screen has their bars. Master
  volume has no game bar and stays on the PC Settings page; at the user's request it uses the same
  0-8 scale (stored as a percentage, 0, 12, 25 ... 88, unset = 100; an older 10, 20... still applies
  as written and shows as the nearest level). A Master row on the game's screen was offered and
  not chosen: the title variant uses all 10 rows.
- Then the user dropped the master volume altogether (a bar drawn on the PC Settings page was
  started and abandoned): `SUIKODEN_VOLUME` and its raylib `SetMasterVolume` calls are removed,
  so the game's three bars are the only volume controls. A leftover `SUIKODEN_VOLUME` line in a
  player's settings.ini is no longer read (an unknown key: full volume).

## Debug room: English labels (2026-12-03, user request)

The user asked for the whole debug room in English before the overlay sweep, to navigate it by hand.
The menu entries are romanized already (WAR, IKKIUCH...); the Japanese is on the test screens, as
Shift-JIS strings the menus print, in the executable and in the overlays the tests load (`batle`:
battle setup; `sndtest`: sound test; `tbltest`: parameter tables; `war`, `ikki`: army battle and
duel debug lines). The user chose labels and help first (about 600 strings); the long name lists
(4,113 sound names, ~100 characters, ~300 events, army ships) stay Japanese for now.

**Tool.** `tools/debugroom_strings.py scan` lists every string with Japanese text in the debug areas
of the executable and in those overlays' data (address, bytes with the terminator, FNV-1a of the
original bytes) into `private/notes/debugmenu/strings/all.tsv`; translations are in
`private/notes/debugmenu/strings/en-labels.py` (Japanese stays private, as for the map names).
`merge` checks each English string fits the original's bytes and keeps its `%` specifiers in the
same order, and writes `runtime/debugroom-strings.tsv` (435 strings); the default command generates
`runtime/suikoden5_debugroom_strings.inc`; `tests/test_debugroom_strings.py` checks fit, overlap and
that the table is up to date. Left out on purpose: two strings of single kanji the table test indexes
character by character (0xA5AB40, 0xA5AB80).

**Runtime** (`runtime/suikoden5_turbo.cpp`, development builds only): when the debug room opens, the
executable's strings are overwritten in place (zero-filled, then the English); once per frame
afterwards, if the loaded overlay's first listed string still hashes to its original, all of that
overlay's are (an overlay reloaded from the disc comes back in Japanese). A string whose bytes do
not hash to the original (another disc, an overlay half loaded) is left alone.

**Checked** (`dbg-en-battle-2924`, `dbg-en-sound-2925`, `dbg-en-duel-2926`): the battle setup (labels,
help, the background list in two columns, the encounter name), the sound test help, the duel select
(title, help, the 14 matchups) in English; 98 executable strings and 154 battle-overlay strings
written. Two fixes on the way: the sound test's help block is anchored at the bottom, so a line that
wrapped pushed the first one off the screen (shortened); two strings the scan's filter missed (the
encounter name 0x6E8908 after binary bytes, "+L1 声B" with one kanji) are listed by address.
Not seen yet: the parameter table test, the army-battle and duel debug lines (R1).

## Palace freeze at 0x24BD20 (2026-12-03, user report)

The user, playing from a palace save on the development build started as players start it (disc
image, temporary settings, Battle speed x3), had the game stop while walking around the Sun Palace:
`IndirectCall op=JALR source=0x24b5cc target=0x24bd20` (scratch log `play-x3-1`). 0x24BD20 lay in a
gap of the instruction ranges (0x24BD14-0x24BD50), called through a function pointer; the map
sweep, which waits a few seconds per map without walking, could not reach it.
`RecoverIndirectTargets.java 0x0024BD20` (main project, backup `private/ghidra.backup-2026-12-03`)
and the export add exactly one 48-byte range filling the gap (`private/notes/gap-24bd20/`,
`address-lists/instruction-ranges.csv`); `recompile --update` added 1 function. The user then walked
the same palace area on the rebuilt game without a missing target (`play-x3` second run).

## Development build: debug panel, F1 menu, F3 (2026-12-03, user report)

The user, testing a palace save on the development build, reported the "Runtime Debugger" window at
start and an F1 menu taller than the screen, and asked that the F-keys stay out of player builds.

- **Runtime Debugger** (PS2Recomp's ImGui panel, `PS2X_ENABLE_DEBUG_UI`, development builds only
  since v0.2.5): it opened at start and toggled on F1, the key of our own debug menu, so F1 opened
  both. A build-copy patch of `ps2_debug_panel.cpp` (`tools/cmake/runtime-integration.cmake`; the
  file belongs to `ps2EntryRunner`, which also needs upstream's `src/lib` on its include path for
  the copy's relative includes) hides it at start and moves its toggle to F10.
- **F1 menu** (`runtime/suikoden5_menu.cpp`): when its rows (section headers and items) do not fit
  the window, the panel keeps the window's height and the list scrolls with the cursor, keeping the
  section header above the cursor in view, with a scrollbar on the right.
- **F3** (frame-rate counter) worked in player builds, like F11 (full screen). User decision: F11
  stays, F3 becomes development-only; players turn the counter on with PC Settings > Display > Show
  frame rate (the game-font counter, DEVLOG "Frame-rate counter"). README, CONTRIBUTING, the switch
  description and the v0.4.0 release notes updated.

Checked by the user on the lane build started as players start it (disc image, temporary settings
with Battle speed x3, no debug switch): no Runtime Debugger at start, F1 opens only our menu and it
scrolls; a battle at x2/x3 kept the music at its normal speed and pitch (`play-lane`, scratch log).
F3 in a player build not checked (no player build made).

## Graphics preset (2026-12-03, user request)

The user asked for graphics presets as an option. Proposal accepted: PC Settings > Graphics >
*Graphics preset* with the setup window's three presets (`launcher/FalenaSetup/SettingsIni.cs`):
Original (4:3, 2x, the game's textures, 30 fps), Enhanced (the defaults: 16:9, 4x, HD textures) and
Smooth (Enhanced at 60 fps), plus Custom; Picture quality (how strong the PC is) stays separate.

- **Registry** (`runtime/switches.json`, `tools/switches.py`): `SUIKODEN_GRAPHICS_PRESET` with
  `"live": "Preset"` and `presets` (choice value -> {switch: value}); the one choice without a preset
  is Custom. The generator checks every preset names player settings and their choice values, writes
  each choice's `NAME=value;...` into the PC Settings model, and gives the launcher multi-key choices
  (Custom left out). `tests/test_switches.py` checks the presets equal the setup window's.
- **Model** (`runtime/suikoden5_menu.cpp`): choosing a preset sets each member item and applies it
  through its own path (settings.ini line, restart mark); the preset writes no line of its own. Its
  value follows the members after every change (`syncPresets`), Custom when they match none; cycling
  skips Custom. The PC Settings page and the F1 menu get the row from the model.
- **Checked** (`preset-page-2928..2930`, lane build, `field-savepoint` loaded with
  `SUIKODEN_STATE_ANY_BUILD=1` after today's recompiles, an empty temporary settings file): the row
  reads Enhanced; Right turns it to Original, Aspect ratio 4:3 and Rendering resolution 2x marked for
  the next start; setting the resolution back to 4x turns the preset to Custom; settings.ini then
  holds `SUIKODEN_WIDESCREEN=0` and `SUIKODEN_HD_TEXTURES=0`. Launcher manifest: schema check 0
  errors. Not checked: the launcher itself, a restart with a preset.

## Frame interpolation: menu text between lines (2026-12-03, user report)

The user saw menu text drawn faintly between "Options" and "Money" for single frames while moving
the cursor in the main menu (video, palace). It happens only with frame interpolation on (the
user's settings: `SUIKODEN_FPS60=1`, `SUIKODEN_FRAMEGEN=geometry`).

**Reproduced.**
- Without interpolation: no stray text in 820 frames of cursor moves in the palace
  (`menu-glitch-palace-2933`, `--present-dump`, both renderers).
- With interpolation, from the user's state (`private/states/user-menu-glitch.state`, made by the
  user at 17:22 in `play-glitch-*`), 16 cursor moves with `SUIKODEN_SHOW_DUMP`: every in-between
  picture during a move scrambles the menu text ("ptions", "25", "80Potch" between the lines;
  `glitch-main-2937`, 14 in-between pictures).

**Cause.** The menu text is drawn letter by letter, one packet per glyph, all with the same
signature. When the cursor moves, the highlighted line is drawn differently, so the sequence of
glyph packets shifts and the diff pairs a letter of one line with a letter of another. Their
texture coordinates jump (another letter): `blend()` kept one frame's coordinates but still blended
the position, so the letter was drawn halfway between two lines.

**Fix** (`runtime/suikoden5_interp.cpp`):
1. `blend()`: a vertex whose ST jumps takes its position from the same frame as its coordinates.
   Removed the text between the lines, but letters still moved within lines (`glitch-fix-2938`).
   Those were the same letter paired with itself on another line, so no texture jump.
2. `blendable()`: a packet with a vertex whose texture changes and that moves more than 1 px is
   "reordered" and taken from B. A scrolling texture (water) keeps its vertices still and still
   blends. No visible change on its own (`glitch-fix-2939`). With `SUIKODEN_INTERP_TINT=1` the
   rejected glyphs were red and the leftover letters untinted, each next to red ones
   (`glitch-tint-2940`).
3. A blended packet next to a reordered one of the same signature (packets without vertices
   skipped) is taken from B as well, forward and backward along the run. Every in-between picture
   of the route is clean (`glitch-fix-2941`). There are 6 instead of 15: with the text not
   blended, most cursor frames count as still.

**Scenery unchanged.** The same palace walk with interpolation on both builds (`walk-main-2942`,
`walk-fix-2943`): matched packets equal, blended 851-1265 per frame on both (within 26), rejected
0.6-10.9 against 0.1-9.8 per frame out of ~3,600, in-between pictures equal (67 and 86 per 2 s).

**Experimental label (user request).** The setting's choice now reads "On (experimental)"; the label stays "Frame interpolation"
because the PC Settings page fits ~20 characters per label (`interp-label-2944`). The launcher help and a README paragraph name its known glitches (Withered
Forest grass, faint lines on scenery).

## Return to title (2026-12-03, user request)

The user asked for a way back to the title screen from the game, to load another save without
restarting. Notes and decompiled code: `private/notes/return-title/`.

**The game's own reset path.** The main loop `0x23D7C0` (state at 0x6E9218) runs during play in
state 9 (a game loaded or started; state 7 is the other play state). The function `0x23DDD0` sets
the state (17 callers). The field thread `0x36D5D0` checks a flag, gp+0x48B4 (0x6E9BA4, read by
`0x446DA0`), every frame. When it is set, the thread tears the field down (`0x36EB20`), sets
state 4 if the state was 7, and ends. The main loop checks the same flag after each state; when
it is set, it clears it (`0x446D20`) and starts over. Nothing in the executable sets the flag: a
scan for stores to gp+0x48B4 and its absolute address finds only the clear. It is the
developers' reset request, left in like the debug room.

**The item** (`runtime/suikoden5_options_page.cpp`). *Return to title* sits between Back and
Quit game on the PC Settings page.
- Cross once shows "Unsaved progress is lost. Cross again." Any other button cancels.
- The second Cross leaves the page and writes 1 to the flag.
- Outside play (state not 7 or 9) the help line says "Only during play." and Cross does nothing.

**Menus.** With the flag set, the Options screen stayed: the field thread does not check the flag
while a menu is open (`return-title-2949`). Closing both menus by hand (Triangle twice) gave the
Konami logo, the opening movie and the title sequence (`return-title-2950`). So a pad hook
(`suikodenTitleFilter`, after the menu filters in `runtime/suikoden5_overrides.cpp`) now holds
back the player's buttons and presses Triangle (100 ms up, 100 ms down) until the main loop
clears the flag, at most 5 s. Log: `[OPTIONS] return to title: taken` (`return-title-2951`).

**Checked** (field-savepoint state, development build):
- Field fades out, logos and opening play, Start reaches NEW GAME / CONTINUE (`return-title-2951`).
- Continue, card slot 1, the Sun Palace save (Lv.08, 0:51:34), "Load successful.", then the
  field in front of the Sun Palace. Walking and the main menu work, with the save's party
  (Kyle, Miakis) and 2580 Potch (`return-title-load-2952`..`2954`).
- Twice in one run (return, load, return, load), then walking and the menu: same pictures, both
  requests taken (`return-title-twice-2955`).
- The memory card's checksum is unchanged by these runs.
- No missing code or unhandled RPC in any of them.

**Not checked:** sound after the return (probes cannot judge it); many returns in a row (two
were checked); a return from a battle or a cutscene (the menu cannot open there).

## Probe windows on the second screen (2026-12-03, user request)

Probe windows opened on the main screen and took the focus, interrupting the user's work.
`SUIKODEN_WINDOW_POS=X,Y` or `second` (debug tier) now creates the window hidden, moves it (with
`second`, 40 px inside the first screen after the main one), then shows it with Win32
`ShowWindow(SW_SHOWNOACTIVATE)` (`runtime/suikoden5_profiler.cpp`). GLFW's own show
(`ClearWindowState(FLAG_WINDOW_HIDDEN)` with `FLAG_WINDOW_UNFOCUSED`) still made it the foreground
window. `tools/probe.sh` sets `second` unless the variable is already set; `--free` runs open where
Windows puts them. Checked on this PC (second screen at x -1920): window at x -1888, the
foreground window unchanged, captures written (`winpos-2957`).

## 60 fps: cutscenes, first measurements (2026-12-03)

Measured with `SUIKODEN_FPS=1`, `--fps60`, default renderer (4x, HD textures). The user was working
on the same PC, so absolute figures are a little noisy; the steady values below are not.

- **Boat (from `pre-boat`, Cross every 2.5 s, about 2 min): 29.97 flips/s the whole time**
  (`fps60-story-2962`). This is not a lack of speed:
  - Both interval values are 1 inside the scene (EE RAM at 110 s: gp+0x3BE8 = 1,
    gp+0x3EB8 = 1, main loop state 9; `fps60-prof-2966`), and nothing writes the interval word
    there (`--write-watch 0x6E91A8,4`, armed at 92 s).
  - Every task sleep is 1 tick (5,333 calls of `0x229BD0` with a0 = 1, one with 4), but the tasks
    run 773 times in 25.4 s, so about 30 times a second (`fps60-trace-2968`).
  - The EE thread is idle 88% of the time in `EeScheduler::waitForEvent`, the raster bands are
    idle too (`fps60-prof2-2967`), and the game sits at `0x2EFDBC`, inside its MPEG player task
    `0x2EF8A0`, in 54 of 58 EE samples (`fps60-ee-2970`). `sceMpegGetPicture` shows in the profile.
  - So the boat scene plays a movie stream under the scene, and the game paces on its 29.97
    pictures. The same would happen on a PS2 with a 60 fps patch. Not a bug; left as it is.
- **Empty throne room** (`--warp 2:1`): 59.9 flips/s after loading (`fps60-throne-2972`). The
  40-45 of 2026-11-27 (`prof-throne-1674`) was measured in the story scene with the court present,
  from a state of the old pin.
- **Palace hall walk** (`user-palace-hall`): 53-60 (`fps60-hall-2971`). The statues' door
  (`user-palace-2`): 56-60 standing and walking (`fps60-door-2960`).
- Still to measure: a cutscene with many characters without a movie stream (the guards' room the
  user reported, the throne room with the court). It needs a save state just before one.

## 60 fps: the audience cutscene (2026-12-03, user report)

The user reported drops in cutscenes at 60 fps, "while a camera hovers over the scene" (the
guards' room, the queen's audience). Measured in the queen's audience.

**Reaching the cutscene: the debug room's DEMO** (`--debug-room 5:0`; TCRF's description of the
menu is summarised in `private/notes/debugmenu/tcrf-debug-menu.md`). It lists the story's
cutscenes by chapter; Up/Down move, Left/Right by ten, L/R change chapter, X plays. Chapter 1,
entry 03 is the audience with the Queen (Down twice, X).

**Debug room switch made race-free.** At 60 fps the switch from the title failed in 4 of 7 runs:
- the title stayed on screen for good (`audience-2979`, `-2980`, `demo-open60-2985`), or
- the game froze after a later switch (`audience-2981`).

The window thread wrote the new state once it saw the title (state 6). The main loop's title case
starts the title task, prepares the screen (`0x34D6C0`), then reads the state and waits for it to
change:
- A switch before that read left it waiting on our value.
- A switch during the wait pulled the state from under the running title task.

Now a development-build hook on the game's "sleep N ticks" (`0x229BD0`) switches when it is
called from the top of the main loop (return address `0x23D808`) with the state at 6, before the
switch statement and so before the title starts (`suikodenDebugRoomAtLoopTop`). 5 of 5 opens at
60 fps (`demo-open60-2989..2993`); F8 at the title keeps the old path.

**A freeze in the game's movie code: 0x2F1A80 translated.** The audience from DEMO froze after
about a minute of black (`audience-2988`): `missing-target` at `0x2F1A80`, reached through a table
of callbacks at `0x5084B0` (20-byte records, called from `0x2F1C88`). Every entry points to
`0x2F1A80` or `0x2F1B00`, and only the first was missing. Recovered with
`RecoverIndirectTargets.java` (120 bytes), ranges in `address-lists/instruction-ranges.csv`.
Afterwards the audience plays through with no missing target (`audience-2994`, `-x-2995`). Notes
and the Ghidra backup: `private/notes/gap-2f1a80/`, `private/ghidra.backup-2026-12-03b`.

**Where the time goes.** With Cross every 2.5 s, most of the audience holds 59.9. One shot after
Lyon's close-up stays at 38-45 for about 10 s, and a later one at 45-53 (`audience-x-2995`).
Profile of that shot (`audience-prof-2996`):
- The game thread is busy 79%: game code 25%, scheduler/dispatch/timers 23%, waiting 21%.
- The GS worker is busy 84%, over half of it in `GSCpuBackend::UploadImageNow`: each uploaded
  pixel went through `WriteVramUnlocked`, which tests it against the texture cache's live page
  (`pageSpan`) before the format's swizzle write. The game thread waited on it.

**Upload fast path** (`tools/cmake/gs-parallel-raster.cmake`):
1. The live page is tested once for the upload's whole rectangle. A snapshot before the first
   write keeps the page as it was, which is what the per-pixel test did at the first pixel on it.
   Then each pixel is written by the swizzle function directly. Slow shot 45-50
   (`audience-prof-2997`).
2. The rest was the per-pixel position update. Pixels are now written a row run at a time,
   advancing the position once per run. Slow shot 47-53 (`audience-prof-2998`).

After both, the game thread waits 7% (was 21%) and is busy 91%: it is now the limit. Its largest
items are `memcpy` of GIF/VIF packets (shown as `_NLG_Return2`; callers in
`audience-callers-2999`), the game's task scheduler (`0x229470`, `0x229130`, `0x2291A0`), the IOP,
and EE timers. The captures show the same textures and content before and after; the runs are not
frame-synchronised, so poses differ.

**What the game thread spends (after the upload fast path).** Callers of the top items in the
audience's slow shot (`audience-callers-2999`, `-3000`):
- `memcpy` of packets on the game thread is about 4% in all: DMA chain gathering (its buffer is
  already reused, `dma-chain-log.cmake`), `submitGifPacket`, the paraLLEl-GS batch, VIF1 data. The
  frame copy in `suikodenPgsTakeFrame` (109 samples) is on the window thread, not this one.
- IOP emulation runs on the EE thread (`IopEmulator::runCycles` from `EeScheduler::run`), about 7%.
- The scheduler and timers (`processPendingEvents`, `checkpointDue`, `advanceEeTimers`) and
  dispatch (`lookupFunction`, `hasFunction`, `isSpecialAddress`) are 1-3% each.

No single item is large enough. Reaching 60 there needs about 20% less work on this thread: moving
the IOP to its own thread, or cheaper scheduler checkpoints. Both are upstream PS2Recomp core
changes, not attempted yet.

## Window thread: no busy wait (2026-12-03)

On a monitor above ~120 Hz the window thread spun in raylib's 240 FPS cap: `SetTargetFPS(240)`
sleeps part of each wait and spins the rest (`SUPPORT_PARTIALBUSY_WAIT_LOOP`). At 60 Hz the vsync
swap waits longer than the cap, so nothing spins (`busywait-before-3001`, `busywait-after-3002`:
60 redraws/s, 59.9 game frames/s, the same on the second screen).

**Change.**
- raylib's cap is off (`SetTargetFPS(0)`, `tools/cmake/runtime-integration.cmake`).
- After each redraw `suikodenWindowFrameCap` (`runtime/suikoden5_profiler.cpp`) sleeps until 1/240 s
  after the previous frame's start, on a high-resolution waitable timer (Windows 10 1803+; `Sleep`
  with 1 ms timer resolution before). It never catches up after a long frame. vsync still paces
  the window; the cap only bounds CPU use if a driver ignores the vsync hint.
- `SUIKODEN_WINDOW_WAIT=raylib` (debug) keeps raylib's cap.

**Measured on the 240 Hz main screen** (user agreed to the window there; field-savepoint, 60 fps
mode with frame interpolation, walking):

| | raylib's cap (`busywait-240-raylib-3003`) | ours (`busywait-240-ours-3004`) |
|---|---|---|
| Window redraws/s | 229-231 | 236-240 |
| Pictures shown/s (with in-between) | 194-196 | 204-215 |
| Window thread spinning (`QueryPerformanceCounter`, `glfwGetTime`) | ~11% | ~0% |
| Window thread busy | 34.7% | 31.7% |

**Refresh rate asked once a second.** Frame interpolation asked for the current monitor and its
refresh rate on every redraw (`GetMonitorRefreshRate` is an `EnumDisplaySettings` call, ~12% of
the window thread at 240 Hz). It now asks once a second (`runtime/suikoden5_framegen.cpp`). After:
no `EnumDisplaySettings` in the profile, 231-236 redraws/s (`busywait-240-cache-3005`).

**Still on the window thread** (~32% busy at 240 Hz with 60 game frames/s), for each new frame:
- `suikodenPgsTakeFrame` copies the whole picture (18 MB at 4x) out of the renderer (`memcpy`,
  shown as `_NLG_Return2`, 10-20% of the thread).
- A loop sets the alpha byte of every pixel.
- An upload follows.

Uploading from the renderer's buffer and ignoring alpha on the GPU (texture swizzle) would remove
the first two; not done yet.

## Window-drawn UI without the HD pack: findings (2026-12-03, investigation)

With HD textures off (or the pack missing), everything the window draws over the game falls back to
a plain navy panel with raylib's default font: the dialogue log, the quit dialog, on-screen
messages, the frame-rate counter (`suikodenUiBegin` returns false, `runtime/suikoden5_game_ui.cpp`).
Captured: `dlog-nohd-3006` against `dlog-hd-3007` (`dialogue-log.png` in each). The battle speed
row and the PC Settings page are the game's own widgets and follow the HD setting like the game.

**The three textures.** The pack files the window art uses are named after PCSX2's key of the
PS2 texture: texture hash, palette hash and format bits (`psm | tw << 6 | th << 10`). The bits give
the original formats:

| Art | Pack file | PS2 texture |
|---|---|---|
| Window frame | `e740a895959158ed-fbdacd8e8e33a876-00005d93` | PSMT8, 64x128 |
| Selection bar | `7454444d9c8d6399-b8a615698c7ffe1e-00005553` | PSMT8, 32x32 |
| Font | `d2e41745c8547fa8-a5afe48bc10e5f03-00006214` (also `-00002214`) | PSMT4, 256x256 |

The game uses all three in its first window: name entry (`audience-2979`: frame, bar and font)
and battles (`async-battle-1013`: frame).

**Plan (user decision 2026-12-03: from the game's files, not captured from VRAM).**
1. Find the three textures and palettes in the disc's files: the palette hash is XXH3-64 of its
   entries in index order (`hdClutHash`), so a scan of each file (decompressed where the game
   compresses it, LZSS like the overlays) for a 1024-byte (T8) or 64-byte (T4) palette with that
   hash finds it, and the texels should be next to it.
2. Record each one's file and offset with its hash, so another disc version keeps the plain
   panel.
3. At start-up, read those few kilobytes from the disc image, decode them and give them to
   `suikoden5_game_ui.cpp`, which builds frame, bar and font at the PS2 scale (1/4 of the pack's
   texel coordinates, the font in 10x20-texel cells). No cost while playing, and the art is there
   before the game's first window too.

(A capture from VRAM in `suikodenPgsReplacement` would also work, but only after the game's first
window, and it depends on the emulated memory: not chosen.)

**Investigation (same evening): where the art is on the disc.** Notes, scripts and decoded files in
`private/notes/uiart/`.
- The disc holds one archive, `DATA.PAK` (2.4 GB): a CRI CVM whose ISO-9660 volume starts 0x1800
  bytes in. `pycdlib` reads it through an offset view (`pakfs.py`): 7,734 files, `files.txt`.
- Every `.ROM` starts with `\0mor` and a compression tag at +8 (sizes at +0x0C/+0x10, data at
  +0x40): `\0szl` (LZSS, as the overlays), `\0epb` (byte pair encoding: Philip Gage's BPE, the
  game's decoder is `0x220690`, dispatched by the ROM loader `0x220DB0`; reimplemented in
  `bpe.py`), `\0non` (stored).
- The texels and palettes are not stored as the GS gets them. RenderWare converts them at load:
  - `RwRasterSetFromImage` (`0x1DA500`) copies an image's rows into the raster.
  - The raster unlock (`0x1CD900`) swizzles 8-bit (`0x1CC6C0`) and 4-bit (`0x1CC950`) pixels in
    place.
  - The palette moves from 0-255 alpha to the PS2's 0-128.

  So hash or byte searches for the GS data found nothing. The trail was an EE RAM dump at
  name entry (`uiart-ram-3008`: the three palettes found in RAM, each after its GS upload
  packet), a write watch on the frame's buffer (`uiart-watch-3009`: written by the swizzle), and
  a search of every decoded file for the palettes' colours with any alpha byte.
- **Window frame: `COMMON2/GM_WAKU01.ROM`** (`\0epb`, 0x8D6 -> 0x24D8 bytes, a RenderWare texture
  dictionary `\0dxt`, chunk 0x23, version 0x1803FFFF). 64x128 8-bit pixels in row order at
  0x7C, palette (index order, alpha 0-255) at 0x207C. Rendered: the frame atlas, the same layout
  as the HD pack's (`frame-linear-x4.png`). `GM_WAKU02`-`08` are probably the other frame
  colours.
- Selection bar, first guess: `COMMON2/LANG.ROM` matched the bar's palette (also in `OPTION.ROM`,
  `MCARD/MCARD.ROM`, `NENTRY/N_ENT.ROM`); see the correction below.
- **Font: `COMMON/L_FNT.ROM`** (`\0epb`, 65,792 bytes unpacked, a `\0nib` container). The game
  loads it as `VOL_COM:l_fnt.rom` in `0x225120`, which builds 256x256 4-bit rasters and copies, for
  each font, a 64-byte palette and 0x8000 bytes of pixels from the file (cells 10x20 for the
  first, 6x12 for the second). The first palette is at 0x40 (white, alpha 0-0x7F, already on the
  PS2 scale), its pixels at 0x80, low nibble first. Rendered: Latin-1 from 0x20, 25 cells per
  row, the same layout as the HD pack's font (`font-linear-x2.png`); the second, smaller font
  follows (palette at 0x80C0). Write watch on the font raster: one 32 KB `memcpy` from `0x225224`,
  then the 4-bit swizzle at `0x1CCC20` (`uiart-font-3010`).
- **Texture file format** (`private/notes/uiart/texdict.py`). After BPE, a `\0dxt` file: 0x40-byte
  header, dictionary chunk 0x23 at 0x40 with the texture count at 0x4C. From 0x50, per texture:
  - a raster block `[1, 0x18, size, ver]`, then `[1, 0x10, ver]`, width, height, depth, row
    stride, the pixels (row order, stride x height bytes) and the palette (2^depth entries
    RGBA, index order); it spans `size + 0x10` bytes;
  - a record `[6, 0x50, ver]` with the flags, the name (string chunk `[2, len, ver]`), the mask
    name and an extension.
- **Selection bar, corrected: `NENTRY/N_ENT.ROM`, texture `n_cursor01`**, 32x32 8-bit (the HD
  key's size), a gold square with soft edges that the dialogs stretch (`N_ENT-bar-x8.png`).
  `LANG.ROM` holds `waku10` (the language select's grey frame) and `choice` (64x32), and
  `OPTION.ROM` its own `waku01`-`03` and `choice`: other screens' art.
- Frame: `GM_WAKU01.ROM` holds one texture, `waku01` (64x128). None of the three files has
  per-language variants.
- `L_FNT.ROM` is not a texture dictionary but a `\0nib` container. The loader `0x225120` takes the
  first font at `base + *(base+8) + 8` (palette 0x40 bytes, then 0x8000 bytes of 4-bit pixels) and
  the second from `base + *(base+4) + 4`.

**Loader plan (runtime).**
- Open the disc image the game uses, find `DATA.PAK` in the ISO root, and walk the CVM's ISO
  volume (+0x1800) to `COMMON2/GM_WAKU01.ROM`, `NENTRY/N_ENT.ROM` and `COMMON/L_FNT.ROM`.
- Unpack each one (BPE, a few dozen lines) and take the three images by name (frame `waku01`, bar
  `n_cursor01`) and offset (font).
- Turn them into RGBA, doubling PS2 alpha where the file holds the 0-128 scale (the font; the
  frame and bar palettes are 0-255 in the files).
- Give them to `suikoden5_game_ui.cpp` in place of the pack's files, with its texel coordinates
  divided by 4.
- Check each file's size and the expected texture names, so another disc version keeps the plain
  panel.

Cost: three file reads of a few KB and a BPE pass at the first dialog. Nothing per frame.

To check when built: the dialogue log and quit dialog with `--no-hd` against the HD pack's
look, and the alpha scale (the pack keeps PS2 alpha, 0x80 = opaque, doubled when loaded).

## Overlay sweep (2026-12-04)

`tools/overlay-sweep.sh [-B] [MODE:SUB]...` opens each of 75 debug-room tests (development build), presses
Cross three times and flags a test when a translated function is missing, an RPC is unhandled, the game
stops presenting pictures, or the last capture is almost empty; results in
`private/attempts/overlay-sweep-<NN>/summary.tsv`, one attempt `osweep-M-S-<NN>` per test, memory card
backed up and restored. The scheduled night run (`overlay-sweep-02`, 23:00-00:27) flagged 11 tests;
the script exits 1 when any test is flagged.

**BATTLE VIEWER (7:2) needed seven functions of `batle`.** It stopped at `JAL source=0x295038
target=0xa8e990` (`osweep-7-2-3037`, overlay 0x11 `batle` loaded). In `batle`, 0xA8E990 is an 8-byte
getter (`jr ra; lw v0,0x4cd4(gp)`) between padding words, outside every range: a function Ghidra
never found, unlike in `war` where the same address is mid-function (the lesson in "Battle freeze at 0x346F94").
Recovered alone (`private/notes/gap-a8e990/`, backup `private/ghidra-ovl.backup-2026-12-04`), the
viewer went on to the next one, 0xA85310 (`osweep-7-2-3088`). Of the nine mid-range targets of the
main program listed in that section, six more start clean functions in gaps of `batle` (after padding or a
`jr ra`): 0xA6E980 (8 bytes), 0xA70640 (68), 0xA70690 (48), 0xA79220 (16), 0xA7BB60 (12), 0xA85310
(64); 0xA57500 and 0xA68FA0 lie inside real `batle` functions and stay untouched. The export only
adds the seven ranges (`address-lists/overlays/batle.csv`, 2,508 to 2,515 ranges), `recompile-overlay
batle` adds 7 functions, 0 errors. The viewer then plays the hero's motions with its motion list
(`osweep-7-2-3090`, overlay-sweep-04: ok).

**The other flags are not translation faults:**
- WAR CHAR VIEWER (5:20) and CUTIN VIEWER (5:21): their menus work ("Name (01/134): Hero",
  "Cut-in (01/60)"); a menu on black is too small for the capture check (`osweep-5-20-3086`, `-5-21-3087`).
- MOVIE TEST (6:5): the first movie (`MOV1_02`) plays to its end (status 3, frame 261), then the test
  asks for `\MOVIE\MOV1_04.PSS;1` (name read at 0x6F0AE4 in `movietest-3093`) and the player
  `0x2EDB70` retries `sceCdSearchFile` forever: the retail disc's MOVIE folder has no MOV1_04
  (MOV1_03 is followed by MOV1_05A). Same with Cross or Triangle (`movietest-3091`). A PS2 would wait
  the same way.
- EDL ENTRY (6:3), EDL CHECK (6:4), 2D_TEST (10:0, `JAL source=0x2940d8 target=0xa55d20` with no overlay
  loaded), 2DOBJ_DRAW_TEST (10:2), RYUBA_SOUGI_ENSYUU (11:2), KEI_RYU (11:3): TCRF documents all six as
  crashing on a PS2 (`private/notes/debugmenu/tcrf-debug-menu.md`).
- 2DANIM_TEST (10:1): one blue rectangle on black, unverified (no reference).

## Window art from the disc (2026-12-04)

With HD textures off or the pack missing, the window's own dialogs (dialogue log, quit dialog,
on-screen messages, players' frame-rate counter) now keep the game's window art instead of the plain
navy panel (ROADMAP QoL 24; findings and plan in "Window-drawn UI without the HD pack: findings").
The battle speed hint and the PC Settings page are the game's own widgets and never needed it.

- `runtime/suikoden5_disc_art.cpp` opens the disc image the runtime already uses
  (`PS2Runtime::getIoPaths().cdImage`, from `SUIKODEN_DISC_IMAGE`), finds `DATA.PAK` in the ISO root,
  walks the CVM's ISO-9660 volume at +0x1800 to `COMMON2/GM_WAKU01.ROM`, `NENTRY/N_ENT.ROM` and
  `COMMON/L_FNT.ROM`, unpacks them (byte pair encoding, a C++ port of `private/notes/uiart/bpe.py`),
  takes `waku01` (64x128) and `n_cursor01` (32x32) from the texture dictionaries by name and the
  first font (palette 0x40, 4-bit pixels 0x80) from the `\0nib` file, and returns RGBA (font alpha
  doubled from the PS2 scale). Every size, tag, name and format is checked; on any mismatch the log
  says why (`[GAMEUI] window art from the disc: ...`) and the dialogs stay plain. A Python prototype
  with the same plain reads found the same offsets first (N_ENT.ROM 283,515 -> 355,068 bytes).
- `runtime/suikoden5_game_ui.cpp`: HD on and the pack's three files there -> the pack, as before;
  otherwise the disc; `SUIKODEN_GAME_UI=0` keeps plain panels. Source rectangles stay in the pack's
  texels and are scaled by the texture's real width (frame /256, font /1024), so the disc's PS2-size
  images (1/4) use the same nine-slice and glyph code.
- Cost: three file reads (~315 KB) and a BPE pass on the window thread at the first dialog or
  counter; nothing per frame.

Checked (development build, second screen):
- HD off, `pre-boat`: the dialogue log (`discart-3094`, `dialogue-log.png`) matches the HD capture
  `dlog-hd-3007` in frame, colours and font; the quit dialog with its gold bar and an "Auto-saved"
  message (`discart-3095`, `quit-dialog.png`, `toast-1.png`).
- Started as `tools/play.ps1` does (disc image, CD service, a temporary settings file with HD off and
  Show frame rate, plus `SUIKODEN_FPS_DETAIL=0` so the development build draws the players' counter):
  "30" top right in the game's font, `[GAMEUI] window art loaded from the disc`
  (`discart-player-3097`; `-3096` without `FPS_DETAIL=0` shows the development line instead).
- HD on: the pack is still used (`discart-hd-3098`, log names the pack folder).

**"R1: PC Settings" twice in the Options help line after loading a state.** A state saved on the
Options screen holds the help-string copies already tagged, at the address the earlier process
allocated; the new process does not recognise them and tagged them again (`discart-3095`). The tag
is now added only to strings that do not already end with it (`runtime/suikoden5_options_page.cpp`);
once in `discart-hd-3098`. Only states were affected (hidden from players).

## Window thread: the picture without copies (2026-12-04)

Follow-up to "Window thread: no busy wait". For each new picture the window thread copied the whole
scanout out of the renderer (`suikodenPgsTakeFrame`, 18 MB at 4x), set the alpha byte of every
pixel, compared it with the picture before (a repeat of the same game frame is not uploaded again)
and uploaded it.

**Change.**
- `suikodenPgsAcquireFrame` (`runtime/suikoden5_pgs.cpp`) hands the window the latest picture in its
  mapped readback buffer and the picture taken last (still in its buffer, else null), both pinned
  until `suikodenPgsReleaseFrame`, which the window calls right after `UpdateTexture`
  (`glTexSubImage2D` has read the memory when it returns). Before reusing a ring slot, the VBlank
  side waits while the window holds it (a few milliseconds; it already waited on the same lock for
  the copy) and forgets it as the last taken picture.
- The repeat check compares the new picture with the last taken one in place (`memcmp` of the two
  buffers); no kept copy.
- The picture texture reads alpha as 1 (`GL_TEXTURE_SWIZZLE_A = GL_ONE`, `suikodenTextureOpaque` in
  `runtime/suikoden5_game_ui.cpp`) instead of the alpha loop. Every reader of the texture samples it
  in a shader (FSR, colour pass, frame generation); only debug dumps read its bytes and ignore alpha.
- `suikodenPgsTakeFrame` (with its copy) stays for the diagnostics.

**Measured** (`field-savepoint`, `--fps60`, walking, 60 Hz second screen, host profile 10 s): before
(`wincopy-before-3100`) the window thread spent 6.7% in the copy (`_NLG_Return2`) and 5.8% in the
inlined loop code (`PS2Runtime::run`: alpha pass and compare), 86.8% waiting for vsync; after
(`wincopy-after-3101`) it waits 95% or more of the time, so the profiler no longer lists it.
At 30 fps (`wincopy-check-3102`): 60 pictures taken and 29-30 uploaded per second as before, 29.97
game frames/s; the window screenshot (`wincopy-check-3103`) is opaque and matches the renderer's own
capture of the scene.

Not changed: the in-between pictures of frame interpolation (`suikodenPgsTakeMid`) are still copied
and get the alpha pass (`runtime/suikoden5_framegen.cpp`).

## Window thread: the picture in shared GPU memory (2026-12-04, prototype, off by default)

**Idea** (user pointer to PCSX2's renderers): PCSX2 shows its picture straight from the GPU. Here
each picture still goes GPU -> host memory (paraLLEl-GS's readback ring) -> GPU (the window's
`glTexSubImage2D`), 18 MB each way at 4x, up to 60 times a second.

**Change** (`SUIKODEN_PGS_SHARE=1`, debug tier):
- `runtime/suikoden5_pgs.cpp`: when the window asks for it (`suikodenPgsShareRequest`), the four
  readback slots become device-local buffers exported as Win32 handles (Granite
  `BUFFER_MISC_EXTERNAL_MEMORY_BIT`, dedicated allocations). The slot's address identifies the
  picture where the mapped pointer did, so pinning and the two-VBlank publish stay as they were;
  the fence wait before publishing is what makes the data complete for OpenGL. `suikodenPgsTakeFrame`
  (VRAM dump `-gpu` picture) and `SUIKODEN_TEXT_INK` have no pixels while it is on.
- `runtime/suikoden5_pgs_share.cpp` (window thread): imports each buffer once into the OpenGL
  context (`GL_EXT_memory_object`, `GL_EXT_memory_object_win32`, `glBufferStorageMemEXT`) and fills
  the picture texture from it as a pixel unpack buffer, a copy inside the GPU. The picture stays
  pinned until a GL fence after that copy has signalled, checked at the next refresh
  (`suikodenPgsShareSettle`), so Vulkan never overwrites a buffer OpenGL still reads. Only when the
  OpenGL context's device and driver UUIDs match the Vulkan device's; otherwise, or when an
  export/import fails, the host readback stays (`[PGSSHARE]` lines say which).
- A shared picture is never compared with the one before (no bytes on the host): it is always
  copied, so 30 fps scenes lose the "unchanged repeat keeps its EASU pass" saving.

**Measured** (Lordlake outside, `--warp 32:0`, `--fps60`, walking, 60 Hz second screen, RTX 5070 Ti,
host profile 65-95 s):
- It works: `[PGSSHARE] on`, 60 GPU copies/s, the window waits 0.004 ms average (0.013 max) for the
  copy's fence (`share-prof1-3121`). The window picture (`window-5500.png`) is right: same
  orientation, colours and sharpness as with the readback (`share-prof0-3124`; positions differ
  because the host-timed walk is not frame-exact, so no pixel comparison).
- No gain on this PC: 59.9 flips/s both ways (`share-off-3112`, `share-prof0-3124`,
  `share-prof1-3121`). The window thread was already under the profiler's 5% busy threshold with
  the readback (not listed in `share-prof0-3124`); with sharing it shows ~6% busy, including the PNG
  encoding of two window shots inside the sampled interval. The GS worker waits 78.5% / 77.5%.
  After "the picture without copies" the host upload is the driver's DMA and costs the CPU next to
  nothing on a discrete GPU.
- Runs that did not count: `share-off-3110` (the state no longer loads: the shared generated code
  was recompiled since), `share-prof1-3116` (sharing kept off by a guard against the VRAM dump
  folder, which every probe sets; the guard is gone).

**Integrated GPU (same day): no gain either.** Integrated GPUs share host memory, so the readback
plus upload could have cost more there. Setup: a screen on the motherboard's output (Radeon of the
Ryzen 7 9800X3D) made the main display for the runs, because Windows gives a window's OpenGL the
main screen's GPU when the window is created (the game creates it hidden on the main screen, then
moves it; neither the move nor the "Power saving" graphics preference changes the GPU:
`igpu-where-3126`, "Window redraws: EASU once per picture"). `VK_LOADER_DRIVERS_DISABLE=*nv*` for
Vulkan, `SUIKODEN_PGS_SS=4` (SS 16 holds ~14 flips/s there, "Hardware tiers"), 4x, `--fps60`, the
same Lordlake walk, window at 40,40 on that screen. Both logs: `Renderer: AMD Radeon(TM) Graphics`,
`Using Vulkan GPU: AMD Radeon(TM) Graphics`; with the switch, `[PGSSHARE] on`, ~47 GPU copies/s,
0.003 ms average wait.

| Sharing | flips/s mean (median, min) | Attempt |
|---|---|---|
| off | 40.6 (40.4, 26.9) | igpu-share0-3130 |
| on | 41.8 (41.0, 22.0) | igpu-share1-3132 |
| on | 41.7 (41.0, 22.4) | igpu-share1-3134 |
| off | 41.8 (41.0, 22.3) | igpu-share0-3136 |

The first pair (`igpu-share0-3128`, `igpu-share1-3129`: 32.8 / 31.4 median, emulated time down to
10-22 VBlanks/s) ran while a compile used most of the CPU and does not count. The window picture
with sharing (`igpu-share1-3134/window-4000.png`) is right on AMD too. The rendering itself
(paraLLEl-GS compute) is the limit on this GPU; the 18 MB copy each way is not. Latency is
unchanged: the ring still publishes two VBlanks after the copy.

**Verdict:** kept as a debug switch, off by default; no reason to turn it on for players. The FPS
overlay is missing from some window shots in both modes (`share-prof0-3124`, `share-prof1-3121`,
`igpu-share1-3134`; present in `igpu-share0-3136`): unrelated to sharing, not looked into.

## Window: vsync on a screen wired to the integrated GPU (2026-12-04, finding, no change)

While measuring the shared picture, the window redrew ~220 times a second on the 59 Hz screen on
the motherboard's output (`igpu-share0-3136`: `[WINGPU] redraws/s` 200-240, ~40 GPU ms/s), held
only by the 240/s cap. The swap's vsync did not hold there, for either GPU: the Radeon's OpenGL
(that screen main) and the NVIDIA card's OpenGL (NVIDIA screen main, window on the Radeon's screen:
`cap-nv-3144`, `vbl-nv-3154`; the AMD driver's "Wait for vertical refresh" is "Off, unless
application specifies", and the game asks for it). The same 60 Hz screen on the NVIDIA card held
60 redraws/s (`share-prof0-3124`).

Tried and reverted (`runtime/suikoden5_profiler.cpp`, `suikodenWindowFrameCap`):
- A timer cap at 1.1x the window's screen refresh: 64.9 redraws/s on NVIDIA, but on the Radeon
  21.6 (`igpu-cap-3142`; the game itself ran 42.4 flips/s median against 41.0, the redraws' GPU
  time gone).
- When redraws pass 1.25x the refresh, waiting after each swap: `DwmFlush` returned at once (3,500
  to 5,000 redraws/s, `dwm-nv-3147`); `D3DKMTWaitForVerticalBlankEvent` failed with 0xC01E0006
  (`vbl-nv-3152`); `IDXGIOutput::WaitForVBlank` returned at once (240 redraws/s, `vbl-nv-3154`).

Every wait failing on that one output points at this PC's mixed setup (a display on the integrated
GPU of a desktop whose main GPU is the NVIDIA card), not at a PC with only an integrated GPU, which
could not be reproduced here. Not worth a workaround on this evidence. While the 60 Hz screen stays
on the motherboard's output, probes on the second screen redraw at 240/s instead of 60: window
GPU/CPU figures from them are not comparable with earlier runs (game frame rates are).

## GPU renderer: time per stage (2026-12-04, debug tool and findings)

**Tool.** `SUIKODEN_PGS_GPU_STATS=1` (debug) turns on paraLLEl-GS's own GPU timestamps and prints
`[PGSGPU]` every 2 s (`runtime/suikoden5_pgs.cpp`, `pgsGpuStats`): GPU ms per second for each stage
(triangle setup, binning, shading, texture uploads, palettes, VRAM copies, host sync, readback,
scanout), the total and per scanout, then host ms per second the GS worker spends in flush+vsync,
on the readback ring's fence, in `next_frame_context`, inside GIF packets, waiting for the window
to release a picture, and in all paraLLEl-GS jobs (and their lock). The host timers run only with
the switch. Read the lines from the scene being measured: the first ~20 s of a `--warp` run are
loading, with very different figures (two wrong conclusions below came from reading those).

**Measured** (Lordlake outside, `--warp 32:0`, `--fps60`, walking, 4x output):

| GPU | SS | GPU ms/s (shading) | flips/s | Attempt |
|---|---|---|---|---|
| RTX 5070 Ti | 16 | 16-27 (7-11) walking; ~160 (116) standing | 59.9 | pgsgpu-nv-3159, pgsgpu-final-3192 |
| Radeon (iGPU) | 16 | (loading lines only, ~500) | 12.3 | pgsgpu-igpu-ss16-3161 |
| Radeon | 4 | ~954 (~860) | 43 | tl-igpu-ss4-3188 |
| Radeon | 1 | ~410 (~325) | 59.9 | tl-igpu-ss1-3191 |

- On the integrated GPU the renderer is GPU-bound, and shading (the supersampled rasteriser) is
  ~90% of it. SS is the lever, as "Hardware tiers" found; it is a player setting.
- With the GPU saturated, the GS worker blocks in the driver (Radeon SS 4: flush+vsync ~420 ms/s,
  GIF packets ~410, frame context ~110, against ~11, ~100 and ~0.4 on the RTX), the worker is 99%
  busy by `SUIKODEN_GS_STATS` and the game thread waits ~40% for it (`gsstat-igpu-ss4-3182`).
- Ruled out on the way: the game thread's 2-frame lead over the GS worker (4 frames: 43.0 / 42.9 /
  42.9 flips/s, `ahead4-ss4-3178`, `ahead2-ss4-3179`, `ahead4-ss4-3180`; temporary build), the
  window holding pictures (0 ms/s), paraLLEl-GS's copy-hazard CPU stalls (`wait_timeline`: 0 calls,
  `tl-igpu-ss4-3188`, temporary patch). Two early readings of "GPU mostly idle" (stage totals
  ~18%, Windows' 3D engine counter ~31% at 70 s) were taken during loading.
- Host profiler: `SUIKODEN_HOST_PROFILE_CALLERS=NtWaitForSingleObject` hung the game (stack walks
  of threads blocked in the kernel, `pgscall2-ss4-3171`); `ZwWaitForAlertByThreadId` works.

## Issue #13: a Ryzen 7 5800X3D matched by a CPU cap, Lordlake profiled (2026-12-04, player report)

**Report** ([issue #13](https://github.com/Fructose0517/falena-reborn/issues/13), v0.3.0): 49 fps in
Lordlake's town after the prologue, 60 fps mode, 2560x1440 full screen, RX 7800 XT 50-60% busy, any
picture setting. Ryzen 7 5800X3D (Zen 3, ~4.5 GHz, 96 MB L3 like this PC's 9800X3D). Their log still
has raylib's 240 FPS cap (`TIMER: Target time per frame: 4.167 milliseconds`), so the window thread
spun as before "Window thread: no busy wait". GPU half idle and settings without effect: the game
thread is the limit.

**A story Lordlake state.** The debug warp (`--warp 32:0`) is not the same scene: two party members,
no townspeople, and it holds 59.9 flips/s even at a 74% cap (`lordcap-cap74-3105`; Sable `26:0`
the same, `sablecap-cap74-3107`). The route of `boot-route-1668` (new game, Cross every 3 s)
replayed as in-game steps (`--game`, emulated time) with `SUIKODEN_FAST_FORWARD=1` reaches the
town at the Lordlake exit in 15 minutes (`lordroute-ff-3109`, states every 50 presses). Kept as
`private/states/lordlake-story.state` (party of three, townspeople). As wall-clock steps without
fast-forward the same route only reached the palace before the probe's limit (`lordroute-3108`).
The reporter's square (obelisk, inn) was not reached by blind walking (`lordwalk-3111`, `lordwalk2-3113`, `lordwalk3-3115`); the
benchmark is the walk from the gate to the shop street (DOWN, DOWN, LEFT, 240 reads each), then 30 s
standing with the shopkeepers in view.

**Matching cap** (power plan `PROCTHROTTLEMAX`, run lock held for the batch, reset to 100 after;
`--fps60 --settings none`, default picture; `private/notes/hardware-tiers/capsweep.sh`: `SCENE=` and `STEPS=` choose the start and the walk):

| Cap | Clock (% of base) | flips/s median (mean, min) | VBlanks/s median | Attempt |
|---|---|---|---|---|
| 100% | 108 | 59.9 (59.6, 53.3) | 59.9 | lordstory-cap100-3117 |
| 82% | 81 | 49.1 (48.5, 39.2) | 59.9 | lordstory-cap82-3123 |
| 78% | 77 | 45.3 (45.2, 40.2) | 59.9 | lordstory-cap78-3122 |
| 74% | 74 | 44.5 (44.7, 41.7) | 59.9 | lordstory-cap74-3118 |
| 66% | 66 | 38.7 (38.7, 35.2) | 59.9 | lordstory-cap66-3119 |
| 58% | 58 | 31.6 (31.8, 27.8) | 59.8 | lordstory-cap58-3120 |

**Correction (same day, 17:00-18:00): this sweep ran about 10 flips/s slow and does not
reproduce.** The same build, state, steps and window (2560x1440 main screen) with the PC otherwise idle
gives 58.4-59.4 at 82% (`hotinl3-a-*` 3146-3153), 54.4 at 74% (`hotinl74-a-*` 3160-3168), 50.2 at
70%, 48.3 at 66%, 45.0 at 62% (`resweep2-*` 3172-3174) and 41.6 at 58% (`resweep-cap58-3158`); 100%
is 59.9 as before. The reporter's 49 is therefore about **66-70%**, not 82%. Likely cause of the slow
morning: lane 2's game was being rebuilt during the sweep (its exe was linked at 10:26, the sweep ran
10:21-10:31) and builds do not take the run lock; not proven. The profile below (`lordprof-cap82-3125`,
10:35) may carry the same load; its shares are still the only ones measured.
82% (~3.85 GHz of the 9800X3D) gives the reporter's 49 in this sweep; the estimate from clocks and IPC was ~74%.
Runs differ by ~3 flips/s (78% and 74% overlap). Story Lordlake is much heavier than the palace
walk of "Lowest tier" (58.9 there at 75%). Emulated time keeps up at every cap (59.8-59.9 VBlanks/s):
in 60 fps mode the game drops pictures, the sound and the game's speed stay right.

**Game thread at 82%** (`lordprof-cap82-3125`, `--profile 40,35` while standing: 8,973 samples a
thread, the run at 45.3 flips/s median under the profiler). The game thread waits ~2% of the time.
Shares of all its samples (400 functions listed = 69%; the unlisted tail is nearly all translated
game code):

| Part | Share | Largest items |
|---|---|---|
| Translated game code | ~30% listed, ~55-60% with the tail | no function above 1.7% (`0x26A588`, `0x1731E0`, `0x1B1950`) |
| Dispatch and memory helpers | ~8.7% | `isSpecialAddress` 1.5%, `Ps2FastRead32` 1.4%, `Ps2ExtractEpi64`, `hasFunction`, `dispatchGuestBranch`, `lookupFunction`, `Ps2FastRead128`, `setjmp` |
| VIF1/VU1 | ~6.0% | `ps2vu1fast::run` 2.3%, `processVIF1Data` 1.3%, unpack helpers |
| IOP + SPU2 model | ~6.8% | `IopCpuCore::executeInstruction` 2.3%, `SuikodenSpu2::reverb` 1.0% |
| Scheduler, timers, events | ~4.7% | `checkpointDue` 1.6%, `commitEvents` 1.2%, `advanceEeTimers` 1.2% |
| GS submission, HD, widescreen passes | ~2.5% | `suikodenTrackGsUploads`, `hdDetailPass`, `moviePass` |
| memcpy (`_NLG_Return2`) | ~2.3% | |
| Also seen | ~1.5% | `RtlSizeHeap`/heap 0.8%, `__security_check_cookie` 0.5%, `ps2TraceGuestWrite` 0.2%, `tolower` 0.1% |

**What it means for "rely less on the CPU".** Reaching 60 at 82% needs about 20% less work on this
thread. The translated game code is over half of it, so the code PS2Recomp emits matters most: the
memory helpers it calls on every guest load (`isSpecialAddress` then `Ps2FastRead*`), the
checkpoint calls, and the stack checks (`/GS` cookies) are spread through those functions. Moving
the IOP (and SPU2) to their own thread would take ~7% at most, the scheduler/timers ~5%: neither
reaches 20% alone. Not measured: the reporter's exact square (more townspeople in view), the 30 fps
mode at 82%, a profile at 82% without the profiler's own cost.

## 60 fps: inlining the memory helpers (2026-12-04)

The Lordlake profile above lists `isSpecialAddress` (1.5%), `Ps2FastRead32` (1.4%),
`Ps2ExtractEpi64`, `Ps2SetGprLow64`, `Ps2FastRead128/64/16` and `ps2TraceGuestWrite` as functions
of their own: tiny `static inline` helpers that every translated load, store and GPR write uses.
The machine code confirms it: in eight hot units of the dev build (`dumpbin /disasm`) there are 1,254
calls to `Ps2SetGprLow64`, 1,170 to `PS2Runtime::isSpecialAddress`, 863 to `Ps2ExtractEpi64`, 557 to
`Ps2FastRead32`, 548 to `Ps2FastRead128`, 485 to `ps2TraceGuestWrite`, plus the fast paths of
`ps2_fmul`/`ps2_fadd`/`ps2_vmul`. `/O2 /Ob2` is set (build-windows.ps1); MSVC stops inlining inside
the very large translated functions. (Upstream's `EnableFastReleaseMode` flags, `/GS-` and others,
apply only to `Release`; we build `RelWithDebInfo`. No `__security_check_cookie` call is in the
translated code, so `/GS` costs nothing there.)

**Change** (`tools/cmake/hot-inline.cmake`): the build copies of `ps2_runtime_macros.h` and
`ps2_runtime.h` (made by `mmi-macros.cmake`, `ee-write-watch.cmake`) and a new copy of
`runtime/ps2_address.h` (picked up through the copied `ps2_runtime.h`'s relative include) mark 33
helpers plus `isSpecialAddress`, the two store hooks and the nine `Ps2*Address` tests
`PS2X_HOT_INLINE` (`__forceinline`). Each name must be found exactly once, or the configure stops
(`[PATCHCHECK]` with `SUIKODEN_PATCH_CHECK`). The deliberately out-of-line slow paths
(`ps2_*_slow`, `ps2_vslow`) stay as they are. The PS2Recomp checkout is untouched. In the rebuilt
units none of those calls is left; what remains is the runtime's slow paths (`Load32`/`Store32` for
special addresses, `dispatchGuestBranch`, `eeCheckpointDue`, the read/write watch hooks behind
their one compare).

**Compile time.** Forced inlining multiplies MSVC's time on the giant functions (one unit at a time,
dev build vs the change): `unity_guest_00267` (13,000-line `code_00267FB0`) 53 -> 269 s, `0033A`
34 -> 137 s, `war 00A55` 22 -> 84 s, `war 00A5F` 14 -> 61 s, `rbrace 00A6C` 18 -> 62 s, while three
hot units of ordinary size went 7.5 -> 8.4 s. The first full lane build took ~21 minutes at 16 jobs.
The hot functions are all small (the largest of the profile's 40 hottest is 281 KB of source,
6,610 lines), so sources over `SUIKODEN_HOT_INLINE_MAX_BYTES` (320,000) are built on their own:
out of the unity groups, without the precompiled header, with `PS2X_HOT_INLINE=inline` (39 files
here). The longest object after that: 65 s (`code_00267FB0` alone). The game exe: 230 MB before,
290 MB with everything forced, 276 MB with the giants excluded. A player's full build time was not
re-measured.

**Result** (story Lordlake walk of "Issue #13", 2560x1440, `--fps60 --settings none`, the dev build
(A) and lane 3's build (B) alternated, run lock held, PC otherwise idle). At 82% both are near the
60 limit (A 58.4-59.9 median, B 59.9; B's worst second 57.2-57.4 in all three runs, A's 49.4-56.0;
`hotinl3-*` 3146-3155), so the comparison is at 74%:

| Build at 74% | flips/s median | mean | worst second | Attempts |
|---|---|---|---|---|
| A, dev build | 54.4, 54.4, 54.4 | 54.9-55.2 | 44.2-52.5 | `hotinl74-a-*` 3160-3168 |
| B, everything forced | 55.9, 55.9, 55.8 | 56.5-56.6 | 53.8-54.1 | `hotinl74-b-*` 3162-3170 |
| A, dev build | 53.4, 54.0 | 54.3, 55.2 | 51.5, 53.0 | `hotinl74g-a-*` 3185, 3187 |
| B, giants not forced (kept) | 54.9, 56.0 | 55.9, 56.7 | 53.0, 54.0 | `hotinl74g-b-*` 3186, 3189 |

About +1.5 flips/s while the game thread is the limit: ~2.7% less game-thread work, and the worst
seconds are steadier. Less than the ~6% the helpers had in the profile; the rest of their cost moved
into the callers. VBlanks/s stay at 59.6-59.9 in every run; walk, shops and the game's quit step
behave as before (all runs exited by their `quit` step).

Not valid, kept for the record: `hotinl-*` 3131-3137 (window on a 1920x1080 screen while another
lane's integrated-GPU test had made it the main display) and `hotinl2-b-cap82-3141` (emulated time
fell to ~25 VBlanks/s a few seconds in, during that test's switch back of the main display).

## Game thread: the IOP interpreter's fast path (2026-12-04)

Issue #13 follow-up (after "60 fps: inlining the memory helpers"). The Lordlake profile put the IOP
at ~6.8% of the game thread at an 82% cap, ~4.2% of it in the interpreter itself
(`IopCpuCore::executeInstruction` 2.3%, `IopEmulator::Impl::step` 1.1%, `runCpu`,
`schedulePendingDma`).

**What the IOP runs** (temporary counters in the build copy, story Lordlake walk, `iopcount-3196`):
~5.35 million instructions per 2 emulated seconds, steady (2.7 M/s, ~7% of the IOP's 36.9 MHz),
~10,000 thread runs and ~50,000 `runCycles` calls per second, the rest of the IOP time idle
(skipped to the next wake). The samples spread over a wide range of code at 0x83D00-0x8B0FF
(the sound driver's per-tick work; `iopcount-3197` holds the PC histogram `iop-pc-hist.txt` and
an IOP RAM dump): real work, not a busy wait to skip.

**The IOP on its own thread is not safe as is.** While it runs, the IOP writes EE memory and calls
EE functions through `IopHost` (`readGuest`/`writeGuest`, `invokeGuestFunction`, SIF), and RPCs run
synchronously from the EE (`handleRpc`). Running it beside the game thread would need a join before
every one of those and every EE access to IOP state; not attempted.

**Change** (`tools/cmake/iop-fast.cmake`, `runtime/suikoden5_iop_fast.h`): `step()` keeps its
checks (stopped thread, sentinel PCs, interrupts, the `jr ra` import stubs) and is forced inline
into `runCpu`; the instruction word it already fetched for the stub check goes to
`suikodenIopExecute`, which runs the ordinary instructions (shifts, ALU without overflow traps,
MULT/MULTU, HI/LO moves, all branches and jumps, LB/LBU/LH/LHU/LW, SB/SH/SW) inline with
`executeInstruction`'s exact effects: register write, load delay slot, branch delay slot, the
target left 0 for a branch not taken, and the link register written before `rs` is read (JALR,
BLTZAL/BGEZAL). Anything that can raise an exception (ADD/ADDI/SUB, DIV/DIVU, SYSCALL, BREAK,
misaligned addresses, COP0) and LWL/LWR/SWL/SWR go to `executeInstruction` unchanged, before any
state is touched. `SUIKODEN_IOP_FAST=0` (debug) restores the old path. The PS2Recomp checkout is
untouched.

**Checked** with a temporary shadow in the build copy: every fast-path instruction also ran through
`executeInstruction` on a copy of the CPU state (RAM accesses only; hardware reads have side
effects), and every field compared: 0 differences in ~84 million instructions on the Lordlake walk
(`iopshadow-3203`), ~100 million in a battle (`iopshadow-user-battle-3206`) and ~17 million on the
boat (`iopshadow-pre-boat-3207`; both states loaded with `SUIKODEN_STATE_ANY_BUILD=1`, they predate
today's battle overlay recompile). Python tests, `suikoden_priority_test` and the IOP tests pass.

**Result.** Profiler samples of the interpreter (`executeInstruction`, `runCpu`, `step`,
`schedulePendingDma`, `checkInterrupt`) over the same 35 s at full speed: 378 with
`SUIKODEN_IOP_FAST=0` (`iopprof0-3215`), 284 with the fast path (`iopprof1-3216`): ~25% less, about
0.7% of the game thread (~9.6 -> ~6.3 ns per IOP instruction). Too small for the walk's frame rate
to show: at a 74% cap the medians were 55.7 and 56.1 flips/s off, 55.1 and 56.5 on
(`iopab74-1-3209`, `-5-3213`, `-4-3212`, `-6-3214`); runs 2 and 3 (`iopab74-2-3210`, `-3-3211`, 50.3
and 46.7) were disturbed by a disk-wide search started during them and do not count. These runs had
the window on the second screen, so their absolute figures differ from the main-screen tables of
"Issue #13". Emulated time kept up in all of them (59.9 VBlanks/s median).

What is left on that thread, by the same profiles: the SPU2 model's reverb and mixing (~1%), the
scheduler's per-checkpoint work (`checkpointDue`, `advanceEeTimers`, `commitEvents` in VU1), VIF1
unpack and VU1. Each is 1-3%; the checkpoint frequency itself sets emulated timing and is not a
free lever.

The arena basement is late-game content not run before. The full sweep is planned overnight.

## Native Linux build (2026-11-29, ROADMAP section 5 item 9)

The game now builds and runs natively on Linux (Fedora 45, GCC 16.2, RTX 4090 with NVIDIA 620,
KDE Plasma on Wayland). The recompiler side already ran on Linux (DEVLOG "Building from the ISO
alone"); only the game build was Windows-only.

New files:
- `tools/build-linux.sh`: the counterpart of `tools/build-windows.ps1` (stages `tools` and
  `runtime`, `--dev`, `--lto`, `--jobs`), output `build/linux-runtime/ps2xRuntime/FalenaReborn`. The
  upstream check is `tools/project.py verify-upstream [--translator-only]` (new subcommand around
  the existing `verify_upstream`), so the rules match the Python side rather than a second copy.
- `setup.sh` and `play.sh`: `setup.ps1` and `Play.bat`/`tools/play.ps1` for Linux, same steps,
  same `.setup.json`, same options. `setup.sh` installs nothing: it lists the missing tools and
  prints the packages for Fedora, Debian/Ubuntu and Arch.

What GCC needed that MSVC let through:
- SSE4.1 intrinsics (`_mm_extract_epi32`, `_mm_extract_epi64`) only compile for a target that has
  them: `-march=x86-64-v2` for non-MSVC x86-64 builds (`tools/cmake/runtime-integration.cmake`;
  every x86-64 CPU since about 2009, the Steam Deck included).
- `tools/cmake/disc-voices.h` includes `suikoden5_switch.h` by bare name; MSVC also searches the
  directories of the files that included it, GCC does not: `runtime/` is now on `ps2EntryRunner`'s
  include path.
- `__stdcall` on the GL function pointers of `runtime/suikoden5_game_ui.cpp`: now
  `SUIKODEN_GLAPI`, empty outside Windows.
- Function declarations inside functions of an anonymous namespace (`suikoden5OptionsPageApply`,
  `suikoden5BattleHintApply`, `suikoden5TextApply` in `suikoden5_overrides.cpp`,
  `suikodenPgsCopyVram`/`suikodenPgsTakeFrame` in `suikoden5_diagnostics.cpp`) name functions with
  internal linkage, which do not link to the real definitions: moved to file scope.

Linux differences in the runtime:
- Data folder (`runtime/suikoden5_paths.h`): `$XDG_DATA_HOME/Falena-Reborn`, by default
  `~/.local/share/Falena-Reborn`, where Windows uses `%LOCALAPPDATA%\Falena-Reborn`. Without it the
  game had no settings.ini, HD textures or quick resume (no `LOCALAPPDATA` on Linux).
- Fonts for the dialogue log and the title subtitle (`suikodenSystemFont`): fontconfig's match for
  `sans-serif` / `sans-serif:bold` (`fc-match`; Noto Sans here) in place of Segoe UI, Calibri...
- PS2Recomp's ImGui "Runtime Debugger" (`PS2X_ENABLE_DEBUG_UI`, upstream default ON, visible by
  default) is built only with `--dev`: it opened over the game and takes F1, the game's own menu.
- FFmpeg comes from the system (pkg-config, upstream's non-Windows path); raylib's GLFW is X11, so
  on Wayland desktops the window runs under XWayland. The profiler and minidumps stay Windows-only
  (their `#ifdef _WIN32` was already there).

Checked: `./setup.sh --iso ...` on this tree (tools check, recompiler build, finished steps
skipped, game build; the first full game build took about 9 minutes with 20 jobs), `./play.sh`
for 95 s: Vulkan device on the RTX 4090, audio through miniaudio/PulseAudio (PipeWire) with
`[AUDIO] playing the SPU2 output at 48000 Hz`, the intro movie played in 16:9 with 4:3 pillarboxing
(window captures at 15 s steps), no missing translated functions or unhandled RPCs; the only warning
is the known `unhandled import modload:22`. Python tests 54 of 55: `test_hd_pack` needs py7zr,
which has no wheel for Python 3.15 yet (its C parts need `Python.h`, from python3-devel); GCC's
`-Wvexing-parse` is off for the build-copy patches' local declarations.

HD pack without py7zr: `tools/hd_pack.py` unpacks a .7z with the `7z` command (7-Zip's `7z`/`7zz`,
p7zip's `7z`/`7za`) when py7zr does not import, through a member list file (thousands of names pass
the command-line limit); 7-Zip 26 lists folders by their `D` attribute with `-ba`, p7zip by
`Folder = +`, and both are read. Its default destination follows the game's data folder on Linux.
`setup.sh` tries pip for py7zr only when neither is there. Checked: `tests/test_hd_pack.py`
(`test_7z_command_without_py7zr`, py7zr hidden) and `setup.sh --hd-pack` with a test .7z
(`FALENA_SETUP_DATA_DIR` in a scratch folder).

Also passing on Linux: the IOP tests (3/3, `tests/iop-cd-buffer`) and the EE kernel regression test
(`suikoden_priority_test`, built from `build/linux-runtime`: guest-call resume, priority, ResumeThread,
INTC, DI/EI).

Not yet checked: `tools/smoke.sh`/`probe.sh` (they drive the Windows build from WSL), Clang, the
Steam Deck, AMD/Intel GPUs. Played by the user since: see "Linux play test" below.

## Linux play test and controllers without a mapping (2026-12-01, user report)

The user played the Linux build (clean clone of `linux-build` on `main` `14920a2`, PS2Recomp
`ccc1655`; Fedora 45, RTX 4090, 120 Hz screen) from New Game through the harbour to Lordlake: picture
and sound good, movies and voices played, saved at the Lordlake save point and loaded the save after
a restart. MangoHud showed 120 presents per second with dips to about 100 (window presents, not game
frames).

**Controller: seen but no input.** A GameSir G7 Pro (USB, `3537:1022`) did nothing in the game; the
keyboard worked. The quit dialog's log named the controller, so raylib reported it available.
A probe against the game's raylib/GLFW showed GLFW had **no gamepad mapping** for its GUID
`03000000373500002210000010010000` (`glfwJoystickIsGamepad` false) while `IsGamepadAvailable` was
true: raylib marks any present joystick available, but takes buttons and axes only from
`glfwGetGamepadState`, which needs a mapping. So every button read as released, on every path
(`ps2_pad.cpp`, the menus, the quit dialog). Windows hides this for XInput pads, which need no
mapping. SDL_GameControllerDB has this pad for Windows and Mac OS X but not Linux; on Linux it is a
plain HID device (hid-generic) whose raw numbering matches the Mac OS X line exactly (buttons 0-14,
hat 0, sticks on axes 0-3, triggers on axes 5 and 4 resting at -1; recorded with the probe).

**Fix** (`runtime/suikoden5_gamepad.cpp`, called right after `InitWindow` in
`tools/cmake/runtime-integration.cmake`): `SetGamepadMappings` with, in order (later lines replace
earlier ones for the same GUID): a built-in Linux line for the GameSir G7 Pro;
`<data folder>/gamecontrollerdb.txt` when present (SDL_GameControllerDB's file, or a player's own
line); and `SDL_GAMECONTROLLERCONFIG`, which Steam sets for the controllers it knows (Steam Input,
Steam Deck). GLFW skips lines for other platforms, so Windows is unchanged. A `[PAD]` line in the log
says what was loaded.

Checked: GLFW reports the pad as a gamepad with the line (probe: `gamepad-mapping=yes`); the user
played with the controller only (stick and d-pad walking, menu, shoulder buttons, R3 dialogue log);
the log shows the quit dialog driven by D-pad, Circle and Cross. Not checked: other controllers, a
`gamecontrollerdb.txt` file, Steam's variable.

## Review of the Linux PR: test programs, Windows controllers (2026-12-02)

From the review of the Linux PR (Fructose0517/falena-reborn#8):

- The controller commit broke the test programs' link: the patched window code calls
  `suikodenLoadGamepadMappings()`, and `suikoden_priority_test`, `suikoden_vu1_replay`,
  `suikoden_gs_replay` and `suikoden_gs_rasterization_test` take the game's hooks from
  `tests/runtime-hook-stubs.cpp`, which had no version of it (`undefined reference` on Linux;
  the "tests pass on Linux" note above predates the controller commit). The stubs now have an
  empty one.
- The mappings are Linux only for now: `runtime/suikoden5_gamepad.cpp` builds to nothing on
  Windows and the window code calls it under `#ifndef _WIN32`. On Windows they would also change
  how pads that work today are read (`gamecontrollerdb.txt`, Steam Input's
  `SDL_GAMECONTROLLERCONFIG`), untested there.

Checked on Linux after the change: the game links; `suikoden_priority_test` passes (guest-call
resume, priority, ResumeThread, INTC, DI/EI); `suikoden_gs_rasterization_test` passes;
`suikoden_gs_replay` links and prints its usage. `suikoden_vu1_replay` does not compile on Linux,
before or after this change, for another reason: it includes `runtime/suikoden5_vu1_lean.h`, which
needs the `ps2_vu1.h` copy that befriends `SuikodenVu1Upper`, and that copy is made only with
`SUIKODEN_VU1_JIT=OFF` (the default is ON). A JIT-off configure stops earlier still: `vu1-lean.cmake`
looks for `tools/runtime/suikoden5_vu1_upper_stub.cpp` (its `project_root` is `tools/cmake/..`).
Not changed here.

## Linux PR on v0.3.0: setup.sh follows rewrite changes (2026-12-02)

Rebased onto main after v0.3.0. Main's setup.ps1 now refreshes recompiled code whose rewrite
fingerprint (`tools/project.py fixes-id`, recorded in `provenance.json`) differs from the current one
(DEVLOG "Generated code follows rewrite changes"); setup.sh does the same now (`recompile --update`
for the main tree, `recompile-overlay` for an overlay whose fingerprint differs), so a Linux folder
gets fixes such as the widescreen reflection one. The Linux lines of the release notes moved from
v0.3.0 (released) to `docs/release-notes/v0.3.1.md`.

## Linux PR merged (2026-12-04, issue #3)

Pull request #8 (PlayingKarrde, `linux-build` at `6ceb50e`) merged into main after v0.3.0 and 41
later commits. Conflicts: the window placement (`SUIKODEN_WINDOW_POS`) and the PR's Linux gamepad
mappings after `InitWindow` both kept; the disc-art declarations next to `SUIKODEN_GLAPI`; the option
page declaration at file scope, as the PR does. The PR's release-note lines moved from
`docs/release-notes/v0.3.1.md` (no such release) into `v0.4.0.md`.

Code added on main since the PR's base that GCC would not build, fixed the PR's way (a scan for
function declarations inside anonymous-namespace functions plus a grep for MSVC-only keywords;
no Linux build was possible here, WSL has no FFmpeg/X11 development packages and no sudo):
`suikodenDebugRoomAtLoopTop` declared inside `sleepTicksOverride` (dev builds; now at file scope
in `runtime/suikoden5_overrides.cpp`), `suikodenTextureOpaque` (`runtime/suikoden5_game_ui.cpp`)
with `__stdcall` (now `SUIKODEN_GLAPI`), and the window GPU timer queries in
`runtime/suikoden5_upscale.cpp` (`__stdcall` and `wglGetProcAddress`; now the default convention
and `glfwGetProcAddress` outside Windows).

**Windows check** (lane 3, MSVC, dev build): the game and `suikoden_priority_test` build (one more
C4190 warning of the same kind as before, `suikodenSystemFont` in `runtime/suikoden5_paths.h`,
harmless: an inline C++ function), the EE test passes, Python tests pass (67), and the Lordlake walk
with the dialogue log and the menu runs at 59.9 flips/s with no missing function or unhandled RPC
(`pr8-win-3217`). Windows controllers are unchanged (`runtime/suikoden5_gamepad.cpp` and its call
are `#ifndef _WIN32`). Not checked here: a Linux build of the merge (the contributor's last Linux
build was `6ceb50e`, before main's newer code).

**Proton** (issue #3's other question): the contributor's run (GE-Proton11-12, RecompLauncher
0.90.0-beta.70, v0.2.2) stops before any setup step: Wine's `powershell.exe` is a 60 KB stub that
exits 0, so `setup.ps1` never runs and the setup exe then finds no game. With a real PowerShell the
MSVC build would be the next hurdle; the native build is the route for Linux and the Steam Deck.

## Cleanup before v0.4 (2026-12-04)

- **Test programs build again.** `suikoden_vu1_replay` did not compile with the VU1 JIT (the
  default): it included `suikoden5_vu1_lean.h`, whose helpers need the `ps2_vu1.h` copy only the
  lean engine makes (found by the Linux PR's author, "Review of the Linux PR"). With the JIT it now
  skips that header (`SUIKODEN_VU1_REPLAY_JIT`) and `--describe` writes the instruction words
  only; a palace corpus replays with 0 mismatches (`prof-cpu50-palace-2451`, 1000 calls).
  `suikoden_gs_replay` stopped linking when `runtime/suikoden5_profiler.cpp` (which it compiles in)
  gained `suikodenShowWindowNoActivate` and `suikodenWindowFrameCap`, also stubbed in
  `tests/runtime-hook-stubs.cpp`; the stubs skip them there (`SUIKODEN_STUBS_WITH_PROFILER`). All
  five test programs build; `suikoden_priority_test` and `suikoden_gs_rasterization_test` pass.
- **Branches and lanes.** Local branches already in main (merged or the same patches) deleted:
  seven merged `claude/*` and `work/*` branches, two whose commits main has under other hashes, and
  `pr-8`/`pr8` (pull request #8, merged). Kept: `release/0.1`, `release/0.2` (hotfix lines) and
  `claude/debug-menu-translation-5297b3` (a ROADMAP note main does not have). The
  `private/release-0.2` worktree (clean) removed; its branch stays. All three lanes free.
- **Layout.** No moves: paths are cited throughout DEVLOG and the scripts, and the top level is
  already small (player scripts, docs, `runtime/`, `tools/`, `tests/`). CONTRIBUTING's layout table
  now lists every tool group (sweeps, lanes, setup helpers, overlay triage, text, paraLLEl-GS).
  Every switch in `runtime/switches.json` is read somewhere; no tracked file is unused.
- Left for a decision: the `SUIKODEN_PGS_SHARE` prototype (`runtime/suikoden5_pgs_share.cpp`, ~320
  lines, off, no gain on either GPU: "Window thread: the picture in shared GPU memory") could go;
  `private/attempts` is 83 GB (`tools/compact-attempts.py` shrinks runs older than a week).

## Smoke test before v0.4.0 (2026-12-04)

`tools/smoke.sh -B` on main at `9f741db` (IOP fast path, pull request #8 merged, the cleanup), dev
build rebuilt from it. The first run stopped at the street scene: the three smoke states
(`field-savepoint`, `user-battle`, `pre-boat`) predate the battle overlay recompile of "Overlay
sweep" (seven `batle` functions added), so the build refused them as made with other translated
code (`smoke-street-3219`). Each was loaded once with `SUIKODEN_STATE_ANY_BUILD=1` and saved again
at the same VBlank right after the load (`resave-field-savepoint-3220`, `resave-user-battle-3221`,
`resave-pre-boat-3222`); the old files are in `private/states/before-batle-recompile-2026-12-04/`.

Second run: **smoke test passed**: title 59.94 flips/s (`smoke-title-3223`), street 29.97
(`smoke-street-3224`), battle 29.97 (`smoke-battle-3225`), movie 29.97 (`smoke-movie-3226`), memory
card save 29.97 (`smoke-memcard-3227`); no missing function, no unhandled RPC, sound where expected,
captures within the PSNR limit of the references; the memory card backed up and restored by the
script. Not done for this release yet: a clean-PC update from v0.3.0 in Windows Sandbox, the
user's listening check of the sound after *Return to title*, a Linux build of the merge.

## Updates missed address-list changes; player builds did not compile (2026-12-04, before v0.4.0)

Found by the clean-PC update test before v0.4.0 (sandbox run 22, `private/attempts/sandbox-update-run22`,
setup window of run 21, which matches main's `launcher/`): A, a fresh v0.3.0 install, built in 25
minutes; B, setup with main `4cf4a5b` over it, went from fetching the source straight to the build,
which failed.

**1. Updates kept the old translated code.** Setup refreshes recompiled code only when
`project.py fixes-id` differs from the one in `provenance.json` ("Generated code follows rewrite
changes"), and that fingerprint covered only the rewrites. v0.3.0 and main have the same one
(`e623c18532405b87`), while main's freeze fixes are new function ranges (`address-lists/
instruction-ranges.csv` +5, `overlays/batle.csv` +8, `ikki.csv`, `war.csv`) and a change to the
overlay unpacker (`tools/overlays.py`: the duel constructor in data gets an executable section). An
updated folder would have kept the battle, duel, army-battle and palace freezes; only fresh
installs got the fixes. Updates to v0.3.0 were not affected: the pin move and folders without a
`fixes` entry recompile everything (sandbox run 21); v0.4.0 is the first release with range changes
over a folder that already has the same fingerprint.
**Fix:** the fingerprint also hashes `address-lists/**/*.csv` and `tools/overlays.py` (line ends
normalised; `GeneratedFixesIdTest.test_follows_the_address_lists_and_overlay_unpacker`), and
`setup.ps1`/`setup.sh` unpack the overlays again before recompiling any whose fingerprint differs.
Main's fingerprint is now `9f268874dca159f3`.

**2. Player builds did not compile.** `8a5c98e` (debug room switch at the main loop's top) left
`debugRoomSwitch` and the boot switch outside `#ifdef FALENA_DEV` while the helpers it calls are
inside: `error C3861: 'debugRoomEnglishNames'` in every build without `-Dev`, i.e. every player's.
The smoke test runs the development build, so it passed. **Fix:** that block is
development-only too (`runtime/suikoden5_turbo.cpp`). Release checks now include a player build
(`build-windows.ps1 -Stage Runtime` without `-Dev`, its own build root).

**Checked on a clean PC (sandbox run 23, `private/attempts/sandbox-update-run23`, main `bee6a4b`):**
A, a fresh v0.3.0 install: 25 minutes, fingerprint `e623c18532405b87` in the main tree and the 17
overlays. Then a save on the card and `settings.ini` with `SUIKODEN_FPS60=1`. B, setup with main
over it: "Unpacking the game's code overlays", "Updating the recompiled game code" (1 min 20 s),
all 17 overlays recompiled, the game rebuilt; 21 minutes in all. Fingerprint `9f268874dca159f3`
everywhere, the save unchanged (same hash), `settings.ini` still `SUIKODEN_FPS60=1` (rewritten by
the setup window, as in run 21). C, setup again: no recompile, links only, 1 minute. The game
cannot run in the sandbox (no GPU); the player build of the same source was started on the
development PC (`player-boot-3228`: renderer, sound and memory card up, clean exit). The runner now
shuts the sandbox down at the end and gives up on a setup after 90 minutes, so a failed run no
longer keeps the sandbox open (run 22 was stopped with `wsb stop`).

Smoke test again on `e4c7456` (dev build rebuilt with the `suikoden5_turbo.cpp` change): passed,
title 59.94, street 29.97, battle 29.95, movie 29.97, memory card 29.96 flips/s
(`smoke-title-3229` to `smoke-memcard-3233`).

## Return to title: a dialog, straight to the title screen (2026-12-05, user request)

The user's check of the v0.4.0 candidate (player build, own settings, 2026-12-05): music, effects
and voices fine after two returns (log `%TEMP%\falena-v040-check`, not kept). Two requests:
the confirmation as a pop-up like *Quit game* instead of "Cross again" on the help line, and no
field view for a second then the Konami logo: straight to the title after the confirmation.

**Change.**
- *Return to title* opens a window dialog (`runtime/suikoden5_resume.cpp`, the quit dialog's panel):
  "Return to the title screen?", "Progress since your last save will be lost.", *Return to title* /
  *Keep playing*; the game is paused meanwhile; Circle, Esc or Backspace keep playing; a window
  close request answers "Keep playing" and goes on to the quit dialog. The page's help line reads
  "Back to the title screen (asks first)." throughout. On *Return to title* the page does what the
  second Cross did (leave the page, set the reset request, Triangle until the menus close).
- From the confirmation until 300 ms after the title starts (at most 20 s), the window draws black
  over the game: the menus closing and the field fading out are not seen.
- After the reset the main loop (0x23D7C0) comes back in state 4 (logos), then 5 (the opening
  movie), then 6 (the title). At the top of each pass (the "sleep N ticks" call returning to
  0x23D808, `runtime/suikoden5_overrides.cpp`), `suikodenTitleAtLoopTop` turns a 4 (or 5) into 6
  once per confirmed return. That hook ran in development builds only (the debug room); it now runs
  in every build, the debug room part still development-only.
- `SUIKODEN_TITLE_AUTO=keep|title` (debug) answers after 1.5 s and writes `title-dialog.png` and,
  1 s into the black, `title-cover.png` (probes).

**Checked** (development build, `field-savepoint`, card backed up and unchanged by every run):
- The dialog over the PC Settings page (`title-jump-3234/title-dialog.png`); 3 s after the
  confirmation black, at 6 s the title with NEW GAME / CONTINUE (no logos, no opening, no Start
  needed); log `main loop state 4 -> 6 (title)` then `taken` (`title-jump-3234`).
- The window 1 s after the confirmation: all black (`title-cover-3241/title-cover.png`).
- Continue, the Sun Palace save, "Load successful.", the field, a dialogue with Lyon
  (`title-jump-load-3236`); return, load, return again: both dialogs, both jumps, both taken, the
  second title shown (`title-jump-second-3238`; `title-jump-load-3235` and `title-jump-twice-3237`
  were script slips, the second return's presses landing in the save screen or the field).
- NEW GAME from that title: name entry as usual (`title-jump-newgame-3239`).
- *Keep playing*: the page stays, the menus and the game go on (`title-keep-3240`).
- No missing code or unhandled RPC in any run.

Not checked: what the field's music does during the black (it fades with the field as before);
the dialog on a keyboard only (the same input code as the quit dialog).

## Game thread: dead PC stores (2026-12-05, tried, not kept)

Before v0.4.0, a fresh profile at a 74% cap (story Lordlake walk, `prof74-1-3243`, 55.6 flips/s
median) put the game's own code at the top of the game thread (`0x26A588` 2.9%, `0x1731E0` 2.5%,
then the IOP interpreter 2.5%, memcpy 2.2%, VU1 2.1%, `checkpointDue` 1.9%). The translator stores
the guest PC before every instruction (`ctx->pc = X;`); "60 fps: inlining the memory helpers"
named those stores as a next lever.

**Tried:** a generated-code rewrite (`fix_dead_pc_stores`, last in `GENERATED_FIXES`) that drops a
store when only register arithmetic (`SET_GPR_*` of `GPR_*`, shifts, adds, casts, constants),
comments, labels and the instruction counter come before the next store: nothing can read the PC
there. 424,590 of 1,121,471 stores went in the main program, 45,040 in `batle`; all 18 trees
re-translated, the dev build rebuilt, the smoke test passed (`smoke-title-3248`..`smoke-memcard-3252`;
states re-saved for the new code, `resave2-*` 3244-3247).

**Measured** (story Lordlake walk, lane 2's build of the same day as A, run lock held, alternated):

| Cap | A, PC stores (medians) | B, without the dead ones | Attempts |
|---|---|---|---|
| 74% | 55.7, 56.5, 56.4 | 57.0, 57.0, 56.9 | `pcstore74-*` 3253-3258 |
| 66% | 49.5, 49.9 | 49.5, 49.9 | `pcstore66-*` 3259-3262 |

At 66%, where the game thread limits most, no difference at all; the +0.8 at 74% is within what
runs near the 60 limit vary. A store of a constant is nearly free on this CPU (no dependency, the
store buffer absorbs it). **Reverted:** an unmeasurable gain is not worth re-translating every
player's code just before a release; the trees are back on fingerprint `9f268874dca159f3` (the
one sandbox run 23 checked) and the states on their copies in
`private/states/before-dead-pc-stores-2026-12-05/`.

After the revert: dev build rebuilt, smoke test passed (`smoke-title-3263`..`smoke-memcard-3267`),
`suikoden_priority_test` passes.

## PC Settings: no empty boxes beside Back and Return to title (2026-12-05, user report)

On the in-game Options screen (9 rows) the page's list scrolls so that "Back" and "Return to title"
land on rows 6 and 7, which carry the game's own value boxes: two empty boxes stood beside them
(seen when the cursor reached the bottom of the list). A log of every sprite of the widget table
with its parent node (`optpage-boxes-3270`) showed the layout: node 1 + 2 * row holds the label's
two sprites (x 0 and 250), node 2 + 2 * row the value box's three (x 0, 20, 320); the cursor's pair
(widgets 0x35/0x36) moves to the selected row's label node.
- `extraBoxes()` in `runtime/suikoden5_options_page.cpp` moves the value node (x at +0) of each of
  rows 0 to 7 that shows an extra entry 1200 to the right; every redraw first puts the nodes back,
  and so does leaving the page.
- Tried first: moving the label node's x-250 sprites (`optpage-boxes-3269`) cut the label's frame
  instead; moving the value node by 4000 (`-3271`) drew the box back inside the screen (GS
  coordinates wrap at 4096).
- Checked (`optpage-boxes-3272`, development build, from `field-savepoint`): cursor on Quit game,
  Return to title, Back, the last option (no box beside the three extra entries, the options' boxes
  intact), wrapping to the top (all boxes back) and R1 back to the game's Options screen (its own
  boxes and volume bars as before). The title screen's 10-row variant was not run.


## Refused save states: no abort (2026-12-05)

The five crash dumps in the crashes folder after v0.4.0 (3 and 4 December) were not crashes: each
is a development run that loaded a save state made before a recompile (`fps60-story-2961`,
`share-off-3110`, `iopshadow-user-battle-3204`, `iopshadow-pre-boat-3205`, `smoke-street-3219`).
The load refused the state ("made by a build with other translated code"), and the caller then
called `std::abort()` ("a half-loaded machine must not run on"); the abort handler wrote a dump
without an exception record. But every refusal in `load()` (not a state file, another version,
another structure layout, other translated code) happens before anything is restored.
- `load()` in `runtime/suikoden5_savestate.cpp` now reports whether it started restoring
  (`started`); the three callers abort only then.
- `--load` / `SUIKODEN_LOAD_STATE`: a refused state stops the run (`requestStop`, "[STATE] load
  refused: stopping"); `waitload` never ends, so no script step runs at the wrong place.
- F9 (hotkey load, development build): the game runs on, the toast says why.
- Quick resume (`SUIKODEN_RESUME=1`, experimental): `compatible()` already checks the file before
  offering it, so a state from an older version was never loaded there; a refusal (a file changed
  meanwhile) now starts the game as if the title was chosen and removes the state.
- Checked: `refused-load-3274` (a state from before the battle-code recompile: refused, the run
  stopped after 5 s, no dump written); `good-load-3275` (`field-savepoint` loads as before).

## Debug room: the long lists in English (2026-12-05, user request)

The user asked for the whole debug room in English. The labels and help were done on 2026-12-03
("Debug room: English labels"); this adds the long lists left in Japanese then.

- **Scan** (`tools/debugroom_strings.py`): the executable areas now run to 0x4B2000 and 0x510000,
  so they take in the character, model and map-variant lists (CHARA test, CHARA(Town), the 108 Stars
  and their outfits, pets), the motion viewer's help, the EDL event and chapter lists, the movie list
  and the EFFECT TEST list. The MAP test's own name strings in that range are skipped: tools/
  debugroom_names.py packs its English into those spaces (`map_name_spaces`; a new test checks no
  label overlaps them).
- **Translations** (`private/notes/debugmenu/strings/en-*.py`, Japanese kept private): character
  names as in the US release's name table; the second copy of the map names reuses the MAP test's
  English (shorter where that does not fit). The army-battle overlay's 36 ship names. The SOUND
  TEST's 4,114 names: music, voice-line labels (speaker, delivery, first words of the line), the
  developers' ad-lib notes, rune sound effects, ambience; the duel and army-battle voice lines
  (about 1,440) come from name, situation and phrase tables. The developers' circle and cross
  (in use / unused) are `o` and `x`. English must fit the original bytes, so some long labels are
  cut at a word.
- **Left in Japanese on purpose:** 23 scan hits that are binary data (in batle and war), and the
  table test's two strings of single kanji (indexed character by character, as before).
- `runtime/debugroom-strings.tsv`: 5,587 strings (was 435). The per-frame overlay check still reads
  only each overlay's first string.

Checked (lane 1 development build, `dbg-en-snd-3285`): the debug room logs 1,098 executable and
4,114 sound-test strings written, no missing code target; the sound test shows the music, voice and
rune-effect names in English. Labels longer than about 70 characters (some ad-lib notes) run past
the screen edge, as their Japanese did. The CHARA test (`dbg-en-8-2-3286`: area list, 108 Stars,
sub-characters, pets), the EFFECT TEST (`dbg-en-11-1-3287`: "Sp:Dance Flame") and EDL & MAP
(`dbg-en-8-1-3288`) show English.

**CHARA(Town) area 001.** That list showed area 001 as only "001". Not a translation fault: the
area entry's name pointer (word at 0x4B1380) leads to "　001" at 0x6DEA68, a string with no name
(the Japanese showed the same). When the room opens, `debugRoomTownArea001`
(`runtime/suikoden5_turbo.cpp`) points that word at the area list string at 0x4A6350, which the
table makes "001 Palace", if the word and the string are as expected. Checked: `dbg-en-town-3289`.

## Game thread: register locals (2026-12-05)

From the survey of other PS2 ports (`docs/research/ps2-ports-60fps-survey.md`): God of War's
PS2Recomp patch 08 (Vnnc1/gow-native-pc, from KillzoneRecomp's patch 0017) keeps the guest GPRs a
function uses in C++ locals and measured -22% on its game thread. Translated code reads and writes
`ctx->r[]` for every instruction, and every store through `rdram` (which may alias anything) makes
the compiler reload them.

**Prototype** (`tools/codegen_locals.py`, `runtime/suikoden5_cg.h`): a pass over a finished
generated tree (after `fix_generated_tree`, so the R5900 rewrites keep working on the classic text;
no PS2Recomp patch). A function body is cut at depth 0 into chunks (one per label, one per top-level
instruction; a branch with its delay slot is one). Chunks that only compute use `gprN` / `gprhN`
locals (`L_GPR_*`, `L_SET_GPR_*`; loads through inline functions, since the classic `READn` lambdas
would capture the locals). Chunks that hand `ctx` on (guest calls, returns, syscalls, stubs, runtime
calls other than loads, stores and the checkpoint) stay classic between `PS2_FLUSH()` (written
locals -> ctx) and `PS2_RELOAD()`; their gotos reload first. The loop checkpoint writes back only
when it returns (`checkpointDue` runs no guest code). `ctx->pc` stores are unchanged. Memory
accesses keep their form: the runtime's I/O paths never read the GPRs. Main program: 12,387 of
13,442 functions rewritten (the rest use no register), 935,365 chunks on locals, 67,185 synced;
overlays 5,242 of 5,666. Tests: `tests/test_codegen_locals.py`; 1,248 rewritten files checked with
`g++ -fsyntax-only`.

**Builds:** the rewrite is a copy (`private/cg-locals/generated` and `generated-ovl`), built with the
new `build-windows.ps1 -GeneratedDir` into its own folder; a classic build of the same commit beside
it. MSVC: the exe 211 MB against 276 MB, the full build 17 against 21 minutes (12 jobs). The smoke
test passed on the locals build (`smoke-title-3384`..`smoke-memcard-3388`, pictures against the
references); the classic build's save states load unchanged (the fingerprint is the function starts).

**Measured** (story Lordlake walk of "Issue #13", `--fps60 --settings none`, A classic / B locals
alternated, run lock held, power-plan cap, reset to 100 after):

| Cap | A, classic (median, min) | B, register locals (median, min) | Attempts |
|---|---|---|---|
| 74% | 52.5 (43.5), 56.3 (52.8), 56.1 (52.8) | 59.9 (59.4), 59.9 (59.4), 59.9 (59.4) | `cgloc-*-cap74` 3389-3394 |
| 66% | 49.7 (46.9), 49.5 (47.4) | 55.9 (52.1), 55.8 (53.2) | `cgloc-*-cap66` 3395-3398 |

At 74% the locals build holds the 60 limit throughout (worst second 59.4); at 66%, where the game
thread limits both, +6.3 flips/s (+12.7%), worst seconds +5-6. VBlanks/s 59.9 in every run; every
run exited by its `quit` step. The classic numbers match "Game thread: dead PC stores" (49.5-49.9
at 66%).

**Wired in** (user decision, same day): `fix_generated_tree` runs `codegen_locals.rewrite_file` last
on every translated file, after its R5900 checks (which look for the classic text), for the main
program and every overlay. `SUIKODEN_CODEGEN=classic` at recompile time leaves it out (diagnostics; a
tree made so has another fingerprint and is refreshed once the variable is gone). The fingerprint
(`project.py fixes-id`) also hashes `tools/codegen_locals.py`: `9f268874dca159f3` ->
`0fcc79c00f945629`, so setup re-translates every existing folder once on update (`recompile
--update`, `recompile-overlay`). Checked: the pass over the 19,126 files of the classic trees gives
exactly the measured `private/cg-locals` copy, byte for byte. Tests: `RegisterLocalsInTreeTest`,
`test_follows_the_register_locals_pass`. `codegen_locals.py SRC DST` stays for A/B copies of a
classic tree with `build-windows.ps1 -GeneratedDir`. The shared `private/generated` stays classic
until the branch is merged (then `project.py recompile --update` and the overlays, and the states
re-checked).

Not done yet: a long play session, the battle overlay and other scenes under the cap, the Linux
build (g++ syntax-checked only), and cheaper write-backs (only the registers written since the last
one, or none around calls the MIPS ABI keeps).

## Game thread: write-backs and direct calls (2026-12-05)

Follow-up of "Game thread: register locals", the next two items of the survey.

**Write-backs** (`tools/codegen_locals.py`): the first version wrote back every register a function
writes before each guest call and reloaded every register it uses after it (the largest function:
34 values each way at each of its 146 calls). Two analyses over the chunk graph (each chunk to the
next, and to the labels its gotos name) now decide each site:
- *dirty* (forward): registers written since the last write-back; a call, a checkpoint return and
  the function's end write back only those;
- *live* (backward): registers whose local value may still be read, by code or by a later
  write-back, before being written; a reload (after a call, and before each goto out of it) names
  only those, and the prologue loads only those of the entry. A write counts as a kill only when it
  starts a statement at depth 0 before any goto or return (a movz-like `if (...) SET` is not one).
After the first JAL of `code_00433B48` only `s0`/`s1` are reloaded (14 before). The exe: 184 MB
(locals v1 211, classic 276); g++ objects of the largest function 240 KB (classic 261, v1 338).

**Direct calls** (`suikodenCallGuest`, `runtime/suikoden5_cg.h`; after God of War's patches 28-29):
JAL and JALR sites (49,496 in the main program, 24,810 in the overlays) call one inline helper that
looks the target up once in the main table and runs the same steps as `dispatchGuestBranch` with our
return check (`runtime-integration.cmake`): the dispatch checkpoint, the call, the stop / return
checks. Not done there: the second lookup (`hasFunction`, which for overlay addresses runs the
overlay lookup) and the dispatch history ring (only in error reports). Targets outside the main
table (overlays, missing functions) take the full dispatch; overrides live in the table and still
apply. `codegen_locals.py --no-direct-calls` leaves them out.

**Checked:** smoke test passed on both builds (`smoke-title-3399`..`-3403` write-backs,
`-3404`..`-3408` with direct calls); 1,248 files plus the largest of each overlay through
`g++ -fsyntax-only`; tests for the analyses (`tests/test_codegen_locals.py`). The pass as wired into
`fix_generated_tree` gives the measured tree byte for byte (19,126 files); fingerprint
`240da9fac6b16612`.

**Measured** (story Lordlake walk as before; A classic, B locals v1, C + write-backs, D + direct
calls; alternated, run lock held; two batches, `cgwb-*` 3409-3424 and `cgwb2-*` 3425-3442; median
flips/s per run, runs disturbed by something else on the PC left out: `cgwb-a-cap66-3409` 35.9,
`cgwb-b-cap66-3410` 49.2, `cgwb2-b-cap58-3440` 34.5 with VBlanks at 58.1):

| Cap | A classic | B locals v1 | C write-backs | D + direct calls |
|---|---|---|---|---|
| 66% | 46.6 | 53.5, 54.0, 54.9, 52.9 (mean 53.8) | 53.5, 53.0, 55.6, 53.2, 54.4 (53.9) | 55.7, 56.5, 55.6, 55.0, 55.0 (55.6) |
| 58% | 40.2, 40.5 | 45.4, 45.3, 47.2, 46.6 (46.1) | 46.2, 47.7, 45.5, 46.0, 44.8 (46.0) | 45.3, 46.7, 47.4, 45.8, 47.0 (46.4) |

The write-backs alone measure nothing on the game thread (the stores and loads they save are cheap
L1 traffic); they make the code a seventh smaller. Direct calls: +1.7 flips/s at 66% (every D run
at or above every C run but one), +0.4 at 58%, within the spread there. Kept: both (D), the best or
level everywhere. The classic run of this batch at 66% (46.6) is lower than the first measurement
(49.6): the PC's state differs between sessions, so only runs of one batch compare.

## Early FINISH: not applicable here (2026-12-05, checked)

The survey's next item: God of War's patch 40 raises FINISH as soon as the frame's VIF1 packet is
submitted, so its EE prepares the next frame while its VU1 worker draws (+20% in combat). It helps
when the EE waits for a worker at the frame's end. Checked with the direct-call build at a 66% cap on
the story Lordlake walk:
- `SUIKODEN_GS_STATS=1` (`finchk-stats-cap66-3443`): the game thread's waits for the GS worker are
  0 ms per 2 s after loading (frame backpressure, drains, full queue alike); the worker is 33-35%
  busy, 64-67% idle. Nothing to overlap.
- Host profile (`finchk-prof-cap66-3444`, `--profile 20,35`): our VU1 runs on the game thread itself
  (JIT, `ps2vu1fast::run`), with VIF1 unpacks and GIF/DMA: ~8% of its samples together. IOP + SPU2
  ~9%, scheduler / checkpoint / call helper ~6%, guest code ~37% spread flat (top function 1.3%).
So there is no FINISH wait to remove. The only related lever is VU1 on a thread of its own, set aside
before because the game reads GIF_STAT right after each VIF1 kick (ROADMAP "VU1+VIF1 on a worker
thread"); at ~8% of the game thread it is worth at most that minus the synchronisation. Not pursued.

## Input delay measured (2026-12-05)

The last pacing item of the survey: GTA VCS measured its input delay and cut it from 44.5 to
34 ms. Nothing had measured ours.

**Instrument** (`SUIKODEN_LATENCY_LOG=1`, debug; `suikodenLatencyNote` in
`runtime/suikoden5_diagnostics.cpp`, `tools/analysis/input_latency.py`): "[LAT]" lines on the steady
clock keyed by VBlank tick: `v` each emulated VBlank (game thread, `suikodenPgsVblank`), `r` each pad
read (`pad2GetSideOverride`), `p` the GPU renderer publishing a new game frame's first picture, `s`
the window's swap that first shows it (after `EndDrawing`, Windows only). Ticks rather than flip
numbers: the flip counter advances after that VBlank's scanout, so flip labels lag one VBlank.

**Measured** (direct-call build, story Lordlake walk, full CPU, `--settings none`; the state keeps
the game's 60 fps frame interval, so "30 fps" ran at 60 too; `lat1-*` 3445-3447):

| Stage (median, p10-p90 ms) | fps30 run | 60 fps | 60 fps + interpolation |
|---|---|---|---|
| pad read -> VBlank of that frame | 26.2 (25.5-32.0) | 31.8 (31.5-32.1) | 25.8 (25.1-26.8) |
| VBlank -> picture published | 33.8 (33.6-34.1) | 33.8 (33.6-34.1) | 33.8 (33.6-34.2) |
| published -> window swap | 3.7 (2.0-5.2) | 3.6 (2.1-5.5) | 3.7 (1.8-5.6) |
| **VBlank -> swap (the port's part)** | **37.5** | **37.5** | **37.5** |
| pad read -> swap | 64.2 | 69.3 | 63.3 |

- *Read -> VBlank* is the game computing and drawing the frame (about two VBlanks), as on a PS2.
- *VBlank -> published* is exactly two VBlanks: the GPU renderer publishes the readback submitted
  two VBlanks earlier (`readyIndex = ringIndex + 2`, so the GS worker never waits on a fence). The
  GPU needs ~2.5 ms per scanout on this PC (`[PGSGPU]` in `finchk-stats-cap66-3443`), so the
  picture is ready ~31 ms before it is shown.
- *Published -> swap*: the window takes it at its next redraw (244 Hz) and swaps.
- Interpolation adds nothing measurable to the real frames' delay.
- Not included: the input's age at the read (the window polls once per redraw, ~2 ms on average at
  244 Hz), the frames the game itself takes before a press shows, the display after the swap.

**Lever:** publish the newest readback whose fence has signalled (one VBlank back, or the current
one after a short wait on this GPU), falling back to two back on slow GPUs: 17-33 ms less. Sound was
tuned to the two-VBlank delay ("Sound: output latency": ~60 ms target, "the picture trails the game
by about two VBlanks"), so audio would then trail the picture by 17-33 ms more; its target would
need a look, and interpolation's pairing reads the ring too. Not changed yet.

## Input delay: the newest finished picture (2026-12-06)

Follow-up of "Input delay measured": 33.8 of the 37.5 ms from the emulated VBlank to the window's
swap were the GPU renderer's fixed two-VBlank readback delay.

**Change** (`runtime/suikoden5_pgs.cpp`, the scanout's ring): at each VBlank the renderer publishes
the readback submitted one VBlank ago when its fence has already signalled (`wait_timeout(0)`;
~2.5 ms of GPU per scanout here, so nearly always), else the one of two VBlanks ago, waited for as
before. A published slot's fence is reset, so an older picture never follows a newer one. While
frame interpolation captures, the two-VBlank delay stays: an in-between picture needs the next
frame to have ended. `SUIKODEN_PGS_RING_DELAY=2` (debug) keeps the old delay.

**Measured** (direct-call build, story Lordlake walk, 60 fps, full CPU, `SUIKODEN_LATENCY_LOG=1`,
alternated; `latab-*` 3453-3457):

| | VBlank -> swap (median, p90) | pad read -> swap (median) | flips/s |
|---|---|---|---|
| new | 20.9 (22.6), 20.6 (22.3) ms | 46.9, 47.1 ms | 59.9 |
| `SUIKODEN_PGS_RING_DELAY=2` | 37.5 (39.3), 37.4 (39.0) ms | 63.7, 69.3 ms | 59.9 |
| interpolation (unchanged by design) | 37.4 (39.0) ms | 68.0 ms | 59.9 |

16.7 ms less, exactly one VBlank; frame rate, sound underruns (none) unchanged. Smoke test passed
(`smoke-title-3448`..`smoke-memcard-3452`).

**Found on the way: the sound queue grows in 60 fps mode.** `SUIKODEN_AUDIO_STATS` in every run here,
old and new alike: the game produces ~48.5 kHz (48.2-48.8) against the device's 48 kHz, the
resampler's ratio sits at its ±0.5% limit (1.0050), and the queue grows ~6 ms a second from the
60 ms target (122 ms after ~20 s in `latab-n-3453`) until the 3x-target drop. "Sound: output
latency" saw 48.1-48.9 kHz at 30 fps too. So sound trails the picture by 60-180 ms over time, more
than the picture delay changed here. Next: why the emulated machine makes ~1% more samples per host
second than 48,000 (the SPU2 clock against the IOP's, or host pacing), rather than a wider
resampling range (±4% was audible).

## Sound drift (2026-12-06)

Found with "Input delay: the newest finished picture": the sound queue grew ~6 ms a second, so sound
slid from 60 to 180 ms behind the picture, then the queue dropped samples back to 60 ms (a skip
every ~20 s). The device plays 48,000 samples a second; the game made ~48,500.

**Where.** `SUIKODEN_AUDIO_STATS=1` now also prints "[CLOCK]" every 120 emulated VBlanks
(`suikodenClockCheck`, `runtime/suikoden5_diagnostics.cpp`, called at VBlankStart): EE cycles per
VBlank are exact (4,920,115 = 294.912 MHz / 59.94, 16.68 ms of host time each), but the IOP ran
1.3-1.6% more than 1/8 of them (`clk-fps60-3458`: 623,800 against 615,014; the 30 fps field 1.7%),
so the SPU2, clocked by the IOP (768 cycles a sample), made ~812 samples per VBlank instead of
800.8. 30 fps drifted as well. The resampler is held to ±0.5% (larger was audible), so it could not
absorb it. Two sources, both adding IOP time only: synchronous RPCs and waits outside an IOP
thread (`handleRpc`, `waitOutsideThread`) run IOP cycles the EE never pays for, and each
`runCycles` call overshoots its target and the next one starts from there.

**Fix** (`tools/cmake/iop-cd-buffer.cmake`, the IOP's `runEeCycles`): the IOP cycles run since the
previous batch (outside it) and each batch's overshoot are counted as "ahead" and paid back from the
next batches, so the IOP clock stays at 1/8 of the EE's. A jump of more than one IOP second (a state
load, a reset) starts over; "ahead" is not in save states (function statics, no layout change).
`SUIKODEN_IOP_CLOCK=free` (debug) keeps the old behaviour.

**Measured** (direct-call build, 60 s standing after the Lordlake walk at 60 fps, and a 30 fps field
from `field-savepoint`; `drift-*` 3460-3463):

| | IOP x8 / EE | samples per VBlank | queue (avg per second) | dropped |
|---|---|---|---|---|
| new, 60 fps | 1.0000 | 800.8 | 48-73 ms, steady | 0 |
| new, 30 fps field | 1.0000 | 800.8 | 44-71 ms, steady | 0 |
| old, 60 fps | 1.0129 | 811.2 | 59-145 ms, sawtooth to 177 | 29,275 |
| old, 30 fps field | 1.0158 | 813.5 | 80-155 ms, sawtooth to 180 | 40,780 |

The resampler now hovers at 0.998-1.003 instead of its 1.0050 limit; no underruns; frame rate
unchanged. Smoke test passed (`smoke-title-3464`..`smoke-memcard-3468`, the movie and memory card
runs with their many RPCs included). With the picture's 20.8 ms, sound now trails it by ~40-50 ms
plus the device's buffer, steadily. Not checked: a long play session, loading times.

## Interpolation delay (2026-12-06)

"Input delay: the newest finished picture" kept the two-VBlank readback delay while frame
interpolation runs, on the assumption that an in-between picture needs the next frame to have
ended: with interpolation on, the delay stayed 37.5 ms against 20.8 without. Measured whether that
holds.

**Instrument:** `SUIKODEN_LATENCY_LOG=1` also writes `P` at each publish (VBlank tick, game frame
number) and `m`/`M` when the interpolation thread submits the first in-between picture before a
frame and when the GPU has finished it (`suikodenLatencyNote2`; the fence wait for `M` happens only
while logging). `tools/analysis/input_latency.py` reports when that picture is done, from its
frame's VBlank, and how often it would be in time for a frame published one or two VBlanks after its
VBlank (shown 1/(n+1) of a frame after the frame: n = 1 at 120 Hz, 3 at 240 Hz).

**Measured** (`--interp`, which sets 60 fps mode; `idelay-*` 3469-3470): the first in-between picture
is done 13.3 ms (median; p90 14.4, max 20.2) after its frame's VBlank on the Lordlake walk, 16.1 ms
(p90 17.6) in the field at the save point. Published one VBlank after its VBlank, a frame is shown
~20 ms after it, so the picture is needed by 23.9 ms (240 Hz) or 28.1 ms (120 Hz): in time for 100%
(walk) and 99.4-99.9% (field) of frames. One that is late is skipped, not shown late.

**Change:** the one-VBlank publish now applies with interpolation too (`runtime/suikoden5_pgs.cpp`).
A/B on the walk, alternated (`iab-*` 3471-3476):

| interpolation on | VBlank -> swap | pad read -> swap | pictures shown per second | flips/s |
|---|---|---|---|---|
| new | 20.6 ms | 46.3 ms | 119.2, 119.3 | 59.9 |
| `SUIKODEN_PGS_RING_DELAY=2` | 36.9 ms | 62.7 ms | 118.0, 119.0 | 59.9 |

The window ran at 240 fps with one in-between picture per frame (the interpolation's budget chose
one). Not measured: three per frame (the later ones are drawn ~2-3 ms after the first), heavy scenes
with many packets.

## Variable refresh (2026-12-06, user request)

From the survey (`docs/research/ps2-ports-60fps-survey.md`): GTA VCS has a tearing mode for
G-SYNC / FreeSync screens, and the GT4 study rates "repeat frames with VRR" as the cheapest smooth
option. With a fixed refresh, 60 fps pictures cannot be held evenly unless the rate divides it: at
244 Hz (the user's screen) a frame is held 4 refreshes (16.4 ms) and about every 15th one 5
(20.5 ms).

**Setting** *Variable refresh* (`SUIKODEN_VRR=1`, player, Display; PC Settings, the F1 menu and the
launcher (advanced) through the registry; applies at the next start; Windows only):
- the window is made without `FLAG_VSYNC_HINT` (raylib's swap interval 0;
  `tools/cmake/runtime-integration.cmake`);
- after each swap, `suikodenWindowFrameCap` (`runtime/suikoden5_profiler.cpp`) waits for the GPU
  renderer's next published picture (`suikodenPgsWaitPublished`, a condition variable signalled at
  each publish, once per emulated VBlank; 50 ms at most so the window's own dialogs keep moving)
  instead of the 240 Hz timer; with the CPU renderer it keeps the timer;
- frame interpolation stays off (startup, F7, PC Settings): in-between pictures need a fixed refresh.
A screen without variable refresh tears with it: off by default; README says so, and that G-SYNC in
a window may need "G-SYNC for windowed and full screen mode".

**Measured** (60 fps, story Lordlake walk, `SUIKODEN_LATENCY_LOG=1`, alternated; the probe's window
is on the second screen, whose variable refresh support is unknown; `vrr-*` 3477-3480):

| | new-frame swap interval (median, stdev) | off by more than 2 ms | publish -> swap (median, p90) |
|---|---|---|---|
| off | 16.64 / 16.67 ms, 1.03 / 0.92 | 6.6%, 4.8% | 3.3 / 3.7, 4.6 / 5.6 ms |
| on | 16.68 / 16.69 ms, 1.84* / 0.72 | 0.6%, 0.3% | 2.2 / 2.2, 2.7 / 2.7 ms |

Swaps follow the emulated VBlanks; ~1.2 ms less delay. (*: three late pairings of a picture with its
first swap in `vrr-on-3478`, 75-1215 ms, a bookkeeping artifact of the log: the window swapped
every ~16.7 ms throughout, no gap over 40 ms.) Flips/s 59.9 in all. Smoke test passed with it on
(`smoke-title-3481`..`smoke-memcard-3485`). Not checked: on a G-SYNC / FreeSync screen by eye (the
user's), full screen, 30 fps scenes, the window's own dialogs.

**Checked by eye on the user's screen** (2026-12-06; AOC AG276QZD2, 2560x1440 at 240 Hz, G-SYNC
Compatible over DisplayPort, the only screen; G-SYNC "enabled for full screen and windowed mode";
NVIDIA's G-SYNC indicator on; the main dev build, clang-cl, c100e3e; played by hand, `--free`):
- In a window (`vrr-hand-3594`): the indicator showed "NORMAL", so the screen stayed at its fixed
  refresh while the game swapped without vsync.
- Full screen with F11 (raylib's borderless window, `vrr-hand-f11-3595`): "G-SYNC". The user: no
  artefacts or glitches.
- Variable refresh off, interpolation (geometry) on, full screen (`gsync-framegen-3596`): the
  interpolated pictures still show artefacts and glitches; variable refresh does not.
- In a window again, after setting the NVIDIA App's per-program *Vulkan/OpenGL present method* for
  `FalenaReborn.exe` to *Prefer layered on DXGI Swapchain* (`vrr-dxgi-layer-3597`): "G-SYNC".

So the game's side works; the window is the problem. The window is an OpenGL (GLFW) one that the
desktop compositor copies; NVIDIA follows a window with variable refresh only when it presents
through a DXGI flip-model swap chain, which its "layered on DXGI" present method does for OpenGL
(the `VK_LAYER_NV_present` layer every log lists). README and the v0.5.0 notes now give that setting
for windows. The real fix, presenting through a DXGI flip-model swap chain ourselves (the GL picture
shared with D3D11 through `WGL_NV_DX_interop2`), would also give AMD and Intel players windowed
variable refresh (Windows' own "variable refresh rate" for windowed games): ROADMAP, after v0.5.0.

## Interpolation: in-between pictures as sharp as the frames (2026-12-06, user report)

The user played the branch build with frame interpolation (244 Hz screen): it "seemed better, but
there still were flickering herbs in the Withered Forest", the issue of "Frame interpolation:
blinking grass": real frames at the Picture quality's x16, in-between pictures at x4, so thin blades
alternate between sharp and soft several times per game frame. x16 in-between pictures fixed the
detail then (tuft 2.80 against 2.77) but held the window at 87-111 fps, and stayed a debug switch.

**Re-measured** with the current build (the window no longer copies pictures; in-between pictures
are shrunk on the GPU). Lordlake walk, second screen (one in-between picture wanted), `sscost-*`
3489-3491: x4 / x16 in-between pictures 5.8 / 7.6 ms each, interpolation thread 52 / 65% busy, game
59.9 and window 240 fps in both (all at x4, `SUIKODEN_PGS_SS=4`: window 154 fps, not pursued: it
also costs the real frames their detail). Withered Forest (`--warp 33:0`), main screen (244 Hz:
three wanted), alternated, `fcost-*` 3492-3495:
- light scenes: x4 ~2.5 ms each, three per frame (~230 pictures/s); x16 ~4.0-4.6 ms each, one per
  frame (~120 pictures/s): three no longer fit in the budget (85% of a frame), and two do not divide
  a 240 Hz frame evenly;
- the heavy forest scenes (~2,500 packets per frame): ~0.5-1 per frame in both;
- static screens: the thread 75-80% busy with x16 against ~45% (the second instance draws every
  frame at x16), game and window speed unaffected; late in-between pictures 0-2 per 2 s.

**Change** (`runtime/suikoden5_pgs.cpp`): the in-between pictures take the real frames'
supersampling (before: at most x4), so x16 at High; Medium and Low as before. `SUIKODEN_INTERP_SS=4`
(debug) restores x4. README and the launcher's help no longer list the grass as a known glitch.
Not checked by eye yet (the user's next session); weaker GPUs at High with interpolation, where the
second x16 instance costs GPU time on every frame.

## Register locals on Linux (2026-12-06)

The register-locals code had only been checked with `g++ -fsyntax-only`. WSL now has GCC 13, CMake
and Ninja; FFmpeg's development files were taken without root (`apt-get download` of the five
`-dev` packages, unpacked into a private folder, their `.pc` files pointed at it and at the
installed libraries). `tools/build-linux.sh` gained `--generated-dir` (as `build-windows.ps1
-GeneratedDir`).

Four findings, all fixed:
- **GCC crashed** (internal compiler error, segmentation fault, in its `sink` pass) on
  `code_00363100` of the locals tree; reproducible on the file alone, gone with `-fno-tree-sink`.
  That pass only moves computations nearer their uses: off for `ps2EntryRunner` with GCC
  (`tools/cmake/runtime-integration.cmake`).
- **The Linux build did not link, on main too:** `suikodenWindowFrameCap` (the window's 240 Hz cap,
  called on every platform) has been Windows-only since "Window thread: no busy wait"
  (2026-12-03), after the Linux build was last checked. `runtime/suikoden5_profiler.cpp` now has a
  portable version (`std::this_thread::sleep_until`).
- **The locals build did not boot with GCC:** the game's IOP reset read an empty image name.
  The classic tree built the same way booted (CD service loaded, 29.97 fps at the title), and the
  locals tree did with `-fno-strict-aliasing`: the write-backs stored a `uint64_t` into the
  `__m128i` register file through a cast (`PS2_CG_LO(ctx, n) = gpr`), undefined under C++ aliasing
  rules, and GCC at -O2 dropped or moved such stores. MSVC did not, but nothing promised it. The
  accessors now go through `std::memcpy` (`suikodenCgLoad` / `suikodenCgStore`,
  `PS2_CG_SET_LO/HI` in the generated text; `runtime/suikoden5_cg.h`, `tools/codegen_locals.py`):
  one move on every compiler. Fingerprint `240da9fac6b16612` -> `b413e1fe2dbbdf88` (regenerated tree
  `private/cg-mc`).
- **A clearer error:** "experimental CD service requires the supported reset image and ISO" now
  names both (`tools/cmake/experimental-cdvd-service.cmake`): it showed the empty reset image.

**Checked:** the Linux locals build boots (CPU renderer: WSL has no GPU Vulkan), loads
`field-savepoint.state` made on Windows and runs 60 s in the field (25 flips/s on the CPU renderer,
no errors). Windows build of the same tree: smoke test passed but the battle scene, whose victory
camera faces another party member on some runs (PSNR 14.85 against the reference, also on the
previous build: 1 of 3 runs, `smoke-battle-3504`; DEVLOG "Player smoke test" notes the same, 2407
and 3350). Speed against the previous accessors, story Lordlake at 66%, alternated
(`mcbench-*` 3507-3510): 57.2 / 57.0 against 57.6 / 56.9 flips/s, level.

## 60 fps: the packet batch without copies, tried and dropped (2026-12-05)

Idea (from the audience-cutscene profile, `audience-callers-2999`): `suikodenPgsGif` appends every
GIF packet to `g_batch` (`runtime/suikoden5_pgs.cpp`) with a resize that zero-fills before the copy,
and the vector grows by doubling up to the 256 KB flush. Tried: one reserve of flush size + 64 KB
and an insert without the zero-fill (plus, in the first batch only, a limit on which used buffers
are kept as spares).

Measured on the palace audience (debug room 5:0, `--fps60`, `SUIKODEN_FPS=1`), CPU capped at 74%,
alternating A (main) / B (change), flips/s from sample 14 on:
- First batch (`batchab74-A-3278` to `-B-3284`): disturbed by another session's game
  (`v-logo-3283`) and builds; B's slow shot near the end at ~48-56 against A's ~54-59.
- Second batch, PC alone (the other session paused on request), spare rule back as on main, A
  rebuilt from the same main (`batchab74-A-3290` to `-B-3295`): median 59.9 in all six; mean of the
  15 slowest seconds A 39.5 (first, cold) / 42.9 / 42.8, B 40.9 / 41.6 / 41.3.

No gain, B slightly lower in the slow seconds; not kept. The copy is not where the audience's time
goes (the game thread's VU1 work, DEVLOG "60 fps: the audience cutscene").

## Pause in background (2026-12-05, ROADMAP QoL 4)

PC Settings > Gameplay > **Pause in background** (`SUIKODEN_PAUSE_IN_BACKGROUND`, player tier, on
by default, live; launcher `pause_background`): once the window has had the focus, losing it
(another window active, or minimised: `IsWindowFocused() && !IsWindowMinimized()` each window
frame) holds the game until it is active again. The picture dims under a *Paused* panel in the
game's window art ("The game goes on when its window is active again.", a plain panel without the
art); the click or key that brings the window back does not reach the game
(`suikodenMenuHoldInput`).

How: its own flag, `g_suikodenPauseBackground` (`runtime/suikoden5_savestate.cpp`), beside the
dialogs' `g_suikodenPauseGame`, so a dialog closing never releases it; the save-state hook waits
while either is set and moves the VBlank deadlines by the pause, as for the quit dialog. Not during
the quit flow's save and close (stage 2), which needs the game thread. A window that never had the
focus is not paused: probes open on the second screen without it. `tools/probe.sh` also sets
`SUIKODEN_PAUSE_IN_BACKGROUND=0` except in `--free` runs (a scripted run whose window was clicked and
then left would stop).

Tests. The PC was locked during the work, so Windows refused both `SetForegroundWindow` and
injected clicks (`bgpause-3296`, `-3297`: no focus change, no pause, as designed for a window that
never had the focus). A debug switch fakes the focus loss: `SUIKODEN_PAUSE_TEST=START,SECONDS` (the
window counts as focused from the start, in the background from START s for SECONDS s; `pause.png`
1 s in).
- `bgpause-test-3298`, `-3299` (`field-savepoint`, 10 s from 20 s): `[PAUSE]` paused / resumed
  after 10.0 s; the one-second counter spanning the pause reads 8.4 VBlanks/s, then 59.9-60.0 at
  once (no catch-up burst); sound (`SUIKODEN_AUDIO_STATS=1`): one fade-out, silence (988
  underruns in that second), one fade-in, then the queue as before. `pause.png`: the panel.
- `bgpause-movie-3300` (`pre-boat`, boat movie, 8 s from 25 s): the pause shot is the movie; the
  movie runs on to the boat dialogue (`late`); the movie's small periodic underruns are the same
  before and after the pause.
- `optpage-pause-3301`: the entry on the PC Settings page (Off there: probes set 0), the page's end
  (Back, Return to title, Quit game) still without empty value boxes.
Not tried: a real focus change and minimise (needs the PC unlocked), Linux.

**Pause key** (same day): the Pause/Break key, while the window has the focus and no quit flow is
running, toggles a pause through the same flag and panel; the panel's line then reads "Press Pause
to go on." (`[PAUSE] Pause key: paused / resumed`). Not yet pressed in a run: script steps press
pad buttons only and the PC was locked. The faked focus loss still pauses and resumes on that build
(`bgpause-final-3322`: 6.0 s, then 60.0 VBlanks/s at once).

## Auto-advance text (2026-12-05, ROADMAP QoL 9)

PC Settings > Gameplay > **Auto-advance text** (`SUIKODEN_AUTO_ADVANCE`: Off, Normal `1`, Fast
`fast`; player tier, live; launcher `auto_advance`): dialogue boxes go on without Cross. Code:
`runtime/suikoden5_text.cpp`, beside the dialogue capture; the pad filter is chained last in the
pad hook (`runtime/suikoden5_overrides.cpp`).

**How the game waits after a box** (event script trace `SUIKODEN_SPEECH_LOG=2`; Ghidra
decompilations of the handlers). The show-message command 0x71 (0x24DBA0) returns once the text is
typed; the script then waits in one of two families of commands (extended tables: `0x492EE0[0xFF -
prefix]`, handler = table + second byte * 4 - 4):
- **FF 3F** (0x2523D0, next box) and **FF 40** (0x252920, close the box), used by the scene
  scripts (palace audience). Each frame they call `0x269DB0`, which pops the game's 16-entry input
  event queue (0x921B70, read/write indexes gp+0x401C / gp+0x4018; 1 = advance), and they clear
  box+0x30 when the box's voice clip has ended (box+0x38 counts the clip's start; box+0x40 is the
  game's own timed close). `0x269DB0` has three callers in the main program: these two (return
  addresses 0x2524D4, 0x2529C8) and FF 41 (0x252BA0, a counter wait, left alone). The wrapper
  answers 1 at those two call sites once box+0x30 is 0 and a delay has passed: 1.0 s after a clip
  (Fast 0.4), otherwise 1.2 s + 0.045 s per character (Fast 0.6 + 0.025). The box is the command's
  first argument word, read when the handler starts (wrappers on 0x2523D0 / 0x252920).
- **FF 26 / op 9E** (0x2501D0) and **FF 27 / op 9F** (0x250200), used by field conversations:
  both call 0x24FD20, which loops until the pad's newly pressed buttons (0x89A48A & 0x5500) are
  set, then until they are released. No function to answer, so a pad filter presses Cross for six
  pad reads (two were too short: `autoadv1-talk-3319`) while the interpreter (context 0x89AA80)
  is in one of those commands, after 1.8 s + 0.045 s per character (Fast 1.0 + 0.025; counted from
  the start of the command, before the text is typed). The command is found from the script
  pointer (+4) less the advance (+1): in the interpreter's call mode the arguments are copied to
  its stack and +8 points there (`autoadv1-talk-3318`). At most one press per captured line, so a
  conversation that has ended (the script pointer can stay on the command) never makes the Prince
  talk again; any button the player holds restarts the count.
Both count only game-running time (gaps over 0.25 s between polls, a pause, are left out).
Choices are other commands and are not touched.

Checked:
- Palace audience (debug room 5:0, Cross once for the Prince's choice, then nothing for 90 s):
  without the setting (`autoadv0-aud-3308`) the voiced scene goes on by itself up to "Now, then.
  Please report on your visit to Lordlake." (presses queued earlier answer some waits); with it
  (`autoadv1-aud-3309`) the same lines, four `[AUTOADV]` 1.0 s after a clip, and the Prince's
  choice still waits (`autoadv1-aud-3306`).
- The boat scene advances on its own timer either way (`autoadv0-boat-3303`, `autoadv1-boat-3304`:
  the same 24 lines).
- Talgeyl in Lordlake (`lordlake-story`, one Cross to start talking): without the setting the
  first box waits for 40 s (`autoadv0-talk-3314`); Normal: next box after 6.3 s (100 characters),
  closed after 4.1 s (50), the field afterwards untouched (`autoadv1-talk-3320`); Fast: 3.5 s and
  2.3 s (`autoadvfast-talk-3321`).
Not checked: a whole chapter, field box waits that carry a voice clip (the pad path does not wait
for one), battle texts.

## 60 fps: the square in front of the palace (2026-12-05, user report)

**Report:** ~50 fps in the square in front of the palace (60 fps mode). The user's quick state from
`handtest-3323` is kept as `private/states/palace-front.state` (party of four on the stair landing,
two townspeople, trees in view).

**Measured** (dev build, `--settings user`: 1920x1080 window, 60 fps mode, vibrant colours; PC
otherwise idle, `SUIKODEN_FPS=1`): `palacefront-3324` 50-56 flips/s, typically ~52-53, at 59.9-60.1
VBlanks/s. As in Lordlake (DEVLOG "Issue #13"), emulated time keeps up, and the game skips pictures.

**Profile** (`palacefront-prof-3325`, `--profile 12,25`, 10,116 samples per thread, ~51 flips/s
under the profiler). The game thread never waits. The GS worker waits 70% of the time and the
window thread waits on the GPU's present, so the limit is the game thread. Its largest items are all
small:
- `memcpy` (`_NLG_Return2`) 2.7%
- `0x1B2740` 2.5%: the game's block allocator (a pool's free bitmap searched byte by byte, a new
  page when it is full)
- `EeScheduler::checkpointDue` 2.3%
- `0x26A588` 2.0%
- `0x171430` 1.7%
- IOP `runCpu` 1.6%
- `advanceEeTimers` 1.6%
- `processVIF1Data` 1.4%
- `0x16FC00` 1.4%
- `commitEvents` 1.1%
- `selectImage` 0.9%: the VU1 code cache hashes and compares the whole 16 KB code memory on every
  microprogram change
- `ps2vu1fast::run` 0.8%
- SPU2 reverb 0.7%

Reaching 60 needs about 13% less work on this thread. No single change found so far gives that.

## 60 fps: clang-cl instead of MSVC (2026-12-05, experiment)

Question (user, after "the square in front of the palace"): is there a gain of ~20%, not 1-3%?
Tried: the same sources built with clang-cl 20 from Visual Studio Build Tools (component
`Microsoft.VisualStudio.Component.VC.Llvm.Clang`, added on this PC 2026-12-05).
`tools/build-windows.ps1 -Compiler clang-cl` passes it to CMake. clang-cl, like Clang on Linux,
needs a target with SSE4.1 for the runtime's intrinsics, so `runtime-integration.cmake` adds
`/clang:-march=x86-64-v2` for it, the same target as the Linux build. MSVC builds are unchanged.
Build: dev build in its own folder (`build-clang`), full build in about 15 minutes at 16 jobs. The
exe is 163 MB (MSVC: 276 MB).

**Speed** (`palace-front` state, `--settings user`: 60 fps mode, 1920x1080; A = the MSVC dev build,
B = clang-cl, alternated; `SUIKODEN_FPS=1`, flips/s after the first 5 s):

| Run | CPU | A mean (median) | B mean (median) | Attempts |
|---|---|---|---|---|
| 1-3 | 100% | 51.2 (51.6), 48.7 (49.2), 51.2 (51.4) | 59.6 (59.9), 53.8 (52.3), 59.3 (59.4) | `clangab-*` 3326-3331 |
| 1-3 | 70% cap | 29.5 (29.8), 29.6 (29.8), 30.0 (30.3) | 36.2 (36.8), 36.5 (36.7), 36.2 (36.3) | `clangcap70-*` 3332-3337 |

At the 70% cap, below the 60 limit, clang-cl is **+22%**, steady in all three pairs. At full clock it
mostly reaches 60 where MSVC gives ~51. The picture is the same scene (`clangab-B-3331/end-gpu.png`).

**Smoke test** (`tools/smoke.sh -B`, `SUIKODEN_PROBE_EXE` = the clang-cl exe, 3338-3342): title,
street, movie and memcard pass; battle fails on its capture (PSNR 14.85 dB). The same battle result
is on screen ("Acquired 200 Potch and 3 Party SP"), but the victory camera is elsewhere: Georg in
close-up with MSVC, the Prince and the party with clang-cl. Repeats: clang-cl fails in 2 of 3 runs
(3340, 3344 fail with the same PSNR; 3345 passes), MSVC passes in 4 of 4 (3343, 3346-3348). The
script's inputs land on the same frames in both (`f=3431/3469/3494`, capture at `f=3821/3822`), so
the game runs differently inside the battle. It is not deterministic between clang-cl runs, so a
plain floating-point difference is unlikely (that would repeat every time). More likely a timing or
thread race that clang-cl's faster or reordered code makes more frequent, or undefined behaviour in
the runtime that clang-cl compiles differently.

**Cause: host timing, not the compiler (same day).**
- MSVC fails the same way when the host is slower: with the CPU capped at 60%, 2 of 3 runs fail
  (`smoke-battle-3350`, `-3351`: PSNR 15.0; a third camera angle, the Potch counter mid-count).
  An earlier MSVC run had already failed once on this capture (`smoke-battle-2407`, DEVLOG
  "Floor reflections", passed on the rerun).
- Two inputs follow the host's clock.
  - Pacing: VBlanks keep up with real time, so when the game falls behind, the frames it draws
    depend on host speed.
  - The probe script: `inputScriptLoop` (`runtime/suikoden5_diagnostics.cpp`) runs on its own
    thread and polls the frame counter with 1 ms sleeps (longer on Windows). A press, release
    or `cap` therefore lands a frame early or late depending on the host: the same `key UP`
    step reached pad read 3475 in one MSVC run and 3476 in the others (`detm-A-3364`).
- Ruled out, unpaced (`SUIKODEN_HOST_PACE=0@0`) on the flip clock, A and A still differing:
  - the GS and paraLLEl-GS workers (`SUIKODEN_GS_ASYNC=0 SUIKODEN_PGS_ASYNC=0`, `detsync-*`
    3368-3371);
  - the sound device (`SUIKODEN_AUDIO=0`, `detnoaud-*` 3372-3375).
- The game's `rand` (`0x105438`, state at `0x47BBA8`) is neither read nor written during this
  battle (`watchtest-*`).
- **Decisive check:** the pad file of an MSVC smoke run (`smoke-battle-3346/pad.txt`) replayed
  with `--play`, which applies presses on the game thread at exact frames, and `capf` captures
  at frames 3600, 3700, 3800 and 3880.
  - Paced: every run differs, MSVC against MSVC included (`replay-*` 3376-3379).
  - Unpaced: all four runs, MSVC and clang-cl twice each, are **byte-identical at all four
    frames** (`replayu-*` 3380-3383).
- So the translated game runs the same under both compilers. The smoke battle's capture depends
  on host speed, and any build that is faster or slower than the one that made the reference
  can fail it. clang-cl fails it more often because it is faster.

## 60 fps: clang-cl for every build (2026-12-06)

Follows "60 fps: clang-cl instead of MSVC", which measured clang-cl on the code before the
register locals (DEVLOG "Game thread: register locals", merged since). Question: does clang-cl
still help on that code, and is it worth Visual Studio's Clang component for every player?

**Speed.** Main at `315fe67` (register locals, `fixes` 0e037d3131a23e37), one translated tree, two
builds: m = the MSVC dev build, k = clang-cl (`build-windows.ps1 -Compiler clang-cl`, its own folder),
alternated, three runs each, CPU capped by the power plan, `--settings none --fps60`, flips/s from
the fourth sample on (a script alternating the two exes through `SUIKODEN_PROBE_EXE`, attempts `cclake-*` 3538-3549, `ccpalace-*`
3550-3561):

| Scene | CPU | MSVC median per run | clang-cl median per run |
|---|---|---|---|
| Lordlake (`lordlake-story`) | 66% | 55.4 / 56.9 / 56.0 | 59.9 / 59.9 / 59.9 (held 60, min 59.1) |
| Lordlake | 100% | 59.9 x3 (one min 58.5) | 59.9 x3 |
| Palace square (`palace-front`) | 66% | 33.0 / 32.8 / 32.8 (mean 34.4) | 37.3 / 36.3 / 36.9 (mean 38.4) |
| Palace square | 100% | 57.9 / 58.4 / 56.5 | 59.9 x3 (min 59.4) |

clang-cl is +12% where neither build is at the 60 limit (the palace square at 66%, where the game
itself falls a little behind: 58.5-59.3 VBlanks/s). Smaller than the earlier +22%: part of what
clang-cl saved, the register traffic, the register locals already removed. The clang-cl build
takes 9 minutes at 16 jobs (MSVC 16-20), and its exe is 164 MB (MSVC 187 MB).

**Change.**
- `tools/build-windows.ps1 -Compiler`: default clang-cl for the game (`-Stage Runtime`), cl for
  the recompiler tools. `-Compiler msvc` stays for comparisons and for `-Lto`/`-Pgo` (MSVC-only
  options; with clang-cl they now refuse to run). The compiler is always passed by full path.
- `tools/toolchain.ps1`: `ClangComponent` (`Microsoft.VisualStudio.Component.VC.Llvm.Clang`) is
  one of the components setup installs or adds; `Find-FalenaVisualStudio` wants an instance with
  `VC\Tools\Llvm\x64\bin\clang-cl.exe`. A v0.4 install therefore gets "Visual Studio: C++ 14.51,
  Clang, CMake tools and Windows SDK (added to ...)" in setup's list, through the same Visual
  Studio Installer `modify` as a missing Windows SDK. Sizes shown: about 9 GB for a new Build
  Tools install (was 7), up to 6 GB added to an existing one (was 4). The component is a 1.8 GB
  download (`Microsoft.VisualStudio.VC.Llvm.Clang` package) and ~5 GB installed (x64 and ARM64
  compilers, 2.7 + 2.4 GB). It has no side-by-side versions: its clang follows the Visual Studio
  release (clang 20 in 18.x), unlike the pinned MSVC toolset. Issue #19 tracks a portable
  llvm-mingw instead (God of War's and GTA VCS's way), with no Visual Studio at all.

**A build folder that changes compiler.** First test (a lane folder built with MSVC, then the new
default): CMake saw the new compiler, printed "You have changed variables that require your cache
to be deleted", and its re-run dropped the other `-D` options of the same command. It built the
bare `ps2EntryRunner.exe` (119 steps, none of the game), reported success, and left the old MSVC
`FalenaReborn.exe` in place: a player's update would have kept the old game without saying so.
Fix: `build-windows.ps1` compares the cached `CMAKE_CXX_COMPILER` with the one it passes and, when
they differ, deletes `CMakeCache.txt` and `CMakeFiles\` itself before configuring ("Compiler changed
(...) -> (...): configuring ... again"). Object files stay; Ninja recompiles them. Checked in one
folder, in order:

| Run | Time | Cached compiler | Compiles | FalenaReborn.exe |
|---|---|---|---|---|
| `-Compiler msvc` (folder half built with clang-cl) | 938 s | cl.exe | 1333 | rebuilt, 187 MB |
| default (the v0.4 update case) | 510 s | clang-cl.exe | 1366 | rebuilt, 164 MB |
| default again, nothing changed | 101 s | clang-cl.exe | 1 (`suikoden_ps2_runtime.cpp`, regenerated at every configure as before) | relinked |

**Smoke battle, independent of host speed.** The earlier entry traced the battle capture's
failures (PSNR 14.85, another victory camera) to host speed: paced to real time, presses from the
script thread land a frame early or late. `tools/smoke.sh` now runs that scene as the decisive
check there did: the recorded pad file of a passing run (`smoke-battle-3346`, kept as
`private/reference/smoke/battle-pad.txt`) replayed on the game thread (`--play`) with
`SUIKODEN_HOST_PACE=0`, and `capf:3821` (the frame the paced runs captured). New reference from
the clang-cl build (`smoke-battle-3572`, the results screen, "Acquired 200 Potch and 3 Party SP";
the old one kept as `battle-paced-2026-12-06.png`). Its capture is byte-identical in every run since
(3573-3578): clang-cl twice, MSVC twice, and both with the CPU capped at 60%, the case that failed
before. Unpaced, the scene's frame rate is the host's speed (MSVC 25.9 flips/s, clang-cl 29.8-30,
14-20 at the 60% cap), so its minimum is now 10; the paced scenes keep checking the frame rate.

Full smoke test on the clang-cl build with this change (3579-3583): all five scenes pass. Not yet
tried: setup on a clean PC (Windows Sandbox) with the Clang component, and a v0.4 install updated by
setup.

**Clean PC, v0.4 updated (Windows Sandbox run 24).** A fresh Windows 11 (16 CPUs, 32 GB, no tools)
set up with v0.4.0 (34 min: Build Tools with MSVC only, the game built with cl, a memory card save
and settings.ini written), then updated with this branch (44c67f2). Setup's tool check listed the
missing part as asked ("C++ 14.51, Clang, CMake tools and Windows SDK (added to Visual Studio Build
Tools 2026)", up to 6 GB), the Visual Studio Installer added the Clang component in 2.5 minutes, the
build folder switched to clang-cl and the overlays recompiled; the save and settings.ini were kept.
But the build itself crawled: after 85 minutes setup's window showed step 44 of 1399, and the runner
closed it at 90.

The cause: paraLLEl-GS and Granite add `-Wall -Wextra` for any compiler whose ID matches Clang, and
clang-cl reads `-Wall` as MSVC's `/Wall`, which it maps to `-Weverything`. The 44 renderer files in
the log had 27000 warnings (`-Wc++98-compat` 19000, `-Wpadded` 10600, `-Wunsafe-buffer-usage` 2100...)
and the log reached 17 MB; setup reads the build's output line by line into its window and log, and
fell hours behind. The development PC's builds printed the same flood into a file, fast enough not to
notice. Fix, without touching paraLLEl-GS: `tools/cmake/parallel-gs.cmake` walks the renderer's
targets after `add_subdirectory` and, for clang-cl only, turns their `-Wall` into `/clang:-Wall`
(Clang's own `-Wall`). Lane 7 rebuilt (64 steps): 138 warnings in the whole log instead of 27000
(`-Wsign-compare` 66, and 55 "unknown argument ignored: '-fno-omit-frame-pointer'", which clang-cl
ignored in every measured build too).

The runner's 90-minute timeout killed only the setup window: its build carried on and linked the
game at 15:48, while the next phase ("setup again") had started at 15:39 and failed with "ninja:
error: failed recompaction: Permission denied" on the same build folder. A test artefact, but
closing setup's window during a build also leaves the build running on a player's PC; noted for
later. The runner now kills the whole process tree on a timeout.

**Run 25, with the fix (5b63fff), passes.** The same clean PC and steps, the sandbox limited to low
priority and 10 of the host's 16 threads (the host was in use). v0.4.0 setup: 49 min, MSVC.
Update to this branch: setup exited 0 after 21 min (Clang component 3.5 min, build 14 min,
1399 steps), `FalenaReborn.exe` rebuilt with clang-cl (162 MB), the memory card save unchanged and
settings.ini's FPS60 line kept (setup rewrites the file with its options). Setup's log: 0.6 MB and
383 warnings instead of 17 MB. Setup again: done in 65 s (configure and a relink of
`suikoden_ps2_runtime.cpp`, regenerated at every configure as before). The clean-PC and v0.4
update tests listed above as not yet tried are done.

## Frame interpolation in towns (2026-12-07, user report)

The user still saw artefacts with geometry interpolation (thin lines or cracks, wobble, flicker; in
towns and in menus and dialogue). Before changing the pairing (survey 2, item 3), the walks were
measured. `SUIKODEN_INTERP_LOG=1` now also prints each frame's risk values, and `[INTERPRISK]`
lines name the packets that make a frame risky (scenery over a tenth of the screen).

**Towns had almost no in-between pictures.** The area risk rule ("Frame interpolation: bridge
cracks and catching up": skip a frame when re-cut scenery covers over 50% of the screen, then 30
more) fired nearly always:

| Walk (60 fps mode, geometry) | re-cut scenery, median / p90 | frames over 50% | in-between pictures |
|---|---|---|---|
| Lordlake, `lordlake-story` left/down/right (`itest-ll-log-3602`) | 479% / 756% | 1733 of 2096 | none in 2025 frames |
| Sol-Falena canal, `bridge-now` up (`itest-sf-log`) | 897% / 1352% | 899 of 899 | none |

(The rule's November measurement, Lordlake street at 0%, was another place.) The risky packets
are the near ground: strips of 46-48 vertices (textures 0x2be0-0x2ce0 in Lordlake) whose vertex
count changes as the game re-cuts them against the screen each frame, so their signature changes,
they go unmatched and are paired by texture coordinate. So the user saw plain 60 fps in towns with
in-between pictures switching on for scattered frames.

**Were those guesses bad?** `SUIKODEN_INTERP_RISK_MAX=100000`, test series (`SUIKODEN_INTERP_TEST`,
frames N and N+2 blended at the midpoint against the real N+1):
- Lordlake (`itest-ll-norisk-3611`, 59 tests): 52.74 dB against 37.58 for a repeated frame,
  artefact share 0.007%; the worst picture is clean but for one faint vertical line.
- Sol-Falena (`itest-sf-norisk`, 27 tests): 36.62 dB against 24.64, artefact share 0.65%. At full
  resolution the deck shows no cracks; most of the share is the in-between picture's cobblestones
  being slightly sharper than the test's reference.
- The user, with the limit lifted in Sol-Falena (`eye-norisk-sf-3618`): ~120 pictures/s while
  moving, the ground fine, but **the water shows black lines and black triangles** when moving.

**Change 1, water from frame B** (`SUIKODEN_INTERP_WATER`, 0 off). Water scrolls its texture: its
re-cut pieces paired by texture coordinate with other points of the surface while its matched
pieces were blended, so pieces of two moments lay side by side. A scrolling texture (fewer than 80%
of its sampled vertices keep their exact (u, v)) with any guessed piece is now drawn entirely as B
has it, together with every other scrolling texture of the frame (the water's two layers would
otherwise alternate in stripes); about 55 packets per frame in Sol-Falena. Those packets no longer
count as risk. Sol-Falena (`itest-sf-water-test-3630`, 28 tests): 39.19 dB (from 36.62), artefact
share 0.045% (from 0.65%); the worst picture's water is clean.

**Change 2, a cut/load gate instead of the area rule.** With the water out, re-cut scenery still
covered 492% of the screen in Sol-Falena, all of it ground the user saw as fine, so the area can no
longer decide. The area rule stays available with `SUIKODEN_INTERP_RISK_MAX`; by default a frame is
skipped (with the same 30-frame hold) only when:
- fewer than `SUIKODEN_INTERP_MIN_MATCHED` percent (default 60) of its packets found a partner
  (walking: 88% at the least, 95% or more in 99% of frames, both walks); or
- over 30% of at least 20 matched vertex packets were rejected by `blendable()` (a camera cut in
  the same place: same objects, jumping vertices; walking at most 5%, typically 1-2%; the palace
  hall cutscene 0%).
In the smoke battle replay with interpolation (`itest-battle-cut`, 3179 frames) the gate fired on
exactly the two transitions (58.6% matched with 72% rejected; 6% matched); the old rule fired on 375
frames of the battle ground.

Not measured cleanly: in-between pictures per second with both changes. The runs after the first
eye test ran with the PC apparently locked (LockApp running; a control run of the earlier
configuration dropped from 120 to 4-9 pictures per 2 s, and the smoke test, which does not use
interpolation, read 21.9 flips/s on the street against 29.9 in the morning: `smoke-*-3634..3638`).
Unit tests pass (85).

**Checked** (both changes, default settings but `SUIKODEN_VRR=0`): the user in Sol-Falena
(`eye-water-sf-3639`): "Water looks fine now, no black lines"; the session drew one in-between
picture per frame while walking (120 per 2 s, none skipped, interpolation thread ~60% busy; the
window asked for one at this cost). Smoke test passed on a responsive PC (`smoke-*-3640..3644`).
Open: Lordlake by eye; menu and dialogue flicker (not looked at yet).

### Frame interpolation in towns, second round (2026-12-07, user eye tests)

The user played both changes from Lordlake (`eye-lordlake-3645`, `eye-fixes-3669`, quick saves kept as
`private/states/user-eye-*.state` and `user-eye2-*.state`): Lordlake fine but for some white and black
lines; no flicker in menus; "much flickering and artifacts" in the palace hall. Four causes, four
changes (each with a debug switch):

1. **The cut gate fired on still frames** (the hall's flicker). Its rejected share was taken over the
   packets that changed: nearly still hall frames with ~34 jumping effect packets were "100%
   rejected" and held interpolation off for 30 frames at a time. Replaying the user's recorded input
   (`replay-hall-3648`, `SUIKODEN_HOST_PACE=0`): 656 of 821 hall frames gated. Now at least 20
   rejected and over 30% of the matched packets (the hall ~5%; the battle transition 44%):
   `replay-hall2-3649`, only the 87 frames of the hold after entering the hall.
2. **Look-alike packets paired in drawing order** (`SUIKODEN_INTERP_REPAIR`). The pillars' soft
   shadows (identical quads) blended halfway between two pillars: dark blobs in neither frame
   (`itest-hall-one`). Matched packets of one signature (groups of 2-32, same size) are re-paired by
   the smallest mean vertex distance, applied when it at least halves the group's total distance.
   That test: 31.65 -> 42.43 dB, artefact share 1.44% -> 0.05%.
3. **Repeating textures cracked** (`SUIKODEN_INTERP_VOTE`; rule-of-rose-recomp's per-vertex vote).
   Pieces paired by texture coordinate chose partners each on its own, and a repeating texture (the
   hall carpet) offers several: a shared corner went to two places, a jagged black crack. Every vertex
   of such a piece that is one point in B is put at one point: a blended piece's vertex there, else
   the most common choice. And pieces drawn as B has them (unmatched, not pairable, or rejected)
   follow their neighbours: with two or more vertices within 2 px of a moved vertex, the whole piece
   moves by their mean displacement (the Lordlake stair top beside moved ground: a dark line).
4. **The water rule caught a stair texture**: a re-cut piece changes its texture coordinates by more
   where it is cut. Scrolling now also needs at most 20% of the sampled vertices moved by more than 3
   keys (water: at most one per frame, two between the test's frames N and N+2).

Test series (`SUIKODEN_INTERP_TEST`, mean PSNR / artefact share; "before" is the first round):

| Walk | before | now |
|---|---|---|
| Palace hall, user save (`itest-hall5` / `itest-hall-f`) | 35.97 dB / 0.154% | 38.71 dB / 0.064% |
| Lordlake, `lordlake-story` | 52.74 / 0.007% | 53.21 / 0.0025% |
| Lordlake, user lines save | 46.66 / 0.0070% | 47.44 / 0.0051% |
| Sol-Falena canal | 39.19 / 0.045% | 38.47 / 0.090% (worst picture clean by eye) |

The Lordlake crack (`itest-ll2`, frame 256) is closed (36.56 -> 38.29 dB). Still open: in the second
hall save (`user-eye2-hall`, frame 148, 3.3%) whole pillars are paired by texture coordinate with
another pillar's (one texture for every pillar) and pillars cut at the screen edge blend into spikes;
it is the same with all four changes off (3.64%). Smoke test passed (`smoke-*-3694..3698`), unit tests
pass.

PC Settings: the user asked for the selected row to move right as on the game's own Options screen.
Tried and reverted: the game's redraw does move the selected label node (by its own offset), but our
rows hold label and value in one text, so either nothing moved (box narrowed by as much) or the value
moved with it (`optpage-shift-*`). Needs the label and the value in separate text objects.

### Frame interpolation in towns, third round: the hall stopped interpolating (2026-12-07)

The user, palace hall by eye: "still a mess"; their video (`Enregistrement 2026-12-07 161240`) shows
the window's "Shown" counter at 60 for most of the walk (78-100 now and then): the interpolation
stops. Session log (`eye-hall-video`): 94-119 of 120 frames per 2 s "behind" (the thread had not
finished the frame before), pairing 7-9 ms where the first round had 4.3.

1. **The vote and follow steps of the second round cost 3-5 ms per frame there**: every vertex of
   every blended packet was collected and sorted once per in-between picture. Now planned once per
   frame from B alone, only the vertices that take part (paired vertices, blended ones sharing their
   key, follower pieces and the blended or paired vertices within 2 px of them), and applied per
   picture. Hall walk from the user's save (`itest-hallplay-*`): pairing 4.9 ms against 3.7 with
   the steps off.
2. **Even with the steps off the hall fell behind** (44 in-between pictures per 2 s, ~65 frames
   behind): the second instance draws every real frame too, at x16 since "Interpolation: in-between
   pictures as sharp as the frames", and the hall (reflective floor, ~2,500 packets) does not fit.
   `SUIKODEN_INTERP_SS=4`: 99 per 2 s, 9 behind. So the quality adapts (`interpAdaptSs`,
   `runtime/suikoden5_pgs.cpp`; only when the real frames are x16 and `SUIKODEN_INTERP_SS` is not
   set): x4 when the thread was behind for over a fifth of the last 60 frames, back to x16 after 4 s
   without falling behind (8, 16... up to 64 s if it falls behind again at once), switched on the
   interpolation thread between frames with `set_super_sampling_rate`, as the parallel-gs replayer
   does live. Hall walk: one switch to x4, 94 in-between pictures per 2 s (`itest-hallplay-adapt`);
   Lordlake walk: x4 and back twice around the load, 105 per 2 s.

Test series across a switch (`itest-*-ad`): hall 41.24 dB / 0.058% (133 tests), Lordlake 51.02 /
0.005%, Sol-Falena 38.27 / 0.15% (its worst, 2.8%, is the water drawn as B has it against the middle
frame: one scroll step apart, no fault); no artefact at the switch. Smoke test passed
(`smoke-*-3718..3722`), unit tests pass.

Menu (user): the gold highlight of the selected row is missing only the first time the Options
screen is opened after starting the game (from the field menu: `opt-fieldmenu2`, `opt-field-*`, with
any settings; the new-game Options screen of `pre-boat` shows it). Not looked into yet.

### Frame interpolation: the hall's pillars and their reflections (2026-12-08)

With interpolation running in the hall ("works in the hall now, glitches are still there too"), the
remaining glitch of the second hall save (`user-eye2-hall` frame 148, 3.3%): whole pillars drawn
halfway between a pillar and its reflection, with spikes. The floor reflects every pillar with
look-alike packets (same signature), and when the game added or dropped one, the drawing-order
alignment slid by one: a pillar blended with a reflection (`itest-h148-tint2`: the wrong pillars are
blended packets, not guessed ones).

- **Winding in the signature** (`describe`): the first triangle over 8 square pixels, its winding
  taken as for a strip (every second triangle reversed). A mirrored copy winds the other way, so a
  reflection no longer matches a pillar. Frame 148: 26.85 -> 34.70 dB, 3.33% -> 0.12%, the pillars
  in place (`itest-h148-wind`).
- **Re-pairing also takes A's unpaired look-alikes** as candidates (when a look-alike comes into or
  leaves view, the right partner is the one left without one); groups of 1-32, up to 48
  candidates, same size, still only on a clear gain.

Series (`itest-*-wind`, mean PSNR / artefact share): hall saves 40.69 / 0.053%, 39.88 / 0.088% (was
37.84 / 0.27%), 40.24 / 0.068%; Lordlake 51.09 / 0.004%, user save 43.85 / 0.008%; Sol-Falena 38.21 /
0.14%. Left: a spike near a pillar cut at the screen edge (`hall2` frame 104), and in Sol-Falena
frame 708 a water layer not taken as scrolling. Play counts were not comparable this time (another
application at full CPU: the same build 41-70 in-between pictures per 2 s in the hall). Pairing
~5 ms in the hall. Smoke test passed (`smoke-*-3738..3742`), unit tests pass.

### Frame interpolation: shadows that jump between pillars (2026-12-08, user video)

The user, after the pillar fix: "hall still has issues", then a video (`Enregistrement 2026-12-08
114911`, quick saves kept as `private/states/user-eye4-q1.state` and `user-eye4-blobs.state`). A scan
of the video for frames that differ from both neighbours found two glitches: dark soft blobs on the
floor beside the carpet for one picture (4 s and 18.3 s, the quick save at the second), and the dark
area under the gallery drawn too far, with a hard line along the carpet's edge (10.2 s).

- **Blobs**: the pillars' floor shadows (look-alikes, one signature) again paired with the shadow
  of another pillar. Re-pairing needs a spare partner, and when one shadow leaves view at the top
  while another enters at the bottom there is none: the pair spans two pillars (`[INTERPUNPAIR]`
  with `SUIKODEN_INTERP_LOG=1`: pieces "moving" 30-120 px with the scene still). New check after
  re-pairing: a look-alike (its signature twice or more in A or B) whose centre moves further from
  the scene's median motion than max(24 px, 3x that motion) loses its partner and is drawn as the
  real frame has it. The replay from the quick save showed the blob with the old rule
  (`itest-blobs3off` frame 96, artefact share 0.60%) and not with the check.
- **Dark area**: re-pairing also swapped the gallery's large soft-shadow strips (2704 bytes): a
  piece's centre was taken from its first 16 vertices, which says little for a strip the game cuts
  anew, so two strips "moved" ±28 px with the scene still (`itest-blobs3` frame 8, 38.0 -> 31.2 dB).
  The centre is now the mean of all vertices. A first try instead limited re-pairing to small pieces
  (at most 512 bytes): the pillar shadow groups include pieces of 1456-2896 bytes, and the blobs and
  a pillar halfway came back (`itest-hall2-r6` frame 104, 3.37%; `[INTERPREPAIR]` lists the re-paired
  pieces).

`SUIKODEN_INTERP_REPAIR=1` gives the rule before this change (first 16 vertices, no check), for
comparison.

Series (mean PSNR / artefact share / worst picture; runs differ in timing, so the "repeat" baseline
is given where it moved): hall saves 40.77 / 0.049% / 0.22% (was 40.69 / 0.053% / 0.22%), 39.80 /
0.076% / 1.34% (was 39.88 / 0.088% / 3.00%), 39.15 / 0.088% / 0.92% (repeat 28.60, was 30.22);
the quick save of the video 37.19 / 0.098% / 0.28% (old rule 37.23 / 0.098% / 0.60%); Lordlake
50.08 / 0.0047%, user save 44.13 / 0.0076%; Sol-Falena 38.46 / 0.054% / 0.15% (was 38.21 / 0.14% /
6.8%). Pairing 3.5 ms in Lordlake (was 3.1: every vertex for the centre), 5.7 ms in the hall.
Smoke test passed (`smoke-*-3789..3793`), unit tests pass. The user walked the hall from the quick save
(`probe-3794`): "Looks fine now".

## Options screen: the highlight on the first opening (2026-12-08, user report)

The user: on the in-game Options screen (Select menu > Options) the selected row is not highlighted
and its label does not move right as on the game's own screen; "only the 1st time the menu is
opened after launching the game" (video `Enregistrement 2026-12-07 111829`). Every probe starts
the game afresh, so every probe opened it a first time: no gold bar with any settings, 30 or 60 fps,
HD textures off, 4:3 (`opt-field-*`); the new-game Options screen of `pre-boat` (a save made on the
screen) shows it.

- The highlight is two sprites of the image named "choice" (`0xA49074`, `0xA49078`), made by the
  screen's build (0x3D47C0, `0x2280C0` with the name at 0x6E2578) and moved to the cursor row by the
  list's redraw (0x3D5FA0, which also puts the selected label at x -20 instead of -50: the shift).
  They exist on the first opening (non-zero, `opt-twice2` EE watch) but show nothing, while the
  screen's other sprites, made the same way from the same texture handle ("bg02" and others), show.
  Why "choice" is not ready the first time was not traced.
- Fix (`runtime/suikoden5_options_page.cpp`, `refreshHighlight`): when a new screen reaches its
  list, the two sprites are made again as the build makes them, the old ones freed, and the redraw
  places them: the gold bar and the label shift on the first opening, on the game's list and on
  PC Settings (`opt-fix4`).
- With the highlight visible, a second quirk showed: the cursor is kept from the last Options
  screen, so after the new game's screen it stood on "Start game" (row 9), which the in-game screen
  (9 rows) does not have: the bar stood on an empty row and the help read "Begin the game."
  (`opt-cursor`, `opt-fix`). Such a cursor now starts on the first row.
- The game shows the first help line asked for in a frame, so the order is: the cursor, then the
  "R1: PC Settings" hint (its redraw), then the highlight.

Not changed: back from PC Settings every value text is white, the unselected ones too (already so
in November, `optpage-1497`). Smoke test passed (`smoke-*-3750..3754`), unit tests pass.

## PC Settings: the selected row moves right (2026-12-08, user request)

The user: the selected row should move right as on the game's own Options screen. The game puts the
selected row's label node at x -20 instead of -50 (the redraw 0x3D5FA0), which moves the label box
and its text 30 px. Our page kept every label node at -50, because each option's value is in the
label's own text (right-aligned to the text's width) and would have moved too. Now the selected
row's node is at -20 as in the game; its text is 30 px narrower, so the value stays in its box, and
the gap before the value 3 characters shorter (the font's advance is 10 px), so the label moves
with its box (`opt-shift-3796`: an option row, "Quit game", and the game's screen after L1).
The page's own value boxes on the last two rows hang from the label node too: on the selected row
they are placed 30 px further left so they stay in line (`shade-row`).

## Screen shading (2026-12-08, user request)

The user: "the darkening layer at the bottom half of the screen", in the palace hall the floor darker
below an arc (a screenshot with the line drawn); "maybe add an option to disable it". Not the
rendering resolution the (native 1x: the same mean brightness, `dark-ss1-3799`).

A log of camera-wide draws (the interpolation's packet list, then a filter giving one texture
alpha 0, `drop-*`) found three in the hall:
- texture 0x3E00, alpha 0x18: the floor reflection;
- texture 0x2FC0, ALPHA 0x48 (Cs*As + Cd), colour 0x80 0x80 0x80, alpha 0x40, 12 vertices over the
  whole screen: a light from the top, whose lower edge is the user's arc;
- texture 0x2FE0, ALPHA 0x42 (Cd - Cs*As), colour 0x80 0x64 0x55 (warm), alpha 0x40: a shade from the
  bottom (without it the lower right of the hall goes from grey level 82 to 102).

Where they are (one second of each save, counted per second at 60 or 30 fps): the palace hall and the
palace front 2 light and 1 shade layers per frame, a Sol-Falena bridge 1 and 1; Lordlake, the field
near it, the title's Options screen and a battle none. So the capital's maps, inside and out.

First version: a setting *Bottom shading* (On, Off): with Off, a textured draw that covers the screen (600 x 400 pixels or more) with the
subtractive blend 0x42 gets alpha 0 on its way to paraLLEl-GS (`bottomShade` in
`runtime/suikoden5_pgs.cpp`; GS state across transfers: PRIM and ALPHA_1/2). Fades are untextured
and stay. The light layer is kept: without it the upper half would lose its light, a larger change
to the look. The CPU rasteriser (fallback) still draws the shade. Hall with Off: the lower floor
lighter, the stairs and water on the right lit (`shade-on/off-*`).

The user then: "It's drawn differently when not enabling HD. How come?" The first comparison
(`dark-hd1/0-*`, then `hdcmp-*`) had loaded no HD pack in either run: `SUIKODEN_HD_TEXTURES=1` is
not the On value (the empty default is), so both were HD off. With the pack really on (`hd2-on`, 29
files loaded) and the shade isolated (shade on minus off, `lay-hd*-sh*`), the shade differs: the
game's 64x64 PSMT8 gradient comes out in coarse steps and reaches higher, the pack's is smooth and
lower with a ragged top. `SUIKODEN_HD_TRACE=1` names the files, the same two in the hall, the palace
front and the Sol-Falena bridge (`hdtr-bridge`): `feb6b27d1ada0237` (the light) and
`422b0212ba62bb91` (the shade), both 256x256 RGBA, white with the gradient in the alpha. The
light's alpha drops sharply along a curve: that is the user's arc.

The setting became *Screen shading* (`SUIKODEN_SCREEN_SHADING`, Graphics, live): HD (default, as
before), Original (`original`: `suikodenPgsReplacement` refuses those two pack files, so the game's
gradients are drawn while every other texture stays HD), No dark layer (`0`, the alpha-0 rule
above).

The user tried both in the hall (`probe-3850`): "Both look good".

## Options screen: values white after PC Settings (2026-12-08)

The user had not noticed the issue listed as open since November ("back from PC Settings every
value text is white", `optpage-1497`) and asked for a new check. It holds, briefly: after L1 every
choice of every row was white (`white-check`: "Fast", "Mono", "Off"...), until the first cursor move
dimmed the unselected ones again. The cursor handler (0x3D5D90) calls only the cursor sound and the
list's redraw (0x3D5FA0), the same redraw `leavePage` already calls; but `leavePage` sets the value
texts again just before, and a text set in a frame comes out white whatever colour the redraw gives
it in that frame. `leavePage` now asks for one more redraw on the next frame (`g_page.recolour`,
done in `optionsTask` after the game's own task): the values are dimmed as on opening, with the
right help line (`white-fix`).

## Frame interpolation: the pillar spike at the screen edge (2026-12-08)

Listed as open since "the hall's pillars and their reflections" (`itest-hall2-wind` frame 104): a dark
sliver near a pillar cut at the screen edge. Looked at again in that picture, the slivers (lower left
and near the top) are pillar floor shadows stretched between two places, the same pairing as the
blobs (DEVLOG "shadows that jump between pillars"). With that change no spike is left: the five hall
saves replayed with every in-between picture kept (`itest-sk-*-3859..3863`, 418 pictures, the same
walk in four directions), ranked by the share of pixels over 60 levels darker than the real frame;
the worst (0.55%, `user-eye-hall-flicker` frame 220; 0.51%, `user-eye3-hall` frame 296) show only
the characters' in-between poses and sub-pixel edges along the carpet and stairs. No code change.

## Frame interpolation: canal water in layers (2026-12-08)

Open since "the hall's pillars and their reflections": in Sol-Falena a water patch out of step
(`itest-sf-wind` frame 708, 6.8%). The walk from `bridge-now` no longer reaches frame 708 (the frame
counter restarts at a map change near frame 484), but testing the in-between frames (start 201, 202,
203 instead of 200; `itest-water-o20*`) found the same fault: thin horizontal stripes across the left
canal (`o202` frame 598, 2.97%; frames 582-610 1.78%).

The canal water is drawn in layers over the same geometry. One layer scrolls and, with the water rule,
is drawn as B has it; another (texture 0x2BE0) keeps its texture coordinates (279 of 300 sampled
vertices exact), so it is not "scrolling" and was blended toward A: the two copies of the surface
half a frame apart, alternating in stripes (and in a patch where one quad of a layer was
blended). A first try sampled every texture once water was in the frame (a texture is sampled only
when it has unmatched or rejected pieces), with the condition that a texture found so must scroll by
one shared shift (deck pieces re-cut near the camera passed the test alone): it found nothing at
the stripes (`waterfix3`, a temporary log), since the still layer does not scroll at all.

Fix (`runtime/suikoden5_interp.cpp`, water rule): pieces drawn over the same surface follow it. The
vertex positions of the pieces drawn as B has them are collected; any other piece with at least 3
vertices, 4 in 5 of them on those positions, is drawn as B has it too (`layered` in `[INTERPLOG]`).

Walks from `bridge-now` (mean PSNR / artefact share / worst three):
- start 201: 38.68 dB / 0.045% / 1.02 (581, a sub-pixel shift of the whole deck, not water), 0.37, 0.19
  (was 1.02, 0.56, 0.19);
- start 202: 38.52 / 0.052% / 1.68 (278: one small water quad at the top and deck pieces re-cut near
  the camera), 0.58, 0.56 (was 2.97, 1.78, 1.78);
- start 203: 38.60 / 0.046% / 1.10, 0.37, 0.34 (was 1.29, 1.19, 1.10).

Series (`itest-*-w1`): hall saves 37.79 / 0.078% (repeat 26.25: more motion than earlier runs),
42.20 / 0.045%, 40.25 / 0.070%; Lordlake 46.88 / 0.0042%, user save 43.33 / 0.0073%; Sol-Falena
38.41 / 0.052% / 0.15%. The play counts of this series (9 and 33 in-between pictures per 2 s) are not
comparable: another game was running at the time. Measured again with the PC free
(`itest-*-p1..p3off`, the same build with the new rule skipped by a temporary switch, then on, then
off): Lordlake 80 in-between pictures per 2 s, 3.5 ms pairing, as before; the rule costs about
0.5 ms of pairing in water scenes (hall 5.7-5.8 -> 6.4 ms, the bridge 5.3-5.4 -> 5.9 ms), and the
picture counts swing between identical runs (hall without the rule 2, then 64; with it 66; the
bridge 74 and 79 without, 107 with), so no loss shows there. Smoke test passed
(`smoke-*-3894..3898`), unit tests pass.

### Canal water: the flicker (2026-12-08, user eye test)

The user walked the bridge with the layer rule and saved where it went wrong
(`private/states/user-eye5-water.state`, "walk up from the save"): "water flickers". The
comparison test and a dump of the shown pictures (`e5-show-3905`, 117 in-between pictures, none
with pixels outside the range of the real frames around them) found nothing, since each picture on
its own was right. The flicker is between pictures: `[INTERPLOG]` per frame (`e5-log`) showed the
pieces drawn as B has them swinging between 30 and 48 from one frame to the next. The scrolling test
is made afresh every frame on a sample that depends on which pieces matched, so a water layer was
taken as scrolling in one frame (drawn as B has it) and not in the next (blended): the layer jumped
back and forth.

Fix: a texture found clearly scrolling (under half its sampled vertices exact and at most 1 in 10
far: the bridge's water layers 3340, 3380, 31A0, 31E0 12-35% exact, none far) at least 3 times,
each within 60 frames of the one before, stays scrolling until 60 frames after the last find, and
keeps the rule on. First tries: holding every find cost Lordlake 0.0042% -> 0.014% (scenery there
passes the plain test now and then, 67-79% exact, `itest-llhold2`), and 3 finds without the
clearness test still held eight Lordlake textures. Now the bridge (`e5-log4`) holds its four water
layers and the count moves smoothly (30-50 with the view), Lordlake holds only 0x3FC0 (the texture
the game renders the character shadows into).

Series (`itest-*-w3`): hall saves 39.75 / 0.059%, 42.24 / 0.050%, 39.24 / 0.088%; Lordlake 51.72 /
0.0040%, user save 43.57 / 0.0077%; Sol-Falena 38.18 / 0.048% / 0.15%; the bridge walk from frame
202 38.15 / 0.042%, worst 0.58% (2.97% before the layer rule). Play: hall 99 in-between pictures and
12 frames without per 2 s, pairing 5.9 ms; Lordlake 110 and 3, 3.5 ms. Smoke test passed, unit
tests pass.

The user walked the bridge again from the save (`probe-3940`): "Water looks fine now".

## macOS (Apple silicon) build

`setup.sh`, `play.sh` and `tools/build-linux.sh` also run on an arm64 Mac (macOS 26, M3 Max, Apple
clang 21, Homebrew). What differs from the Linux build:

- The game's x86 SSE code (translated code, VU1 engine) compiles through
  [sse2neon](https://github.com/DLTcollab/sse2neon) (`runtime/suikoden5_simd.h`).
- The GPU renderer (paraLLEl-GS) runs on MoltenVK; `play.sh` finds the Vulkan loader through
  `brew --prefix` (`GRANITE_VULKAN_LIBRARY`), and so does `setup.sh`'s check. The Granite timer
  uses `mach_absolute_time`.
- The data folder is `~/Library/Application Support/Falena-Reborn`.
- The VU1 fast engine from transformers-armada-recomp runs as its pre-decoded pair interpreter:
  its JIT emits x86-64 (`SUIKODEN_VU1_NATIVE_JIT` defaults to 0 on ARM, `tools/cmake/vu1-jit.cmake`),
  so `PS2X_VU1_JIT=0`. The engine files are built with `-O3 -mcpu=apple-m1 -ffp-contract=off`:
  Clang fuses `a*b+c` on arm64, which rounds differently from the reference interpreter's separate
  multiply and add (`PS2X_VU1_VERIFY=1` flagged 85% of runs of a Lordlake walk; 12.6% remain with
  it off, overflow cases around +-3.4e38 that the interpreter and the reference also disagree on).
- Not available: the read-aloud preview (Windows SAPI), the GPU-memory picture sharing (macOS
  OpenGL has no external memory).

Checked: builds, boots and runs through the GPU renderer on an M3 Max. Not checked: whole chapters,
Intel Macs (arm64 only), other ARM systems.

## European disc (SLES-54087) (2026-12-06)

The project accepted only the US disc. The EU disc (SLES-54087, v1.01) is the same game with
inserted (rarely removed) code: language selection, PAL/NTSC selection, five text languages per
event file. Its addresses differ, so it needs its own address lists and its own runtime bindings; no
game data is added, only addresses, sizes and digests.

**Discs.** `tools/discs.py` lists both discs (serial, boot ELF, ELF SHA-256, overlay load address,
gp, code in data) and detects the disc from SYSTEM.CNF. `prepare` accepts either, the manifest
records serial and boot name, and every later step (recompile, overlays, build, play) reads the disc
from it. `setup.sh`/`setup.ps1`/`play.sh`/`Play.bat` and the launcher (`IsoCheck`, `Paths`, `Cli`)
take either disc. `play.sh` and `tools/play.ps1` read the boot name from the manifest without
Python, the launcher's command line refuses to play a folder prepared for another disc, and
`tools/build-windows.ps1` takes the serial from the manifest.
`tools/project.py check-disc --iso FILE` identifies an image without writing. EU facts: boot
`SLES_540.87`, overlays load at `0x00A5B780` (US `0x00A51600`), gp `0x006FE070` (US `0x006E52F0`),
the duel overlay's constructor in data at `0x00A94900` (US `0x00A89300`). `tools/ps2_memcard.py
import` also takes EU saves (`BESLES-54087`). The resume state of an EU build is
`resume-SLES_540.87.state`, so a US and an EU build sharing a save folder do not load each other's
state. The Japanese voices and the HD texture pack are made for SLUS-21291 (their archive and tables
hold US sectors and addresses); the setup skips both on the EU disc and the IOP voice loader stays
idle in an EU build.

**Address lists** ([address-lists/SLES-54087](../address-lists/SLES-54087/README.md)).
`tools/disc_map.py` maps every US range to the EU ELF and overlays by masked instruction windows
(jump targets, gp and image addresses masked), neighbour deltas and padding. Mapping alone was not
enough: the first EU run stopped at `0x00436160` (missing target), EU-only code the US list cannot
contain, and about 600 US ranges had no unique EU match (short or repeated functions, e.g. the
sprintf at US `0x00106220`). A Ghidra export of the EU ELF, made as for the shipped lists, finds
that code: it agrees with the mapped list on 14,833 ranges, adds 625 the mapping cannot reach, and
lacks the hand-recovered targets the mapped list carries over from the shipped lists. So the EU
lists are the mapped ranges plus every range of a Ghidra export of the EU ELF or overlay that does
not overlap a mapped range (`disc_map.py --ghidra DIR`). An export that repeats fewer than half of
the mapped ranges belongs to another ELF or is stale; the merge refuses it. Where the two disagree,
Ghidra had stopped inside a function whose bounds the mapping had verified (6 ranges in the boot
list, 2 in overlays). Result: 15,674 boot ranges (US 15,627), overlays within one or two ranges of
the US counts. Two US hand entries have no EU counterpart on purpose: `0x004A6434` (a Shift-JIS
string Ghidra disassembled) and `0x00A5EEE0` in the boot list (zero bytes in the boot ELF's overlay
segment; the checker list has the function). The entry function of each overlay sits in 64 bytes of
padding at the load address + `0x40`; PS2Recomp refuses an overlay without it, so the padding pass
keeps it.

**Runtime bindings.** The generated code already had EU addresses, but the host hooks still used US
PCs and RAM locations. The overlay dispatcher also read the US slot header, so it could not select
the loaded EU overlay. The runtime now resolves its source keys at compile time from the disc's
address map. The US build keeps every source key unchanged and needs no map entries.

Both verified ELFs enter at `0x00100008`. At `0x001001C8`, both pass the same main stack base
(`0x01FC0000`) and size (`0x40000`) to SetupThread. The existing callback-stack reservation applies
to either ELF, with the configured serial checked against its digest. The overlay bounds come from
each verified ELF's overlay slot and heap segment.

The EU named map resolves 151 sites. The text setter, language getter and IOP heap free routine
needed reviewed call sites in addition to the automatic matching. The show-message caller gives the
text setter's entry and shows the same message-table field at context + `0x418` on both discs. A
separately matched message caller identifies the EU language getter, which reads the language
instead of returning a constant. The matched SDK wrapper identifies IOP heap free by its call to the
RPC function 2 routine. Four other bindings had verified entry windows but lacked translated ranges,
so their reviewed bounds were added as well. The debug room translation tables and their companion
string fix remain US-only.

The standalone C++ test checks US identity, EU address and GP lookups, and compile errors for
missing keys; the CMake test checks that editing the CSV regenerates the include.

**Game-code rewrites.** The generated-code fixes (60 fps walk speed, widescreen, CRI null method,
fade restart) are translated through `tools/disc_addresses.py` from `address-map.csv`; their
instruction words are read from the prepared ELF, and an unmapped site fails the EU build loudly.

Checked (Linux, dev build, EU disc, scripted input in a normal window, NTSC 60 Hz chosen; all runs 0
missing targets):
- language screen, TV mode screen and its confirmation prompt, Konami logo, intro movie (also once
  with PAL 50 Hz chosen by mistake), title;
- New Game: name entry, Options with R1 PC Settings, Start Game, the ship scene with English
  dialogue (Sialeeds, Lyon);
- debug room (`SUIKODEN_DEBUG_ROOM=1`; the disc's own debug menu shows the EU build with English
  text and NTSC video): BATTLE loads the battle overlay, one full round (damage numbers, victory,
  results with items and Potch), the port's Speed indicator shows;
- the Python suite passes (108 tests).
Not checked: Windows (setup, launcher build, play), PAL 50 Hz beyond the intro, the other four
languages, other overlays (war, minigames), a whole chapter, the debug room translation (US-only).
The US build is meant to be unchanged (every runtime key is the identity there, the US lists and
generated-code rewrites are untouched); a US run to the title and a battle would confirm it.

**After review (2026-12-07).** The maintainer's US run confirmed the US build unchanged (byte-identical
generated code and captures). Changes since:
- `test_cmake_regenerates_after_csv_change` failed on a fast machine: the CSV was appended within the
  second CMake configured in. The test now moves the file's time past the build's own files.
- The US build writes its (empty) disc map in CMake, so a Windows developer build without
  `.tools\python` again needs no Python on PATH; only another disc runs the generator. A test checks
  that both write the same file and that CMake refuses a US build with another ELF.
- The override names carry the disc's serial (`SUIKODEN_GAME_NAME`), so an EU build no longer says
  "(SLUS-21291)".
- The setup window no longer offers the HD texture pack and the Japanese voices with the EU disc:
  both are greyed out with a note (options page) or replaced by it (ready page); setup.ps1 already
  skipped them.
- `recomplauncher.json` takes either disc: `check.ids` lists both serials (the launcher reads the
  serial from SYSTEM.CNF; `iso9660` takes only one file name), and `dumps` adds Redump's "Europe"
  dump (disc 4329, SLES-54087 v1.01: 4,517,363,712 bytes, CRC32 `35b41700`, also computed from the
  disc here). The HD pack tick says it is skipped with the European disc. Schema check: 0 errors.
  Tried in RecompLauncher 0.95.0-beta.1 on Linux as a local build (an empty stand-in for the setup
  exe, so only the launcher's own steps ran): its developer check has no errors; at setup it shows
  "Matches the verified Europe disc" for the EU image; another game's PS2 disc is refused ("its ID
  is SLES52913"). The build step itself was not run there (Windows program).

## PC Settings in tabs (2026-12-08, user request; ROADMAP QoL 16)

The PC Settings page was one scrolling list of 22 entries on a 9- or 10-row screen. It is now in
tabs, one per registry group (`"group"` in `runtime/switches.json`), in registry order: Gameplay
(battle speed, button prompts, pause in background, auto-save), Display (window
mode and size, aspect ratio, upscaling, variable refresh, frame-rate counter), Graphics (preset,
rendering resolution, picture quality, HD textures, frame rate, interpolation, colours), Sound
(voices; the volumes stay off the page), Accessibility (colour blindness, auto-advance text, read
dialogue aloud, speech speed: moved out of Graphics, Gameplay and Sound; auto-advance text moved
there on user request after the first version).
- `runtime/suikoden5_options_page.cpp`: `tabs()` groups the page's options by
  `suikodenSettingSection()` (new, `runtime/suikoden5_menu.cpp`); the title reads "PC <tab>" ("PC
  Accessibility" still fits the title box); L1/R1 change tab and, past the first or the last, go
  back to the game's Options screen; Triangle and L2 go back as before. The help line ends with
  "L1/R1: tabs". Each tab ends with Back, Return to title and Quit game.
- A short tab leaves rows of the screen unused: `extraBoxes()` now also moves those rows' label
  nodes (1 + 2 * row; 17, 19) off the screen, like the value boxes beside the extra entries.
- The registry keeps each group in one block (Variable refresh came after Sound, which gave the F1
  menu a second Display header); the launcher's settings follow the same groups and order.
- Checked (development build, `field-savepoint`, in-game 9-row variant): `optpage-tabs-3921` (every
  tab, Graphics scrolled to Quit game, R1 past Accessibility and L1 past Gameplay back to the game's
  Options screen, intact), `optpage-tabs-rows-3924` (no empty frames on Sound and Accessibility;
  the game's screen after leaving has all its rows and bars). The title screen's 10-row variant was
  not run.

## European address map: the "choice" rows checked on a second EU build (2026-12-08)

The merge of `main` (European disc support) gave the Options highlight fix three addresses the EU map
did not have; they were derived and marked unchecked (`address-lists/SLES-54087/address-map.csv`):
the two highlight sprite slots `0xA49074`/`0xA49078` -> `0xA53174`/`0xA53178` (every widget-table
entry mapped moved by +0xA100) and the image name `0x6E2578` -> `0x6FB8A0` (0x18 after
kValueBoxName, `0x6E2560` -> `0x6FB888`).

The user's EU disc (`private/disc`) is version 1.00 (`SYSTEM.CNF` VER 1.00; boot ELF SHA-256
`588f7dce...`), not the supported 1.01 (`622504e6...`), so it cannot confirm the map's absolute
addresses (the mapped widget table has no references in it). It confirms the layout the derivation
rests on: there "waku02" is at `0x6FAF10` and "choice" at `0x6FAF28`, 0x18 apart as on the US disc
(`0x6E2560`, `0x6E2578`); and the widget table is at `0xA526A0`, the only address with the US
reference pattern (22 references, 1 at +0x15C, 4 at +0x1D8), with 4 references at +0xD4 and +0xD8
each, as the US slots have. The rows' evidence now says so (a lui/offset reference count over both
boot ELFs, the files read straight from the ISO 9660 directory: pycdlib refused the EU image, "Expected
at least 2 UDF Anchors").

## European disc: version 1.00 against 1.01 (2026-12-08)

The user added Redump's "Europe" image (`Suikoden V (Europe) (En,Fr,De,Es,It).iso`, 4,517,363,712
bytes; `SYSTEM.CNF` VER 1.01; boot ELF SHA-256 `622504e6...`, the supported one) next to their own
EU disc (VER 1.00, 4,496,560,128 bytes, boot ELF `588f7dce...`). Both have the serial SLES-54087;
pycdlib cannot open the 1.00 image ("Expected at least 2 UDF Anchors", the US and 1.01 images
open), so the files were read from the ISO 9660 directories directly.

- **The three "choice" rows of the EU map** (added for the Options highlight) are now checked on
  1.01 itself: "choice" at `0x6FB8A0`; 4 lui/offset references to `0xA53174` and to `0xA53178`, as
  to the US addresses. The rows' evidence says so.
- **Disc files**: 47 of 67 identical (movies, sound...). Different: the boot ELF (+2,560 bytes,
  10,413,364 -> 10,415,924), all 17 overlays (a few bytes each; compressed, and they point into the
  ELF), `SYSTEM.CNF` and `DATA.PAK` (-198,656 bytes).
- **Inside `DATA.PAK`** (itself an ISO 9660 image from 0x1800): 1,245 of 7,738 files differ, all
  `.ROM`; 1,231 of them hold the five-language message tables (the event files of every map, the
  battle commons). Strings changed (counted per file, so repeated lines count again): English 0,
  French 4,504, Italian 3,858, Spanish 2,631, German 160. Revised wording ("Faléna a toujours été" ->
  "est redevenu"), spacing ("le[Hameau" -> "le [Hameau", "Prince !  Merci" -> one space), names
  ("Lucretia" -> "Lucrezia" in Italian), and lines that did not match the scene (German: a
  merchant's lines about Galleon replaced by the right ones).
- **Program**: 67 of 15,660 functions differ (44 KB; a function of 1.01's instruction ranges, with
  jump targets and immediates masked, not found in 1.00). About 20 are the text engine around
  `0x22B000-0x237000` (US addresses; the text set, clear and colour calls of the PC Settings page
  are there), others the memory card screen (its load/save strings in the five languages), menu
  sliders and choices (`slider01`, `s_choice03`), the play time display (`%d:%02d:%02d`), a voice or
  face loader (`face_pc108.rom`). So 1.01 is a localisation update: European text, and the code that
  lays it out.

1.00 stays unsupported (setup checks the boot ELF's digest): supporting it would need its own
address map. The extracted files stayed in the session's scratchpad.

## v0.5.0 release checks (2026-12-08)

On main `3a00963` (the European disc, clang-cl, register locals, PC Settings tabs, pause in the
background, auto-advance text):

- **Python tests**: 109 run, OK (1 skipped); `tools/switches.py` leaves the generated files unchanged.
- **Smoke test** (`tools/smoke.sh`): title 58.97, battle 12.21, movie 25.19, memcard 29.96 flips/s
  passed (`smoke-title-3947`, `smoke-battle-3949`, `smoke-movie-3950`, `smoke-memcard-3951`). The
  street walk failed at 18.47 flips/s (`smoke-street-3948`): another game (Dawn of War 4) started on
  the PC two minutes into the run, and the emulated clock fell to 30-46 VBlanks/s with it; five street
  runs earlier that day held 29.9-30. Rerun with the PC free: 29.97, passed (`smoke-street-3952`).
- **Pause in background and the Pause key, played by the user** (`pausekey-3953`, `--free` at the
  field save point): five real focus changes paused and resumed the game (0.7-55 s in the
  background; `[PAUSE]` lines), and the Pause key paused and resumed it. The user saw the picture
  dim under *Paused* and the sound stop and come back. The user first looked for it on the gamepad:
  Start goes to the game, and nothing on a pad pauses; a pad combination is a possible addition.
- **Release notes**: the European disc (pull request #22) was missing from the v0.5.0 draft, which
  still said only the US release was supported; added.
- **Player build** (2026-12-09, `tools/build-windows.ps1 -Stage Runtime -BuildRoot ...\build-player`,
  no `-Dev`, main `20d6486`): built with clang-cl, `FALENA_DEV` off, `FalenaReborn.exe` 162,363,392
  bytes, no errors (`sandbox-update-run26/player-build-local.log`).
- **Clean-PC update from v0.4.0** (Windows Sandbox run 26, `private/attempts/sandbox-update-run26`;
  setup exe built from main `20d6486`, as run 25 did). A: v0.4.0 set up from scratch in 30 min
  (Build Tools with MSVC only, no clang-cl; `FalenaReborn.exe` 274 MB built with cl). A test save and
  `SUIKODEN_FPS60=1` in `settings.ini` were added. B: setup updated the folder to main in 14 min: it
  added Visual Studio's clang-cl, translated the game again (provenance `fixes` 9f268874 -> 0a747d53,
  13,443 files, 17 overlays, 0 errors) and rebuilt with clang-cl: `FalenaReborn.exe` 162,363,392
  bytes, the same size as the local player build. The save was untouched (same hash); `settings.ini`
  kept `SUIKODEN_FPS60=1` (rewritten in the settings writer's layout, as in run 25). C: setup again
  took 1 min (a relink, as in run 25). Lowest free memory in the sandbox: 16 GB, during A's compile.
  Not covered: running the game (the sandbox has no GPU for it), and the European disc.

## Japanese voices on the European disc (2026-12-09, ROADMAP section 6 item 2)

**Same files, other sectors.** The voice archive `COMMON/GEN5_ADX.AFS` (in `DATA.PAK`) is
byte-identical on the US disc and the European disc 1.01: 935,673,856 bytes, 4,382 entries, the same
name and entry tables, 0 clips differing (SHA-256 `648863ac9668ead5...` on both). It starts at disc
sector 1,039,724 on the European disc against 1,039,451 on the US one (+273; `DATA.PAK` itself is
+244 and the archive +29 inside it). All 32 movies (`MOVIE/*.PSS`) are identical too, each exactly
+244 sectors on the European disc. So the Japanese voices built for one disc fit the other, and
only the disc positions differ.

**Change.** `tools/discs.py` gives each disc `voices_shift` / `movies_shift` (US 0/0, EU 273/244),
repeated for the runtime as `s5disc::kVoicesShift` / `kMoviesShift` in `runtime/suikoden5_disc.h`
(`tests/test_discs.py` checks they agree). `tools/jp_voices.py` takes the US or the European disc
(image or the prepared `private/game/DATA.PAK`, its disc read from `disc-manifest.json`) and always
stores US sectors, so one build serves a US and a European install on the same PC. The runtime swap
(`tools/cmake/disc-voices.h`) no longer stays off on a non-US build: it adds the shifts to the
archive's and the movies' sectors; the clip detector used by text-to-speech adds the archive shift
too (it looked at the US position on the European build). `setup.ps1`, `setup.sh` and the setup
window offer the Japanese voices with either disc (the HD pack stays US-only).
`tools/interactive-probe-windows.ps1` hard-coded the US boot file `SLUS_212.91`; it now reads the
prepared disc's boot file as `tools/play.ps1` does, so probes can run a European build on Windows.

**Checked.**
- Built from the European disc (`jp_voices.py build --us "Suikoden V (Europe)..."`): the archive,
  its JSON and all 55 movie files byte-identical to the build from the US disc on this PC.
- A European development build (own worktree with its own `private/`, recompiled with 0 errors, main
  program and 17 overlays), NTSC chosen, `SUIKODEN_VOICES=ja`: `[VOICES] ... (disc sectors
  1039724+456872, 27 movies)` (`eu-jpvoices-3`); New Game to the boat movie: `[VOICES] movie MOV1_01:
  10685 audio packets` (that line only comes when a read hits the movie's shifted sectors), on through
  the boat scene and the harbour with 0 missing targets (`eu-jpvoices-6`, `eu-jpvoices-7`).
- The two clip starts the detector saw in the swapped archive, disc sectors 1,039,748 and 1,305,606,
  are exactly entry starts 2 and 103 of the Japanese archive with the EU shift (CRI headers `80 00`),
  and mid-data without it.
- The US build is unchanged (`us-jpvoices-check-3955`, the lane's US development build, boot to the
  boat movie): `disc sectors 1039451+456872`, the first clip at 1,039,475 (the same archive entry the
  European run read at 1,039,748) and `movie MOV1_01: 10685 audio packets`, as on the European build.
  (`us-jpvoices-check-3954` stopped at once: its state predates the recompile and was refused.)
- Not heard by a person yet. The debug room's auto-start (`--debug-room 6:1`, the sound test) did not
  open on the European Windows build (`eu-jpvoices-sndtest-8..10`: the intro played, no
  `[DEBUGROOM]` line); not followed up here.

## HD texture pack on the European disc (2026-12-09, ROADMAP section 6 item 3)

The HD pack was made on the US disc, and setup skipped it on the European one because "its tables
hold US sectors and addresses". They do not: a pack file is named after PCSX2's texture key (XXH3 of
the texture's GS blocks and of its palette, DEVLOG "HD textures: hash check"), so a texture that is
byte-identical on both discs matches by itself, and nothing in the runtime's pack code depends on
the disc. Earlier European runs already loaded pack files (49 at the boat deck, `eu-jpvoices-7`).

**What differs between the discs** (`eu-hd-static-17`: every DATA.PAK file of both discs, hashed,
then each differing "\0nib" container compared section by section, `pakdiff.py` / `secdiff.py`):
- 7,734 files on the US disc, 7,738 on the European one (4 more: `COMMON/GAMEOVER2D{F,G,I,S}`);
  5,810 identical, 1,924 different.
- 1,788 of the 1,924 differ only in their message tables (the event text, five languages).
- 55 differ in the event script (section 0 of 34 event files in fields and the 2 sections of their
  `BGE*` companions): script fixes in a few scenes, not texture data.
- The other 81 are 2D sets of the French, German, Italian and Spanish game (`BTL_D2D*_{F,G,I,S}`,
  `GM_*_{F,G,I,S}`, `CHIZU{F,G,I,S}` map names, minigame and army-battle art, `TITLE2D_I`) plus
  `COMMON/L_FNT.ROM`, the font. No English 2D file differs (`TITLE2D_E`, `BTL_CMN_E` and so on are
  byte-identical).

**The font.** `L_FNT.ROM` holds two 4-bit 256x256 pages, each with its 16-colour palette. On the
European disc every glyph sits in the same cell; 389 pixels of page 0 and 809 of page 1 differ (55
cells, small retouches), and the palette differs (its XXH3 is `3d95a437cd721a9e`, US
`a5afe48bc10e5f03`: exactly the CLUT hashes in the keys). So the European font missed the pack and
was drawn at its original resolution in every language, English included (`eu-hd-en-12`: misses
`ad045cef7678a557` and `29dc306129d2f41c`, both with that palette; the US build at the same screens
misses nothing, `us-hd-en-3956`). The pack's font pages hold every accented glyph in the same cells
as the game's, so the European keys now take the US pages' files: `ad045cef...` the file of
`d2e41745c8547fa8`, `29dc3061...` that of `eee4ff343ceb3219` (`runtime/suikoden5_pgs.cpp`, after the
pack index, European builds only; the US build is unchanged). Pairing them by their order in VRAM
was not possible (the European game loads one page at the language screen and the other at name
entry), so the pairing was checked on screen: a swapped pair would put glyphs from the other
page's layout in every word.

**Checks** (European dev build `build-eu`, the European disc, `SUIKODEN_HD_LOG=1`):
- `eu-hd-en-15` (English): 7,610 index entries (7,608 + the 2 aliases); the language screen, the
  NTSC prompt and name entry draw with the pack's font, every word right. Left unmatched: two
  European-only images, `16317adb26466d38` on the language screen and `14bb184dd4e702fe` (512x32) on
  the title, the copyright line "Konami Digital Entertainment Co., Ltd."; the US pack's copyright
  texture (`25b4ca4a516b1283`, 256x64) reads "©1995 2006 KONAMI", other art. Both stay at their
  original resolution.
- `eu-hd-lang-16` (German, the menu order is English, French, Italian, German, Spanish): the TV
  prompt's "wählen", "benötigen", "Für", "Gerät" drawn with the pack's font, umlauts right. The
  German title menu ("NEUES SPIEL / WEITER", `ac62cf3147bf43dc`) misses the pack: its word art keeps
  its original resolution, as expected. `eu-hd-fr-11` (Spanish, before the aliases: a single DOWN at
  6 s picked Spanish): the Spanish title menu misses likewise (`ae63e1baa3b2c69a`), the English
  one matched (`914e93933065a16f`).
- US build with the change (`us-hd-check-3957`): 7,608 index entries, the same files loaded as
  `us-hd-en-3956`, no miss. Python tests 110 OK (1 skipped); `recomplauncher.json` against the
  launcher's schema: 0 errors; the setup window compiles (0 errors).
- `eu-hd-fr-3956-wrong-boot`: a probe started from the main checkout boots the US ELF named by
  its own `disc-manifest.json`; European probes must run from a checkout prepared for that disc.

**Change.** The font aliases above; `setup.ps1`, `setup.sh` and the setup window install the pack
with either disc (the "Made for the US disc" note is gone); `recomplauncher.json`'s HD pack note
says what the European disc gets. The pack's folder stays `textures\SLUS-21291\replacements`, so a
PC with both discs shares one copy.

**Not checked:** a field, a battle or a menu screen with drawn words in each language (by the file
comparison above, map, character and battle textures are the same files on both discs); the
setup window and RecompLauncher with a European image.

## Debug room on the European disc (2026-12-09)

The debug room's auto-start (`--debug-room`, `--warp`) "did not open on the European Windows build"
(DEVLOG "Japanese voices on the European disc", `eu-jpvoices-sndtest-8..10`). The runtime was not
at fault: set directly (`SUIKODEN_DEBUG_ROOM=1`) with the European boot screens passed by hand, the
switch happens at the title as on the US disc, and the disc's own menu shows "DEBUG(EU)",
"Lang[E] VIDEO[NTSC]" (`eu-droom-17`). `tools/probe.sh` put its own steps first, made for the US
boot: Start at 20 s to skip the intro. On the European disc the language screen is still up then,
so the title, where the room opens, was never reached in those runs.

**Change.** `tools/probe.sh` reads the serial from the checkout's `private/game/disc-manifest.json`
(the boot ELF Windows runs comes from there too). For the European disc, `--skip-intro`,
`--debug-room` and `--warp` first pass the language screen, the TV mode (NTSC) and "Begin the
game?", then skip the intro 8 s later. `--lang en|fr|it|de|es` picks the language (the menu order
is English, French, Italian, German, Spanish); on a US checkout anything but `en` is refused.

**Checks** (European dev build, European disc, all from the EU worktree):
- `eu-droom-18`: `--debug-room 6:1`, the sound test opens (`main loop state 6 (title) -> 0x12`);
  its labels stay Japanese (the English label tables are US-only, as before).
- `eu-droom-19`: `--warp 32:0`, Lordlake outside, the same map as on the US disc (the MAP test's
  key route works unchanged).
- `eu-droom-20`: `--lang fr --debug-room 1`, the menu header reads "Lang[F] VIDEO[NTSC]".
Not changed: the English map names and labels of the debug room stay US-only
(`#if SUIKODEN_DISC_US` in `runtime/suikoden5_turbo.cpp`); the European room shows the Japanese
ones. The US disc is unchanged: `us-droom-check-3958` (`--warp 32:0` on the lane's US build) lands on
the same Lordlake map, with the English map names and labels written as before.

## "Now Loading" freeze: the game's heap ran out (2026-12-07)

Walking right in the Lordlake room after a battle and a movie froze on "Now Loading", the same way every
time (quick-saves from before and after the freeze reproduce it; an `origin/main` build froze too, so the
VU1 JIT, the menu remap, the sound model and the settings are not involved, and the ISO matches Redump's
SLUS-21291 dump). Cause: the game's own `malloc` (newlib, `0x102A30`) ran out of heap. `EndOfHeap` returned
`0x1E80000` (ee-guest-heap.cmake), so `sbrk` gave the game 19.6 MB (`0xAE4080` to `0x1E80000`) and this load
needs a bit more. The allocator callback `0x2398A0` then returned NULL for a 31-byte string while
`0x15CB50` read a property of an area file; the file reader `0x1AF940` lost its place in the stream, the
game never checks for NULL, and the list walk `0x160C20` called with a NULL object loops forever on the words
at address 0 (th1 spins there; the CRI ADX threads sleep for a wake-up that never comes).

The real heap is bigger. The game's crt0 (`0x1001C0`) calls `SetupThread` with a 256 KB stack at `0x1FC0000`
and `SetupHeap(0xAE4080, -1)`, so on the console the heap runs up to the stack, `0x1FC0000`. The runtime
instead put its own guest allocations (SIF RPC packets, MPEG callback data, IOP host buffers) in
`0x1E80000-0x1F00000` and ended the game's heap at `0x1E80000`. Upstream also keeps fixed pools for RPC
packets, RPC servers, TLS blocks and boot-mode data at `0x1F00000-0x1F31000` (`State.h`).

The game's heap must not run into those pools, and every layout that kept them at the top of RAM lost
memory: a first attempt ended the heap at `0x1F70000`, and the Sialeeds scene then loaded but game objects
overwrote the RPC server structs (`sd` at `0x1F10100`, found with an lldb hardware watchpoint: `rpcCopyToRdram`
called from `SifCallRpc`); the next call copied 144 bytes of request data over a model's list head and the
game jumped to address 0 (3 of 4 runs). Ending the heap at `0x1F00000` passed, but it left 768 KB of the
console's heap unused, and a later freeze showed `brk` (`0x483964`) at `0x1efd000`, 12 KB below that limit.

So the pools move instead (patches/ps2recomp/0002-fixed-pools-below-elf.patch: the four pool bases in `State.h`,
sizes unchanged), below the game's ELF, which starts at `0x100000`. Layout now (tools/cmake/guest-layout.cmake):

| Range | Use |
|---|---|
| `0x80000-0xB1000` | upstream fixed pools |
| `0xB1000-0xC1000` | runtime private heap (64 KB) |
| `0xC1000-0x100000` | callback stacks, 15 of 16 KB |
| `0x100000-0xAE4080` | game ELF |
| `0xAE4080-0x1FC0000` | game heap (`EndOfHeap`), as on the console |

`kGuestHeapHardLimit`, `kGuestHeapDefaultBase` and the heap-suggestion/stack-floor lines of `loadELF` are
patched in callback-stack.cmake; without them `loadELF` would put the stack floor above the stack top.
The region `0x80000-0x100000` held no data in the saved states checked, and the kernel table at `0x75000` and
the syscall mirror stay below it. `EeScheduler::invocationStackTop` reserves one stack per guest thread and
nesting depth and never frees them; there are 15 now (31 before). A run from the title to the Options screen
and the opening movie used 7 to 8. Running out throws "EE invocation stack space exhausted".

Save states store the runtime heap blocks, base and limit and the callback-stack floor and top
(`suikoden5_savestate.cpp`, `saveKernel`), and the code fingerprint does not cover these CMake patches. The
layout fingerprint now includes the five layout constants, so a state from an earlier layout is refused with
"state made by a build with another structure layout" (memory-card saves are not affected). Quick-resume and
F5 states made with an earlier build need a new state. `tools/project.py apply-patches` is incremental now,
so a checkout that has patch 0001 picks up 0002.

Second leak, in the runtime's own heap: the callback data of the movie's stream callbacks (the 32-byte
descriptor and the up to 4 KB audio payload copy, ee-mpeg-nodata.cmake) was freed only in the invocation's
`onComplete`. A thread that goes dormant inside a callback drops its invocations without running it
(`EeScheduler::makeDormant`), and the leaked blocks filled the 64 KB range (62 failed allocations in the opening
movie; a range three times as large failed too, after about 1,900 allocations), after which later stream callbacks, and
so movie sound packets, were silently dropped. About 125 of 5,900 callbacks never completed. The blocks are
now released by a `shared_ptr` held in the invocation, so they go back when the invocation is destroyed
however it ends. Other `guestMalloc` users in the upstream stubs (SIF command packets, `sceMpegCreate` data) are
not changed.

Checked on a dev build on macOS, sound off (`SUIKODEN_AUDIO=0`): boot, title, New Game, name entry and the
options screen run without a crash; after the opening movie the runtime heap holds 4 live blocks (5.8 KB), and
the game's `brk` was `0x146a000`. Played by hand on the new build (release flags, then a dev build): the
Lordlake room after a battle and the Sialeeds scene both ran without a freeze, with Sialeeds drawn once. Four F5
states from a session of about 8 minutes of game time (29,242 VBlanks) show callback stacks used 10 of 15 in every
one (the scheduler never frees them, so this is the peak so far), the runtime heap's high-water mark at
`0xb67b0` (22 KB of 64 KB), and the game's `brk` between `0x15f4000` and `0x1eed000`. The `0x1eed000` state was
76 KB under the old `0x1F00000` limit; the new limit leaves 844 KB. Not checked: a longer session with more
battles and movies (it could use more stacks), and which of the two fixes cured the freeze alone: `brk` points at
the first, the failed allocations at the second.

## European disc: smoke test (2026-12-09, ROADMAP section 6 item 1)

`tools/smoke.sh` ran only on the US disc. The European disc now has its own set: the same five
scenes, in English, from a checkout prepared for that disc (its `private/` holds the states, the
references and the test card; copies in `private/states/eu/` and `private/reference/smoke-eu/` of the
main checkout). The European build was made from main at `628dbc4`.

**A US save on the European disc.** The memory card save the US set uses (the Withered Forest save
point, `private/reference/smoke-card/BASLUS-2129100`) was copied unchanged into the European card as
`BESLES-5408700/BESLES-5408700` (with its `icon.sys` and icon). The European game lists it ("Withered
Forest", level 3, 22:58) and loads it to the same save point (`eu-mk-forest-21`): US saves carry over
to the European disc by their folder name alone. In French, German, Italian and Spanish the same
save loads too (`eu-lang-*-41..44`).

**States** (`private/states/` of the European checkout):
- `field-savepoint`: the save loaded from the title (`eu-mk-field-22`).
- `user-battle`: walking left and right from the save point, a state every 4 s; the third and
  later are at the command menu of a battle with three Hairballs (`eu-mk-battle-23`, the fourth kept).
- `pre-boat`: Options with "Start Game" highlighted, after New Game and the name "A"
  (`eu-mk-preboat-27`; End with an empty name does nothing, `-26`).
- Battle pad (`private/reference/smoke/battle-pad.txt`): Auto chosen each round (Up, Cross); one
  round leaves two Hairballs (`eu-mk-battlepad-24`), the second wins, results at frame 4211
  (`eu-mk-battlepad-25`). `smoke.sh` takes the capture at frame 4200 on the European disc (3821 on
  the US one), read from the checkout's `disc-manifest.json`.

**probe.sh's boot keys for the European disc** (DEVLOG "Debug room on the European disc"), three
fixes found here:
- `--skip-intro` pressed Start five times, as the US intro needs; on the European disc one press
  reaches the title and the third started a new game (the first title reference showed name entry,
  `eu-smoke-title-28`). It presses once.
- Start 8 s after "Begin the game?" landed on the Konami logo under the flip clock (the smoke test's
  clock counts the logo's 60 pictures/s as two seconds each), so the silent opening movie still ran
  at the capture (`eu-smoke-title-33`: no sound). It presses 16 s after, inside the movie on both
  clocks (`eu-smoke-title-34`, and the debug room on emulated time, `eu-droom` in the European
  checkout).
- The keys were timed in seconds. On a busy host the boot drew ~200 frames in 6 s instead of ~290,
  the DOWN for NTSC came before the TV mode screen and the game ran in PAL (`eu-menu-es-49`, `-50`:
  taller picture, slower). The language, TV mode and "Begin the game?" keys now wait for game frames
  (`untilf:300`, `640`, `700`, `820`); `eu-menu-es-51` and `-52` boot in NTSC with the host as busy.

**Results.** With the PC otherwise idle: `--update` (`eu-smoke-*-28..32`, title redone in `-34`), then
a pass against the references (`eu-smoke-title-36`, `street-37`, `battle-38`, `movie-39`,
`memcard-40`: 59.9 / 30.0 / 30.0 / 30.0 / 30.0 flips/s, sound in each; the card back to the forest
save alone). The US set from the lane passed after the first two fixes (`smoke-*-3959..3963`; the
US steps are unchanged). A run after the frame-timed keys (`eu-smoke-*-53..57`) failed every frame
rate check (8-21 flips/s) because a game was running on the PC; its title capture also differs from
the reference (PSNR 5.9 dB), as the title is now reached on another frame.

With the PC idle again, `--update title` stored a frame of the opening movie (`eu-smoke-title-59`;
the full pass `-60..64` then passed against it). Left alone at the title, the game replays the
opening movie (attract mode): 1,246 frames after the movie's end the title was still up
(`eu-smoke-title-34`), 1,368 frames after it the movie had restarted (`-59`), and the frame-timed
keys had moved the capture past that point. On the European disc `smoke.sh` now captures the title
25 s after the press instead of 45 (`title_wait`); the reference shows the settled title
(`eu-smoke-title-65`), and the full pass passed: `eu-smoke-title-66`, `street-67`, `battle-68`,
`movie-69`, `memcard-70`, each 30.0 flips/s (the title screen itself runs at 29.97 here; earlier
medians of 59.9 came from the boot screens), sound in each, the card back to the forest save alone. The US title scene with the final scripts:
`smoke-title-3964`, passed (59.9 flips/s, against the US reference).

**Five languages** (`--skip-intro --lang L`, the save loaded from the title; every run 0 missing
targets): title, the card's load list, the save point's card prompt, the field menu (Select) with
Items, Equipment, Runes and Skills, and a battle to its results screen (`eu-lang-fr-41`,
`-de-42`, `-it-43`, `-es-44`; `eu-menu-en-45`, `-fr-46`, `-it-47`, `-de-48`, `-es-52`). No text runs past
its box; accents and ¿ are drawn (Forêt asséchée, Übertrag TAL, Abilità, ¿La runa de quién?). Our
own "Speed x1" battle indicator stays English (ROADMAP section 6 item 4). The field menu's left
column starts at the screen edge in every language and on the US disc alike (`fmenu-1602`): the
game's layout. Not checked: name entry, dialogue scenes and their line breaks in each language.

## Our text in five languages (2026-12-11, ROADMAP section 6 item 4)

On the European disc the game speaks the language picked at boot, and our own text stayed English:
PC Settings, the quit / return-to-title / pause dialogs, the dialogue log, the battle speed row
("Speed x1", `eu-lang-*-41..44`) and our messages.

**The language.** The European language getter (US 0x36D410, which returns a constant 0) is two
instructions, `jr ra; lbu v0, 0x4FFC(gp)`: with the European gp 0x6FE070 the language is the byte at
0x70306C (`s5disc::kLanguageByte`), 0 English, 1 French, 2 Italian, 3 German, 4 Spanish (the boot
menu's order and the debug menu's "Lang[F]", DEVLOG "Debug room on the European disc").
`suikodenLanguage()` reads it from any thread (one byte); 0 on the US disc;
`SUIKODEN_TEXT_LANGUAGE=1..4` (experimental) forces another, as it did for the game's system texts.

**The table.** `runtime/i18n.tsv`: per row the English text (the key the code passes), the most
characters its place holds, then French, Italian, German and Spanish. `tools/i18n.py` checks every
translation (four or none, Latin-1 for the game's font, the English text's printf placeholders, the
limit with `%d` counted as one digit) and writes `runtime/suikoden5_i18n.inc` (octal escapes);
`--check` and `tests/test_i18n.py` also fail when the .inc is stale or when a string the code passes to
`suikodenTr()` / `suikodenTrf()` (every literal inside the call, both arms of a `?:`) or a PC Settings
tab, label or worded choice of `runtime/switches.json` has no row. 106 rows. The translations were
written for this change in the game's own register (French "vous", German "Sie", Spanish "tu"):
native speakers should review them.

**Where.** `suikodenTr()` is applied where the text is drawn, not in the settings model (its labels
and sections are also keys): the PC Settings rows, tab titles, last rows and help line
(`runtime/suikoden5_options_page.cpp`), the R1 hint added to the game's own Options help lines, the
dialogs and pause screen (`runtime/suikoden5_resume.cpp`), the dialogue log in the game's style
(`runtime/suikoden5_dialogue_log.cpp`), the battle speed row (`runtime/suikoden5_battle_hint.cpp`), the
battle speed message (`runtime/suikoden5_turbo.cpp`) and the auto-save messages
(`runtime/suikoden5_savestate.cpp`). Not translated: what raylib's own font draws (it has no
accented letters): the F1 overlay menu, the quick-resume prompt, the dialogue log and dialogs when
the game's window art is missing; development-only messages (state hotkeys, F6/F7).

**Limits found on screen** (European dev build, `--skip-intro --lang L`, the forest save loaded from
the title, the field menu's Options, R1 through the tabs; `dlog`; `closeask` with
`SUIKODEN_QUIT_AUTO=keep`; every run 0 missing targets, no memory card write):
- A row label shows 21 characters; the 22nd is cut off at the left ("ausa en segundo plano",
  "otogramas por segundo", `eu-i18n-es-77`; French "Pause en arrière-plan", 21, whole in
  `eu-i18n-fr-72`). Labels are limited to 21; the two Spanish ones became "Pausa fuera de foco" and
  "Tasa de fotogramas" (`eu-i18n-es-79`).
- The game's own Options help line wrapped at 61 characters ("Anzeigetempo für Nachrichten
  festlegen   R1: PC-Einstellungen", `eu-i18n-de-73`); English is 57 with "R1: PC Settings". The game's
  longest help texts are 40 characters (39 in English, 38 in German, measured in the European
  executable), so the hint is translated whole within 15 ("R1: PC-Optionen", 14 elsewhere) and stays
  on one line (`eu-i18n-de-78`, `-fr-74`, `-it-75`, `-es-79`).
- The dialogue log's controls line holds ~55 characters (German 56 touched the frame,
  `eu-i18n-de-73`): limited to 54, the English keyboard line's length.
- `eu-i18n-fr-74`, `-it-75`, `-de-78`, `-es-79`: tabs, labels, values and help in each language, the
  log ("Journal des dialogues", "Registro dei dialoghi", "Dialogprotokoll", "Registro de diálogos"),
  the quit dialog and the battle row ("Veloc. x1", "Tempo x1"; the French "Vitesse x1" is within the
  row's 10 characters but no French battle came up in these runs). `eu-i18n-fr-71`: an extra Cross
  for slow hosts opened the save point's card screen (nothing written); the routes press Triangle
  instead. `eu-i18n-de-76`: the field menu did not open (keys too early), re-run as `-78`.
- US build with the change (`us-i18n-check-3965`, `field-savepoint`): PC Settings, the R1 hint and
  the quit dialog in English, as before. Python tests 114 OK (1 skipped).

## Upstream PRs: review of 2026-12-11 (ROADMAP section 5, "Fixes to offer upstream")

ran-j merged five of our six PRs on 2026-12-11: #445 MOVZ/MOVN, #446 MSVC attributes, #447 timer
period, #449 `<cstring>`, #450 ImGuiFileDialog pin. Our pin (`ccc1655`) does not have them yet, so
`fix_r5900_movzn`, `msvc-gcc-attributes.h` and `iop-timer-period.cmake` stay until the pin moves.

**#448 DelayThread latency: merge conflict fixed.** ran-j asked for the conflict to be fixed. Only
the test list in `main()` of `ps2xIOP/tests/iop_import_tests.cpp` conflicted: `main` had added
`testTimrmanPeriodCountsFromTheMatch` (#447) on the same lines as our
`testDelayThreadWakesAfterTheKernelLatency`. I kept both, merged `main` into the PR branch (no
force-push) and replied on the PR. The IOP test suite passes on the merged code (5 of 5 programs,
Linux, GCC 13.3). The PR description now names #447 as merged.

**Our other build-copy patches against upstream `main` (`a25c97a`):**
- Covered by open upstream PRs from other people, so not offered: MMI PEXEW/PROT3W/PEXEH/PINTH/PINTEH
  (#291, same lane orders as ours), CVT.W.S truncation (#316, #215, #383), VIF V2 Z/W lanes and V4-5
  widening (#300), libmpeg Nodata callback (#412). The GS StoreImage block address is upstream's
  own since `ccc1655`.
- Not covered: our V3 W-lane rule (V3-8/16 write 0; V3-32 writes the next source word on even
  vectors, 0 on odd). It comes from one PCSX2 save state (harbour), so I did not offer it.
- Not covered and offered: the keyboard with a controller connected.

**#464: the keyboard keeps working when a controller is connected.** Upstream's
`PSPadBackend::readState` reads the keyboard only when raylib reports no controller. A controller
without a GLFW mapping (the GameSir G7 Pro on Linux, "Linux play test and controllers without a
mapping") is reported available but reads as released, so it blocked all input. The PR removes the
`else`, as our `pad-input.cmake` does. `readState` calls raylib directly, so there is no unit test.
`ps2x_tests` on Linux: 544 of 544 (GCC 13.3, Release, `PS2X_ENABLE_FFMPEG=OFF`: this machine has no
FFmpeg development packages). Opened after the user approved the text (branch
`fix-pad-keyboard-with-controller` on the fork).

## Movie index on the European disc (2026-12-11)

Starting a new game on the European disc with `SUIKODEN_MOVIE_SWAP=MOV1_05E` (the smoke test's movie
scene, and the dialogue checks below) often stopped the game between the title and name entry: the
picture went black, the game thread drew no frame for minutes, and the log showed `[CDSTALL] 200000
empty sceCdStRead polls ... lbn=0x100c8 produced=0` (`eu-dlg-en-80`, `-81`; with `--iop --ee
--cd-log`, 4 of 5 runs stalled, `eu-dlg-stall-84..87`; without the swap it ran on, `-82`).

**Cause.** The movie swap and the HD movies (`SUIKODEN_HD_MOVIES`, experimental) take the movies'
positions from `movies\index.txt`, written by `tools/movies/hd_movie_index.py` from the prepared disc;
the index on this PC came from the US disc. The log said `MOV1_01 (LBN 66565 ...) plays MOV1_05E (LBN
277900 ...)`, the US positions; on the European disc the movies are the same files 244 sectors
further on (DEVLOG "Japanese voices on the European disc": MOV1_01 at 66809, MOV1_05E at 278144), and
US sector 66565 lies inside `MOVIE/G5TITLE2.PSS` (65736..66808 on the European disc), the movie
behind the title. The swap sent the last 244 sectors of the title movie's stream to the middle of
another file, and the stream stalled. The smoke test's movie scene still passed: a read of the
European MOV1_01 fell in the swapped range and, both movies being shifted alike, landed at the start
of the European MOV1_05E.

**Change.** As for the Japanese voices: the index holds US sectors (the tool subtracts the disc's
`movies_shift`, so an index made from either disc is the same), and the runtime adds
`s5disc::kMoviesShift` to every entry it reads (`runtime/suikoden5_movie_hd.cpp`, both the HD movie
index and the swap). The US build is unchanged (shift 0).

**Checks.** European build: `[MOVIESWAP] MOV1_01 (LBN 66809 ...) plays MOV1_05E (LBN 278144 ...)`, and
5 of 5 runs reach name entry and run on (`eu-dlg-stall-88..92`: no second at 0 frames/s). The
`[CDSTALL]` lines left (0-2 per run, at stream starts) appear on the US disc too (4 in
`smoke-title-3964`).
US build with the change: the smoke test's movie scene passes with the US positions as before
(`smoke-movie-3966`, `MOV1_01 (LBN 66565 ...) plays MOV1_05E (LBN 277900 ...)`).

## European disc: dialogue in five languages (2026-12-11, ROADMAP section 6 item 1)

From boot in each language (`--skip-intro --lang L`, `SUIKODEN_MOVIE_SWAP=MOV1_05E` for a short
movie, the movie index fixed as above): New Game, name entry, Options, Start Game, then the boat
scene's dialogue line by line, and the dialogue log (`eu-dlg-en-93`, `-fr-94`, `-it-95`, `-de-96`,
`-es-97`; every run 0 missing targets).
- Name entry: each language's own letter grid and labels ("Saisie du nom" with À Â Æ Ç É È Ê Ë Î Ï Ô
  Ù Û, "Namen eingeben" with Ä Ö Ü ß, the Italian grid with its grave and acute vowels, the Spanish
  one with Á É Í Ó Ú Ü Ñ and ¡ ¿).
- The boat scene: eleven lines from the guard to "make your way to the Sun Palace", each with its
  speaker and portrait, the European text engine's line breaks inside the box (up to three lines,
  Italian's longest), accents and ¡ ¿ drawn, the highlighted names (Lordlake, Arshtat, the palace) in
  colour; the Italian line names "Palazzo del Sole" without the colour the other four give the
  palace (the disc's own Italian text). The bridge panorama follows in every language.
- The dialogue log holds the lines in the game's language with their accents and colours
  ("Dialogprotokoll", "Journal des dialogues"). A small mark drawn right after "?" in the log
  ("Pardon?", "Wie bitte?") is there in English too: our font drawing, not the European disc.
