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

## Measuring

- `NFSU2_PERF=1`: every 5 s (`NFSU2_PERF_SEC`) the frame times (median, p95, p99, max, over 33/50 ms), native calls by
  thread (time and count), the render thread's waits by call site, unnamed native targets, callbacks by fault,
  the machine lock per thread (held, waited, takes, hand-overs), threads' CPU and memory. It costs a few per cent.
- `NFSU2_PERF=2`: frame times only.
- `NFSU2_PROFILE=1`: the sampling profiler (names come from exported symbols only: static functions show up under
  the nearest exported name).
- `D3D_TRACE=1`: the Direct3D usage report (off by default now: its NaN scans and set inserts cost time each call).
