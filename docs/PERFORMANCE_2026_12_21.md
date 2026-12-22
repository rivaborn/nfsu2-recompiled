# Windows performance, 2026-12-21: from 9-12 fps to ~60 in a race

The game ran at under 15 fps in races (usually under 10). Measured on the ROG Ally (Z1 Extreme, 1024x768
windowed, test save), Quick Race > Circuit > Resort Loop, Peugeot 206, 3 opponents: the `NFSU2_TAP` route in
`perf_run` reaches the race ~95 s after start. Each figure below is the average of the last six 5-second windows of
`NFSU2_PERF` (in the race); A/B runs were interleaved (A B B A), on one build with a runtime switch where possible,
with nothing else running. The method is the one in coding_workflow (book chapter 33,
`knowledge/switch-decompile-and-port/24-optimizing-nxrecomp.md`): find what limits the frame first, then measure each
change against the frame time distribution, not the fps counter.

## Where the time went

| Question                                  | Answer (baseline)                                                                                                                     |
| ----------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------- |
| GPU?                                      | no: Present ~1 ms a frame                                                                                                             |
| Memory?                                   | no: working set ~350 MB, no paging, 4-5 GB free                                                                                       |
| CPU, render thread                        | waited 45-100 ms a frame on the sound library's mutex                                                                                 |
| Why did the sound thread hold it so long? | its mixer is code the sound library writes at run time; each `call` from it into a lifted helper faulted into the VEH (1,453 a frame) |

## The changes, in order

| Step                                                   | Switch (off)                            | Before          | After                | Gain |
| ------------------------------------------------------ | --------------------------------------- | --------------- | -------------------- | ---- |
| mixer call sites patched to stubs                      | `NFSU2_CALL_PATCH=0`                    | 6.5-10 fps      | ~20 fps (50 ms)      | x2-3 |
| lookup cache, device-method map, no DirectInput checks | none                                    | ~20 fps         | ~24 fps (41 ms)      | +20% |
| mixer helpers run as the original code                 | `NFSU2_MIXER_NATIVE=0`                  | 19-25 fps       | 28-31 fps (32-36 ms) | +25% |
| generated code `/O2` instead of `/O1`                  | `NFS_GEN_OPT`                           | 29.4 / 29.8 fps | 34.8 / 34.7 fps      | +17% |
| hot device methods called directly                     | `NFSU2_D3D_DIRECT=0`                    | 34.6 / 36.7 fps | 40.5 / 41.3 fps      | +14% |
| x87 stack as a window                                  | `RECOMP_X87_WINDOW`                     | 37.7 / 38.5 fps | 46.5 / 47.4 fps      | +23% |
| registers in locals, guest memory not volatile         | `RECOMP_LOCAL_REGS`, `RECOMP_MEM_QUAL=` | 48.0 / 46.9 fps | 55.3 / 51.5 fps      | +12% |
| repeated state calls not sent                          | `NFSU2_D3D_FILTER=0`                    | 53.4 / 52.5 fps | 55.6 / 54.9 fps      | +4%  |
| no native-range check at each function entry           | `NFS_NATIVE_RANGE_AID`                  | 53.2 / 52.7 fps | 54.7 / 54.7 fps      | +3%  |

**Patched call sites.** The sound library builds its mixer in private RWX memory (allocation ~0x24DC0000) and calls
23 helpers at 0x71FEEF-0x720FF8. Guest pages are not executable, so every `call rel32` faulted and the VEH ran the
lifted helper. `patch_call_site` (native32) rewrites a faulting `E8 rel32` in private RWX memory to call a 16-byte
stub (`mov eax, va; jmp cb_tramp`); 791 sites. The render thread's wait fell from 102 to 4 ms a frame.

**Mixer helpers native.** Even patched, each helper call took the machine lock and crossed into the lifted model
(1,453 times a frame). `nfs_mixer_native_init` makes 0x71F000-0x722000 executable again, so the generated mixer
calls the original helpers. They are leaf code (all bodies start and end inside the range, no thread starts there);
lifted callers still call the lifted bodies. Sound thread CPU 47% to 10%, lock hand-overs ~2,600 to 139 a frame.

**Direct device calls.** A race frame makes ~43,000 Direct3D calls. Through the bridge each one copied 24 argument
slots, checked the x87 stack and the last error and ran both trace hooks. `native32_set_direct` answers 20 device
methods and every d3d9 AddRef/Release inside the lifted model: the shim reads the arguments from the guest stack and
calls the device with the machine held. Present, Reset, EndScene, Clear and the render-target calls stay on the
bridge. Native calls fell from ~16,000 to ~1,100 a frame.

**Local registers, non-volatile memory.** The Windows build still had the eight guest registers as globals and every
guest memory access `volatile`, so the compiler reloaded registers after each store and could not keep a load. The
Android build has used `RECOMP_LOCAL_REGS` and `RECOMP_MEM_QUAL=` since its difftest validation; MSVC does no
type-based alias analysis, so no `-fno-strict-aliasing` equivalent is needed. Loading the race also got quicker.

**Repeated state.** 35,800 of the ~42,900 calls of a race frame set a value already set. The shims keep the last
value of each render, sampler and texture-stage state, texture and shader with a generation; the generation moves at
device creation, Reset, Present (the overlay draws natively), Begin/EndStateBlock and any state block's Apply, and
calls go through while a state block records.

**Result.** The release build (`build`, all of the above) in the race: **58.3 fps on average, median frame 16.5 ms,
p95 20.5 ms** (window range 49.8-64.1 fps), against 9-12 fps and a median of ~80 ms before. The car stands at the start
line in these runs (the route does not drive), so a driven race with more on screen may be somewhat slower. The
slowest windows are still under 60: the remaining frame is mostly the game's own lifted code (~11-12 ms), then the
d3d9 runtime and driver (2-3 ms), the machine lock (~1 ms) and the bridge (~1 ms). The open levers are PGO/LTCG of the
generated code (455 MB of C: more memory than this machine has free for one link) and better code from the lifter.

## What did not help

| Experiment                                             | Switch                     | Result                                     |
| ------------------------------------------------------ | -------------------------- | ------------------------------------------ |
| keep the machine across the whole generated mixer      | `NFSU2_KEEP_MIXER=1`       | slower: the render thread starved          |
| keep it for a 2 ms slice even when a thread waits      | `NFSU2_KEEP_SLICE_US=2000` | slower: priority inversion                 |
| keep Direct3D calls only when nobody waits (KEEP_FREE) | `NFSU2_KEEP=0`             | about equal (~40 ms then); left on         |
| spin 4,000 pauses before sleeping on the lock          | `NATIVE32_SPIN=4000`       | 54.1 against 52.9 fps: noise               |
| keep the machine across calls that cannot wait         | `NFSU2_KEEP_CHEAP=1`       | 55.6 against 55.6 fps (4 pairs): no gain   |
| D3DX effect code as the original machine code          | `NFSU2_NATIVE_RANGE`       | crashed at start (0xC0000029): not pursued |

## Streaming to the TV

The scripted race drives now (`NFSU2_TAP=...,01@100000+85000` holds Throttle). One driving race each, `NFSU2_PERF=2`:

| Setup                                     | fps  | Median frame |
| ----------------------------------------- | ---- | ------------ |
| this PC's screen, windowed                | 62.9 | 16.9 ms      |
| streamed (2560x1440 at 125 %, HDR, AV1)   | 43.5 | 23.0 ms      |
| streamed, DPI-aware (`NFSU2_DPI_AWARE=1`) | 52.2 | 20.0 ms      |

- Not DPI-aware, the game got a 2048x1152 window on the 125 % stream display, which the compositor stretched every
  frame. DPI-aware is now the default when streaming.
- Present stays under 1 ms a frame streamed: the GPU does not limit. The CPU's effective clock fell from ~108 % of
  base in the menus to ~90 % in the streamed race (the APU shares one power budget with the capture and encoder).
- The power mode sets that budget. The Windows plans named Silent / Performance / Turbo have the same processor
  settings, so switching only the plan changes nothing; the firmware's thermal policy does (ASUS WMI device
  0x00120075: 0 Performance, 1 Turbo, 2 Silent; `launchers/asus_power_mode.ps1`, which the Stream launcher runs).
  Armoury Crate overrides it while installed, so it was removed (the ASUS System Control Interface driver stays).

Power mode, without Armoury Crate (the rows above were measured with it; its "Performance" had higher limits than
the firmware's). 16-thread load, alternating: Performance 85 / 70 % of base clock, Turbo 106 / 107 %. Streamed
driving race, DPI-aware, `NFSU2_PERF=2`, one race each (2026-12-21):

| Streamed race | fps  | Median frame | CPU clock driving |
| ------------- | ---- | ------------ | ----------------- |
| Performance   | 45.7 | 21.4 ms      | 83 % of base      |
| Turbo         | 57.7 | 18.1 ms      | 106 % of base     |

Turbo: +26 %. (Its range, 47-78 fps, is wider: in the last windows the car was stuck facing scenery. A stream started
right after another one ended did not connect: the SHIELD needs a pause between streams.)

- Driving, the game thread's samples: lifted code 67 %, waits ~11 % (lock, GPU), d3d9 and the driver ~9 %, the
  runtime 5 % (indirect-call lookup 1.4 %), the CRT's float-to-integer helpers ~2 %.

## Toward a steady 60 (second round)

The question after streaming: what stands between the race and a steady 60? Each change was measured by itself on the
handheld, Turbo on, uncapped (so the headroom above 60 shows): the scripted driving race (`decomp/tools/perf_race.ps1
-Route drive`), `NFSU2_PERF=2`, the last 14 windows of 5 s, two A/B pairs in alternating order (four for PGO). The
fps of a run swings between ~50 and ~110 with what is on screen, so single runs mean little; the pooled pairs do.

| Change                                                                | fps (A -> B)  | p95 ms       | frames over 16.7 ms |
| --------------------------------------------------------------------- | ------------- | ------------ | ------------------- |
| CRT `_ftol` / `_ftol2` as native overrides                            | 69.2 -> 74.8  | 18.5 -> 16.9 | 33.7 -> 19.2 %      |
| state blocks' Capture/Apply, buffers' Lock/Unlock as direct calls     | 72.6 -> 75.5  | 17.5 -> 16.5 | 27.3 -> 11.5 %      |
| per-call-site cache of indirect-call targets                          | 78.7 -> 76.7  | 15.8 -> 16.8 | 18.3 -> 18.1 %      |
| narrowed calls (lifter: registers and flags each call can see)        | 71.9 -> 77.3  | 17.8 -> 16.6 | 27.5 -> 18.1 %      |
| PGO of the 197 hottest functions (`recomp_hot.c`)                     | 70.7 -> 80.1  | 17.3 -> 16.1 | 19.8 -> 13.6 %      |
| Turbo for local play too (the final build, Performance -> Turbo)      | 78.2 -> 85.4  | 16.2 -> 15.1 | 10.8 -> 9.4 %       |

The A of each row is the build before it (the absolute numbers drift between sessions by a few fps, the reason for
pairs). All are on in the release build except the call-site cache (no gain: the check at 16,000 call sites costs
what the lookup saved; `RECOMP_ICALL_CACHE`, off). Final, Turbo, driving: **85.4 fps, median frame 12.0 ms, p95
15.1 ms, 9.4 % of frames over 16.7 ms** (was ~69 fps and a third of frames over 16.7 ms at the start of the round).
The p95 is under 16.7 ms: the slow tenth of a second is now the busiest stretches of the track, not the average.

- **The "unexplained wait"** (ZwWaitForMultipleObjects ~6 % and NtWaitForAlertByThreadId ~5 % of the game thread's
  samples) was not one stall. The profiler now keeps, for a sample in a system DLL, only stack values that follow a
  call instruction (the first version took any value pointing into the exe and named data variables and stale
  frames). With that: ~4.5 % is the AMD driver's own synchronisation inside draws and Present (ordinary submission;
  `NFSU2_PERF=1`'s new "direct device calls" line: draws ~0.65 ms a frame, 0.65 us each), ~3.8 % the machine lock.
  What could go was ~700 calls a frame still through the bridge: `IDirect3DStateBlock9::Capture`/`Apply` (vtable
  slots 4 and 5, ~350 each: the game saves and restores state around its draw groups) and buffers' Lock/Unlock. They
  are direct calls now (`NFSU2_D3D_DIRECT_OBJ=0`: off).
- **`_ftol`** was 5 % of the game thread's samples (its rounding calls in the CRT). Its contract is C's truncating
  double-to-int64 conversion, with x87's integer indefinite for NaN and overflow (`src/runtime/overrides.c`).
- **Narrowed calls.** Every lifted call wrote the eight registers to the globals, reloaded eight after, stored four
  flag words, and every return wrote eight back. `scripts/call_effects.py` works out, for each function, which
  registers its entry values feed (liveness over its blocks, its callees' needs closed over the call graph), which it
  may change (less the ones it saves on entry and restores before every return: MSVC's ebx/esi/edi/ebp), which
  globals may change while it runs, and whether it reads the flags it is called with; `run_lift.py lift --effects`
  passes that to the lifter. 74 % of functions need fewer than eight registers handed over; on average a call moves
  4.7 fewer of 16 values. Two rules were wrong at first, both found by crashes and worth keeping in mind:
  1. A return may skip a register only if no global of it changed while the function ran, counting what its callees
     write back and what it stores itself before a narrowed call (a function that saved esi, changed it and passed
     it to a callee left its esi in the global; an indirect caller, which reloads all eight, picked it up).
  2. The yield in loops (`RECOMP_BACKEDGE`) wrote all eight registers out mid-function; a mixer that runs ebp as a
     counter, saved and restored, left its counter in the global. The yield now puts the globals back.
  `cmake -DNFS_NARROW_GATE=ON` makes the narrowing switchable at run time (`NFSU2_NARROW=lo-hi` by callee VA,
  `NFSU2_NARROW_RET=0`) for bisection. Calls can be gated in any mix; returns only all or none (a function returning
  in full writes back registers its narrowed callers count on finding unchanged; gating returns by range made a
  bisection chase a crash of the gate's own making).
- **PGO** of all 455 MB of generated code needs more memory for one link than the machine has; the hot functions
  can have it. `run_lift.py lift --hot config/hot.txt` writes the 197 functions with at least 0.05 % of the samples
  (53 % of all samples) to `recomp_hot.c`; `cmake -DNFS_HOT_PGO=INSTRUMENT|OPTIMIZE` gives that one file /GL and
  links with /LTCG and the profile; `scripts/pgo_train.ps1` builds, trains on the driving race (the runs end by
  killing the game, so the counts are swept with pgosweep while it runs) and builds the optimised exe. The .pgd stays
  in `build/`.
- **Running the guest threads in parallel** was not built. The render thread waits ~5 % of a frame for the machine
  lock, the most it could give, and the earlier lock experiments (above) gained nothing; parallel threads need a
  register file per thread through the whole runtime (the x87 window, the flag globals, the lookup caches).
- **Turbo** now comes with `Play NFSU2 Recomp.bat` (and so with streaming), back to the previous mode when the game
  closes; `NFSU2_TURBO=0`: off.

## Measuring

- `NFSU2_PERF=1`: every 5 s (`NFSU2_PERF_SEC`) the frame times (median, p95, p99, max, over 33/50 ms), native calls by
  thread (time and count), the render thread's waits by call site, unnamed native targets, callbacks by fault,
  the machine lock per thread (held, waited, takes, hand-overs), threads' CPU and memory. It costs a few per cent.
- `NFSU2_PERF=2`: frame times only.
- `NFSU2_PROFILE=1`: the sampling profiler (names come from exported symbols only: static functions show up under
  the nearest exported name).
  For samples in system DLLs it lists their callers: return addresses only (values after a call instruction), the
  first three of any module and the first into the exe. `NFSU2_PROFILE_FROM=<ms>` starts it late, `NFSU2_PROFILE_TOP=N`
  lists N functions (80), `NFSU2_PROFILE_LINES=1` adds source lines.
- `D3D_TRACE=1`: the Direct3D usage report (off by default now: its NaN scans and set inserts cost time each call).
