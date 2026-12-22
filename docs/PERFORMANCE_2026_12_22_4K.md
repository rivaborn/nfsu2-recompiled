# Performance at 4K: anti-aliasing and upscaling (2026-12-22)

The game set to 3840x2160 ran at about 24 fps in the driving race (`decomp/tools/perf_race.ps1 -Route drive`, the
ROG Ally, Radeon 780M, Direct3D 9). This round found why and added FXAA and FSR 1 upscaling
(`src/runtime/post_fx.cpp`).

## What was measured

The GPU, not the processor: at 1024x768 the same race runs at 101 fps with the GPU's 3D engine 38 % busy; at 4K
it is 95 % busy. `decomp/tools/gpu_race.ps1` runs the race with temporary settings (`NFSU2_REG_OVERRIDE`, not
saved) and samples Windows' GPU counters.

| Game resolution | Anti-aliasing                             | fps   | GPU 3D busy |
|-----------------|-------------------------------------------|-------|-------------|
| 3840x2160       | game level 2 (the player's setting)       | 24.4  | 95 %        |
| 3840x2160       | game level 1                              | 38.4  | 89 %        |
| 3840x2160       | 4 samples (`NFSU2_AA=msaa NFSU2_MSAA=4`)  | 38.0  | 91 %        |
| 3840x2160       | 2 samples (`NFSU2_AA=msaa NFSU2_MSAA=2`)  | 44.5  | 87 %        |
| 3840x2160       | off                                       | 49.0  | 85 %        |
| 3840x2160       | FXAA (the new default)                    | 44.4  | 86 %        |
| 2560x1440       | game level 2                              | 47.5  | 83 %        |
| 1920x1080       | game level 2                              | 53.7  | 69 %        |
| 1024x768        | off                                       | 101.3 | 38 %        |

- **The game's anti-aliasing** asks for `D3DMULTISAMPLE_NONMASKABLE` with the quality level = its FSAA setting. What
  a level means is the driver's; here level 1 costs as much as 4 samples and level 2 about 8. At 4K level 2 doubled
  the GPU's frame (`NFSU2_GPU_TIME=1`: 37 ms against 18).
- **Per pass** (`NFSU2_GPU_TIME=1`, timestamp queries at each render target change, read four frames late): the
  biggest "pass" was #12, one of the six 128x128 faces of the car's environment map, at 13-17 ms. It was the main
  scene: this driver applies a render target change only at the next draw, so a timestamp issued after
  `SetRenderTarget` lands before the previous pass's last work, and a pass's cost shows in the one before.
  `NFSU2_GPU_PASS=a-b@frame` logged the surfaces (size, format, samples) of passes a to b in one frame: that is how
  passes 7-12 were recognised as the cube faces and 13 as the multisampled back buffer.
- Buffer locks were ruled out (`NFSU2_LOCK_STATS=1`: all `DISCARD` on dynamic buffers, none over 0.1 ms).

## FXAA instead of multisampling

When the game asks for anti-aliasing, the back buffer and the game's own multisampled targets are created without
samples (`msaa_rewrite` in `src/runtime/d3d9_trace.c`) and one FXAA pass (FXAA 3.11's algorithm, quality preset 12,
written for ps_3_0) smooths the finished frame in Present, before our overlay draws. At 4K: 44.4 fps against 24.4.
`NFSU2_AA=msaa` gives the game's multisampling back (`NFSU2_MSAA=<n>` then sets the sample count).

## FSR 1 upscaling

When the window is larger than the back buffer (the stream's borderless window on the TV; `NFSU2_WINDOW_FILL=1`
makes a local window fill the screen too), the frame goes through FSR 1's EASU and RCAS into a second swap chain the
size of the window, presented instead of the device's own. The game renders at the resolution of its options.

| Game resolution | To a 3543x1993 window          | fps (range of the 5 s windows) |
|-----------------|--------------------------------|--------------------------------|
| 2560x1440       | Present's stretch (as before)  | 62.2 (52-74)                   |
| 2560x1440       | FSR 1, first version           | 45.2-48.7                      |
| 2560x1440       | FSR 1, with the flat exits     | 53.4 (46-59)                   |
| 1920x1080       | Present's stretch (as before)  | 72.6 (59-85)                   |
| 1920x1080       | FSR 1, first version           | 50.0                           |
| 1920x1080       | FSR 1, with the flat exits     | 60.4 (49-72)                   |

- **What the passes cost**, from the frame rate with the passes repeated (`NFSU2_POST_REPEAT=5`): EASU 3.6 ms at
  this output size, RCAS about 1.3 ms, the extra swap chain about 1 ms. The timestamps could not say it: a full
  screen bilinear pass "took" 7 ms by them, waits included. EASU compiles to 377 instruction slots (353 arithmetic;
  the compiler's count is logged), vector slots that this GPU runs per component.
- **Flat-area exits.** Where the four nearest source pixels differ by less than 0.04 in EASU's luma (0..2), its result
  is within that of their bilinear blend (it is clamped to their range): the blend is returned. RCAS returns the
  centre pixel where its five differ by less than half that. EASU went from 3.6 to 1.35 ms; the frames look the same
  (`NFSU2_EASU_FLAT=0`: the full filters everywhere).
- The processor's share is small: state save 0.04 ms, passes 0.02, restore 0.05, the swap chain's Present 0.7 ms.

For 60 fps on a 4K TV: the game at 1920x1080, FSR to the screen. 2560x1440 is sharper at about 53 fps.

## Switches

| Variable                    | Effect                                                                          |
|-----------------------------|---------------------------------------------------------------------------------|
| `NFSU2_AA=msaa`             | the game's multisampling instead of FXAA                                        |
| `NFSU2_MSAA=<0,2,4,8>`      | with `NFSU2_AA=msaa`: that many samples (0: none)                               |
| `NFSU2_UPSCALE=0`           | no upscaling: Present stretches, as before                                      |
| `NFSU2_UPSCALE=bilinear`    | one bilinear pass (comparison)                                                  |
| `NFSU2_UPSCALE=easu`        | EASU without RCAS                                                               |
| `NFSU2_SHARPNESS=<stops>`   | RCAS sharpness, default 0.25 (0 the sharpest)                                   |
| `NFSU2_EASU_FLAT=<luma>`    | the flat-area threshold, default 0.04 (0: the full filters everywhere)          |
| `NFSU2_WINDOW_FILL=1`       | the local window fills the work area (upscaled)                                 |
| `NFSU2_POST_REPEAT=<n>`     | test: the upscaling passes n times a frame (their cost)                         |
| `NFSU2_GPU_TIME=1`          | GPU time per pass every 5 s, our passes as #901-#907, and our processor time    |
| `NFSU2_GPU_PASS=a-b@frame`  | the device calls and surfaces of passes a to b in one frame                     |
| `NFSU2_LOCK_STATS=1`        | vertex and index buffer locks timed, by flags                                   |
| `NFSU2_REG_OVERRIDE=n=v,..` | test: the game reads these settings instead of the registry's and saves nothing |
