# Need for Speed Underground 2 — Recompiled


### Android downloads / Descargas Android

[Underground 2: latest version](https://github.com/codepdbh/nfsu2-recompiled/releases/latest)

| APK | Architecture |
|---|---|
| [ARM64 / 64 bits](https://github.com/codepdbh/nfsu2-recompiled/releases/latest) | arm64-v8a, recommended |
| [ARMv7 / 32 bits](https://github.com/codepdbh/nfsu2-recompiled/releases/latest) | armeabi-v7a; requires Android with 32-bit app support |

Android 10+ and Vulkan 1.1+. Both APKs use the same package and signing key;
install the architecture supported by your device. Original game data is required.
Audio, pacing and validation details: [runtime follow-up](docs/AUDIO_FRAME_PACING.md).
Issue-driven changes and remaining limits: [16 October review](docs/ISSUE_REVIEW_2026_10_16.md).

<div align="center">

<img src="docs/images/logo.png" alt="NFSU2 Android Evolved Logo" width="220" />

### **Static Recompilation of SPEED2.EXE into Native C (x86 & ARM64)**

[![Platform](https://img.shields.io/badge/Platform-Windows%20x86%20%7C%20Android%20ARM64-blue.svg)](#status)
[![Graphics](https://img.shields.io/badge/Graphics-Direct3D%209%20%7C%20Vulkan%20(DXVK)-orange.svg)](#graphics--vulkan-runtime)
[![Audio](https://img.shields.io/badge/Audio-AAudio%20%7C%20DirectSound-green.svg)](#audio--multimedia)
[![Status](https://img.shields.io/badge/Status-Playable%20Race%20Prototype-brightgreen.svg)](#status)
[![License](https://img.shields.io/badge/License-MIT%20(Tooling)-lightgrey.svg)](#legal)

*A full static binary recompilation of **Need for Speed: Underground 2** (`SPEED2.EXE`, x86-32) into clean, portable C code using an enhanced fork of [pcrecomp](https://github.com/sp00nznet/pcrecomp).*

[🎮 Android Showcase](#gameplay-showcase) • [⚡ Features](#features) • [📊 Status](#status) • [🛠️ Build Pipeline](#pipeline) • [📱 Android Guide](#android-port) • [⚖️ Legal](#legal)

---

</div>

## Gameplay Showcase

> Real-time screenshots captured running natively on **Android (ARM64)** with DXVK Native over Vulkan 1.3:

<div align="center">

| **In-Game Night Race (Overtake & HUD)** | **Car Customization & Tuning Garage** |
|:---:|:---:|
| <img src="docs/images/android_race_action.png" alt="Android Race Action" width="460"/> | <img src="docs/images/android_garage_tuning.png" alt="Android Garage Tuning" width="460"/> |
| *Real-time race against AI with active touch HUD & analog gauges* | *Full 3D vinyl, rim and chassis rendering in the garage* |

| **Driving Perspective & Telemetry** | **Customizable Touch Controls & Styles** |
|:---:|:---:|
| <img src="docs/images/android_race_gameplay.png" alt="Android Race Gameplay" width="460"/> | <img src="docs/images/android_controls_styles.png" alt="Android Controls Customization" width="460"/> |
| *Smooth 35–51+ FPS gameplay on Samsung Galaxy S24 Ultra (SM-S938B)* | *Live layout editor, button scaling, gyroscope tilt & layout presets* |

| **Interactive Button Layout Editor** | **Native Game Launcher & Settings** |
|:---:|:---:|
| <img src="docs/images/android_controls_editor.png" alt="Controls Editor" width="460"/> | <img src="docs/images/android_launcher.png" alt="Android Launcher" width="460"/> |
| *Drag, resize and save personalized control profiles* | *Automatic internal storage detection, language & FPS limits* |

</div>

---

## Features

- **⚡ Native Binary Recompilation**: Translates 27,700+ x86 functions into standard C code. No JIT compiler, no virtualization layer and no dynamic translation overhead at runtime.
- **📱 Android ARM64 Runtime**: Native execution on modern mobile devices with portable virtual memory management, structured exception handling and POSIX thread synchronization.
- **🌋 Vulkan Graphics Acceleration**: Full Direct3D 9 to Vulkan translation powered by an embedded port of DXVK Native.
- **🎮 Fully Customizable Touch Controls**:
  - Drag-and-drop on-screen controls editor with button scaling and persistent named layouts.
  - Preset control themes: *Clásico*, *Xbox*, and *PlayStation*.
  - Gyroscope / Tilt-based accelerometer steering for an intuitive driving experience.
  - Dedicated driving buttons: Steering, Handbrake, Nitrous (N₂O), Brake/Reverse, and Throttle.
- **🖥️ In-Game Resolution & FPS Scaler**:
  - Dynamic render resolution scaling (25%, 50%, 75%, Native Display, 720p).
  - Configurable frame rate limiters (Uncapped, 30 FPS, 60 FPS, 120 FPS) to balance thermals and battery endurance.
- **🔊 Low-Latency Audio**: Native PCM streaming using Android's AAudio backend with automatic buffer underrun protection.
- **🌐 Multilingual Support**: Detects and loads your game's language files (Spanish, English, French, German, Italian, etc.) directly from phone storage.

---

## Architecture Overview

```
                          ┌────────────────────────┐
                          │   SPEED2.EXE (x86)     │
                          └───────────┬────────────┘
                                      │
                         [ pcrecomp disasm32 ]
                                      │
                         [ lift32 (+ simd32) ]
                                      │
                          ┌───────────▼────────────┐
                          │  27,742 C Functions    │
                          │   (~8.9M lines C99)    │
                          └─────┬────────────┬─────┘
                                │            │
           ┌────────────────────┘            └────────────────────┐
           ▼                                                      ▼
 ┌──────────────────────┐                               ┌──────────────────────┐
 │     Windows Host     │                               │    Android ARM64     │
 │  MSVC x86 Toolchain  │                               │   Android NDK / C++  │
 │  Direct3D 9 / Win32  │                               │   DXVK Native/Vulkan │
 └──────────────────────┘                               └──────────────────────┘
```

> [!IMPORTANT]
> **This repository contains no copyrighted game code or assets.** You must own a legitimate copy of Need for Speed Underground 2 and provide your own game files. All generated code and analysis artifacts are produced locally on your machine.

---

## Status

Current state as of **October 2026**:

| Milestone / Component | Platform | Status | Details |
|---|---|:---:|---|
| **M0 C Generation** | Any | **DONE** | 27,742 functions, 8.9M lines of C, 0 lift failures |
| **M1 Compiles / M2 Links** | Windows | **DONE** | MSVC x86, 0 errors (~4.5 min on 16 threads) |
| **M3 CRT / M4 Entry / M5 WinMain** | Windows | **DONE** | Game startup runs fully recompiled (registry, timers, threads) |
| **M6 Window / M7 D3D9 / M8 First Frame** | Windows | **DONE** | Device initialization, window management and rendering |
| **M9 Intros / M10 Menus** | Windows | **WORKING** | FMVs play, menus render, full keyboard and controller input |
| **Car Rendering & Visuals** | Win / Android | **WORKING** | Fixed 16-bit signed flag bug; cars, vinyls and headlights render accurately |
| **Race Loading & Gameplay** | Win / Android | **PLAYABLE** | Resort Loop and Quick Races load; acceleration, steering, nitrous, AI traffic active |
| **ARM64 Android Port** | Android | **PLAYABLE** | 35–51+ FPS at 1170×540 on Snapdragon 8 Gen 3; touch controls and audio active |
| **Surface Recovery & Pause** | Android | **VERIFIED** | Clean background/resume without losing process or graphics state |
| **Frame Rate Limiter & Scaler** | Android | **DONE** | 30/60/120 FPS frame caps and dynamic resolution modes implemented |

---

## Tested Game Build

| Property | Details |
|---|---|
| **Binary File** | `SPEED2.EXE` (4,800,512 bytes) |
| **SHA-256 Checksum** | `f9dd86c054878ce6276beb07c1fd61874f7a1e4bf1f241b084c65b73e24168a7` |
| **Embedded Date** | `Feb 9 2005` (online `VERS` field) |
| **Binary Format** | Unpacked image (`.text` clean code, rebuilt imports, relocations preserved) |

*For deep binary details, see [docs/NFSU2_BINARY_REPORT.md](docs/NFSU2_BINARY_REPORT.md).*

**Other SPEED2.EXE builds.** Widescreen hooks are tied to the exact code of the lifted executable. The default table (`config/hooks.txt`) is for the build above. The build with SHA-1 `f4bb0d99…` used by the R36S port has its own table (`config/hooks-f4bb0d99.txt`): set `NFSU2_EXE_BUILD=f4bb0d99` both when lifting (`scripts/run_lift.py`) and when building (CMake reads the same variable). A different build needs its own `config/hooks-<build>.txt` and table in `src/runtime/widescreen.c`.

---

## Requirements

### Windows Host
- Windows 10 / 11 64-bit
- Visual Studio 2022 / 2026 with C++ x86 desktop development toolset (MSVC)
- LLVM / Clang (for differential testing)
- Python 3.10+ with dependencies:
  ```bash
  pip install capstone pefile unicorn keystone-engine
  ```
- Enhanced pcrecomp submodule with patches 0001–0011 applied:
  ```bash
  git clone https://github.com/sp00nznet/pcrecomp.git ../pcrecomp
  cd ../pcrecomp
  git checkout 35548b8
  git am ../nfsu2-recompiled/patches/pcrecomp/*.patch
  ```

### Android Build
- Android SDK Platform 35 / Min SDK 26 (Android 8.0+)
- Android NDK (r25c or newer with Clang ARM64)
- Vulkan 1.3 capable Android device (Vulkan 1.1 fallback in development)

---

## Pipeline

Follow these steps to generate the C code and build the executable:

```bash
# 1. Initialize MSVC x86 environment in Git Bash
source scripts/vsenv.sh x86
GAME="/path/to/Need for Speed Underground 2"

# 2. Normalize executable (restores relocation directory without modifying original)
python scripts/normalize_exe.py "$GAME/SPEED2.EXE" work/SPEED2.analysis.exe

# 3. Scan seeds: vtables and RTTI
python ../pcrecomp/tools/cpp/vtable_scan.py work/SPEED2.analysis.exe --seeds work/vtable_seeds.json
python ../pcrecomp/tools/cpp/rtti.py        work/SPEED2.analysis.exe --seeds work/rtti_seeds.json

# 4. Generate function catalog with basic blocks (~5 min)
python scripts/run_lift.py catalog work/SPEED2.analysis.exe work/seeds_all.json work/catalog.json

# 5. Lift assembly to portable C (~3 min) -> src/recomp/gen/. call_effects.py (~3 min) finds what each function's
#    calls must hand over (narrowed calls: +7.5 % race fps); --hot puts the profile's hot functions in recomp_hot.c
python scripts/call_effects.py work/SPEED2.analysis.exe work/catalog.json work/call_effects.json
python scripts/run_lift.py lift work/SPEED2.analysis.exe work/catalog.json src/recomp/gen \
    --effects work/call_effects.json --hot config/hot.txt

# 6. Build and run native Windows host
scripts/build.sh
scripts/run.sh [--fullscreen]

# 7. Optional, +13 % race fps: profile-guided optimisation of recomp_hot.c (an instrumented build, a scripted race
#    on a COPY of a save, the optimised build; the .pgd stays in build/)
powershell -File scripts/pgo_train.ps1 -GameRoot "$GAME" -SaveDir <copy of a save>
```

### Windows: launchers, saves and Stream to TV

`scripts/deploy_windows.ps1 -Dest C:\Games\NFSU2 -GameRoot "<installed game>"` copies the build and the launchers
in `launchers/` to a games folder (the exe in `build\`, the installed game's folder in `game.path`):

| Launcher                                 | What it does                                                                                   |
| ---------------------------------------- | ---------------------------------------------------------------------------------------------- |
| `Play NFSU2 Recomp.bat`                  | syncs the save, plays in a window (`NFSU2_ARGS=--fullscreen` for full screen), pushes the save |
| `Stream NFSU2 to TV.bat`                 | the same, on the TV through MyScreen (Sunshine + Moonlight)                                    |
| `Stream NFSU2 to TV (blank this PC).bat` | the same, with this PC's screens blacked out while the game is on the TV                       |

- **No disc check.** The game's start-up check (`sub_005C0D30`) showed a modal "Please insert Disc 2" and stopped
  before the first frame when the disc was not in a drive. The host sets the game's own switch at `0x79DC60`, which
  every use of it reads as "disc present". `NFSU2_DISC_CHECK=1` keeps the check.
- **Saves.** `--save-dir DIR` (or `NFSU2_SAVE_DIR`) answers the game's `SHGetFolderPathA` for Local and Roaming
  AppData with `DIR`, so the profiles live in `DIR\NFS Underground 2\` instead of `%LOCALAPPDATA%`. The launchers
  use `build\save\save_0` and sync it with the saves repository's store (app `nfsu2`) before and after the game.
- **Stream to TV.** `--tv` (or `LARECOMP_STREAM=1`) asks MyScreen's local API (`third_party/myscreen/myscreen.h`)
  to stream the main display, and waits up to 50 s for the TV before the game starts. The window is then borderless
  over the main display (MyScreen's Stream layout makes the virtual display the main one), the game keeps running and
  keeps the controller while another app has the focus, and the pointer is hidden over it. Quitting ends a stream the
  game started; one already on is left on. `LARECOMP_STREAM_BLANK=1` blanks the PC's screens,
  `LARECOMP_HIDE_CURSOR=0` keeps the pointer, `LARECOMP_BACKGROUND_PAD=0` gives controllers back to the focused app.
  The game's picture is drawn at its own resolution and stretched to the display: choose a 16:9 one for a TV
  (Options > Display > Resolution, see "Resolutions and the game's options" below). Code: `src/runtime/stream.c`
  (ported from nxrecomp's `runtime/stream.c`, without its HDR check: the game renders SDR through Direct3D 9).

### Windows: resolutions and the game's options

- **Resolutions up to 4K.** Options > Display > Resolution offers the game's six sizes (640x480 ... 1600x1200),
  16:9 and 16:10 sizes up to 3840x2160, and each display's own size, in size order (`src/runtime/resolutions.c`,
  after the resolution part of ThirteenAG's NFSUnderground2 FusionFix; the game's functions at 0x5BF610, 0x49B600,
  0x49B690 and 0x5BE690 are overridden, `config/overrides-default.txt`). The picture is drawn at that size and
  stretched to the window; a window larger than the screen is shrunk to fit. `NFSU2_WIDE_RES=0`: the game's six.
  Windowed, every size is offered whatever the display lists (`NFSU2_ALL_MODES=0`: the display's own list).
- **Options are saved for the player.** The game keeps them in HKLM, which a standard user can only read; they go to
  `HKCU\Software\EA Games\Need for Speed Underground 2`, copied once from HKLM (`NFSU2_SETTINGS_HKLM=1`: HKLM). The
  resolution is saved as its size (`0x80000000 | w << 16 | h`), not as an index.
- **Changing a video option** (resolution, Level Of Detail) resets the Direct3D device; our windowed rewrite of
  `Reset` is put back each frame, because Direct3D replaces it in the device's table (`NFSU2_RESET_REHOOK=0` brings
  the old crash back).
- **Sound unmuted.** At start the game unmutes its own session in Windows' volume mixer on every output, where a mute
  is kept per program and device across runs (`NFSU2_KEEP_MUTE=1` leaves it).
- Tests: `NFSU2_TEST_RESET=<frame>[:<index>]` acts as if a video option was changed at that frame (the index is the
  position in the "resolutions: N offered" log line).

### Windows: anti-aliasing and upscaling

- **FXAA instead of the game's anti-aliasing.** The game's FSAA levels are the driver's multisampling qualities (level
  2 is about 8 samples here); at 4K it halved the frame rate. When anti-aliasing is on, nothing is multisampled and
  one FXAA pass smooths the frame (`src/runtime/post_fx.cpp`): 44 fps at 3840x2160 instead of 24.
  `NFSU2_AA=msaa`: the game's own (`NFSU2_MSAA=<n>` then picks the samples).
- **FSR 1 upscaling.** When the window is larger than the game's resolution (on the TV: the stream's window fills the
  display), the frame is scaled up by FSR 1 (EASU, RCAS) instead of Present's bilinear stretch. For 60 fps on a 4K TV
  choose 1920x1080 in the game's options; 2560x1440 is sharper at about 53 fps. `NFSU2_UPSCALE=0`: as before;
  `NFSU2_SHARPNESS=<stops>` (0.25); `NFSU2_WINDOW_FILL=1`: a local window fills the screen, upscaled.
- Measurements and the other switches: `docs/PERFORMANCE_2026_12_22_4K.md`.

### Windows: controllers, our menu and the start screen

- **Controllers through SDL3.** `SDL3.dll` (3.4.22, 32-bit, downloaded and hash-checked by the build) reads every
  controller (Xbox, PlayStation, Switch Pro, Joy-Con), also those DirectInput reads nothing from, such as a Switch
  Pro Controller over USB. The host hands their merged state to the game as one DirectInput joystick in an Xbox
  layout (`src/runtime/sdl_pad.c`); controllers SDL3 doesn't read stay plain DirectInput. The triggers are on both
  Z and Z Rotation (the game's default Throttle / Brake binding). **Back / Start** (- / + on a Switch controller)
  are the game's Select and Start, handed to it as its own keyboard actions: Start chooses in its menus and Back
  goes back; in a race either one pauses. What each other button does is the game's Options > Controls > Joypad.
- **The help bar's buttons with the controller.** The PC front end's Back / Continue / Quit Game bar answers only the
  mouse. On the carousel menus (main menu, Quick Race, Options: `UI_Main`, `UI_QRModeSelect`, `UI_OptionsMain`) D-pad
  down moves onto the bar: the game's cursor goes to a button, the D-pad moves between them, A presses it (a click),
  B or up from the top row goes back (`src/runtime/fe_pad_nav.c`; `NFSU2_FE_NAV=0`: off;
  `NFSU2_FE_NAV_SCREENS=<pkg.fng,...>`: other screens). The game compares the mouse with x widened by the widescreen
  fix (centre 426.7 at 16:9, not 320), so the cursor is placed from the game's own constants.
- **Our menu** (`src/ui/menu.cpp`, Dear ImGui on the game's own Direct3D 9 device, the look of nxrecomp's): the
  Xbox / PS / Home button, Back + Start together, or F1 opens it; B / Esc closes it. The game waits underneath (its
  frame frozen, its sound muted). Tabs: Controls, Video, Advanced, Quit. The settings are in `build\settings.ini`;
  an environment variable below overrides one for a run (the menu shows that row greyed, naming the variable).
- **Start screen** before the game: PLAY / SETTINGS / QUIT, on the main display. The first PLAY explains how to
  open the menu. When streaming it shows at once, with "Connecting to the TV..." meanwhile, instead of a blank wait
  of up to 50 s; when the TV connects (MyScreen makes its virtual display the main one, another size) it follows
  the display and resets its Direct3D device. PLAY before the TV has connected waits for it; B or Esc plays on this
  screen at once (the game moves to the TV when it connects). Without the start screen (`--play`) the game waits
  for the TV before it opens, as before.
- **Frame rate** in the top right corner, with the HDR state: always a green "HDR Off" (the game draws SDR).
- **Xbox button only for the game**: while the game runs, Windows' Game Bar doesn't take the Xbox / PS / Home button
  (its setting is put back when the game ends, or at the next start after a crash; `src/runtime/guide_block.c`).
- **In the background** the game keeps running, with its sound and the controller, when another window has the
  focus; keyboard and mouse go to the focused window. No mouse pointer over the game's picture.

| Setting (menu)                        | `settings.ini`                   | Default | For one run                         |
| ------------------------------------- | -------------------------------- | ------- | ----------------------------------- |
| Video > Show FPS                      | `show_fps`                       | on      | `NFSU2_SHOW_FPS=0/1`                |
| Controls > Face buttons               | `face_buttons_by_label`          | label   | `NFSU2_PAD_POSITIONAL=1`            |
| Controls > Stick dead zone            | `stick_deadzone`                 | 15 %    | `NFSU2_PAD_DEADZONE=0..50`          |
| Advanced > Keep running in background | `keep_running_in_background`     | on      | `NFSU2_BACKGROUND=0/1`              |
| Advanced > Hide the mouse pointer     | `hide_pointer`                   | on      | `LARECOMP_HIDE_CURSOR=0/1`          |
| Advanced > Xbox button only for game  | `guide_button_only_for_the_game` | on      | `LARECOMP_GUIDE_BLOCK=0/1`          |
| Advanced > Start screen               | `start_screen`                   | on      | `NFSU2_START_SCREEN=0/1`, `--play`  |

Off switches for diagnosis: `NFSU2_SDL_PAD=0` (DirectInput only), `NFSU2_OVERLAY=0` (no frame rate or menu),
`NFSU2_PRESENT_HOOK=0` (Present not hooked at all), `NFSU2_AUDIO_FOCUS=0` (sound buffers left without
DSBCAPS_GLOBALFOCUS). Tests: `NFSU2_MENU_OPEN=<frames>` / `NFSU2_MENU_CLOSE=<frames>` / `NFSU2_MENU_SHOT=<file.bmp>`,
`NFSU2_START_SHOT=<file.bmp>` (frame 30), `NFSU2_START_RESIZE=<frame>` (the start screen acts as if the display
became half its size then), `NFSU2_SHOT_AT=<ms,...>` with `NFSU2_SHOT_PREFIX`, `NFSU2_PAD_KEYS=start@ms,back@ms`,
`NFSU2_PAD_INJECT=<button>@<ms>`, `NFSU2_MENU_PAD=<button>@<ms>,...` (our menu's and start screen's controller
buttons: a b x y lb rb back start up down left right guide, each held 150 ms, logged with ImGui's navigation state),
`NFSU2_MENU_SHOT_EVERY=<frames>` with `NFSU2_MENU_SHOT` (a screenshot of our menu every N frames), `NFSU2_TAP=<appdata>@<ms>[+<holdms>],...` (up to 64; `01@100000+85000` holds Throttle), `NFSU2_TEST_START_BEHIND=1` (the game's
window opens behind, as when another app takes the focus while it loads).

**Speed** (details and measurements: [docs/PERFORMANCE_2026_12_21.md](docs/PERFORMANCE_2026_12_21.md)). Each speed-up
has an off switch for A/B runs:

| Switch                   | Default | What it does                                                                                     |
| ------------------------ | ------- | ------------------------------------------------------------------------------------------------ |
| `NFSU2_CALL_PATCH=0`     | on      | the sound mixer's calls into lifted code are patched to stubs instead of faulting each time      |
| `NFSU2_MIXER_NATIVE=0`   | on      | the mixer's helpers (0x71F000-0x722000) run as the original code for native callers              |
| `NFSU2_D3D_DIRECT_OBJ=0` | on      | state blocks' Capture/Apply and buffers' Lock/Unlock are called directly (race 72.6 to 75.5 fps) |
| `NFSU2_D3D_DIRECT=0`     | on      | hot device methods, AddRef and Release are called directly, without the bridge                   |
| `NFSU2_D3D_FILTER=0`     | on      | a state call that sets the value already set is not sent again                                   |
| `NFSU2_KEEP=0`           | on      | the machine stays held across short Direct3D and clock calls when no other thread waits          |
| `NFSU2_KEEP_SLICE_US=n`  | 0       | keep it held for up to n µs even when another thread waits (measured slower)                     |
| `NFSU2_KEEP_MIXER=1`     | off     | keep it held across the whole generated mixer (measured slower)                                  |
| `NATIVE32_SPIN=n`        | 64      | pauses a thread spins for the machine before it sleeps (4000: no gain)                           |
| `NFSU2_DPI_AWARE=0`/`1`  | stream  | windows in real pixels; on when streaming (streamed race 43.5 to 52.2 fps), off otherwise        |
| `NFSU2_TURBO=0`          | on      | `Play NFSU2 Recomp.bat` switches the handheld to Turbo while the game runs (race +9 %)           |

Build options: `NFS_GEN_OPT` (`/O2`), `NFS_EXTRA_DEFS` (the release build uses
`RECOMP_X87_WINDOW;RECOMP_LOCAL_REGS;RECOMP_MEM_QUAL=`), `NFS_NATIVE_RANGE_AID` (off: `NFSU2_NATIVE_RANGE` then does
nothing), `NFS_HOT_PGO` (`OFF`/`INSTRUMENT`/`OPTIMIZE`: PGO of `recomp_hot.c`, scripts/pgo_train.ps1),
`NFS_NARROW_GATE` (off: narrowed calls switchable with `NFSU2_NARROW=lo-hi` and `NFSU2_NARROW_RET=0`, to bisect a
wrong `call_effects.json` entry). The CRT's `_ftol`/`_ftol2` are native overrides (config/overrides.txt). Measuring:
`NFSU2_PERF=1` logs every 5 s (`NFSU2_PERF_SEC`) the frame times (median, p95, p99), the native calls by thread, the
render thread's waits, the machine lock, threads' CPU and memory; `NFSU2_PERF=2` only the frame times (the full aid
costs a few per cent itself). `D3D_TRACE=1` adds the Direct3D usage report. `NFSU2_PROFILE=1` samples the game thread
(`NFSU2_PROFILE_FROM=<ms>` starts later; `NFSU2_PROFILE_TOP=N` lists N functions; `NFSU2_PROFILE_LINES=1` adds source
lines). The log always names failed DirectSound calls and Windows' default sound output and its changes.

The game opening behind another window crashed it while loading the music (sub_0045A4E0 reading 0xBE): its sound
library hands DirectSound `GetForegroundWindow()` instead of its own window, DirectSound refuses the priority level for
another app's window, and the sound library gives up half-built. `src/runtime/audio_focus.c` gives DirectSound the
game's own window instead (always on).

---

## Android Port

The `android/` directory contains the complete Gradle project for the Android APK:

1. **Building the APK**:
   ```bash
   cd android
   ./gradlew assembleDebug
   ```
2. **Device Deployment**:
   - Install the generated APK on your Android device.
   - Copy your PC game files (`Need for Speed Underground 2`) to the device's internal storage inside a folder named `/sdcard/nfsu2/`.
   - Open **NFSU2 Android Evolved**, grant file access, choose your preferred language, resolution, and FPS cap, and launch the game!

See additional documentation:
- [Android Port Status & Build Notes](docs/ANDROID_PORT.md)
- [DXVK Native Android Port](ports/dxvk_android/README.md)
- [Gameplay & Controls Validation](docs/ANDROID_GAMEPLAY_CONTROLS_TEST.md)
- [Menu & Save Profile Testing](docs/ANDROID_MENU_PROFILE_TEST.md)

---

## Installing mods

1. **Open the launcher once.** It creates the `nfsu2/mods` folder in internal storage, with a `LEEME.txt` (read me).
2. **Extract the mod** (`.zip`, `.rar` or `.7z`). The game does not read compressed files.
3. **Copy the mod's folder into `nfsu2/mods`.** Inside, it needs the same folders as the game, for example `nfsu2/mods/MyMod/CARS/...` or `nfsu2/mods/MyMod/GLOBAL/...`.
4. **Open the launcher.** The main screen lists the mods that will load. Start the game.

- **To remove a mod**, delete its folder. To play without any, turn them off in the launcher options. The original game files are not changed.
- **If the mod has an installer or is installed with a PC tool**, install it first on a copy of the game on your PC. Then copy the files it changed into `nfsu2/mods/MyMod`, in the same folders.
- **If two mods have the same file**, only one is used: the last in alphabetical order. Start the names with `01_`, `02_`... to choose. Their changes are not merged.
- **Data mods work**: cars, textures, vinyls, tracks, languages. Mods that need an `.asi`, a `.dll` or a modified `SPEED2.EXE`, such as Unlimiter or ASI Loader plugins, **do not work**.
- **If the game crashes with a mod**, turn mods off and try again before reporting it.

## Cómo instalar mods

1. **Abre el launcher una vez.** Crea la carpeta `nfsu2/mods` en la memoria interna, con un `LEEME.txt`.
2. **Descomprime el mod** (`.zip`, `.rar` o `.7z`). El juego no lee archivos comprimidos.
3. **Copia la carpeta del mod dentro de `nfsu2/mods`.** Dentro debe tener las mismas carpetas que el juego, por ejemplo `nfsu2/mods/MiMod/CARS/...` o `nfsu2/mods/MiMod/GLOBAL/...`.
4. **Abre el launcher.** La pantalla principal muestra los mods que se van a cargar. Pulsa jugar.

- **Para quitar un mod**, borra su carpeta. Para jugar sin ninguno, desactívalos en **Opciones → Mods**. Los archivos originales del juego no se modifican.
- **Si el mod trae un instalador o se instala con un programa de PC**, instálalo primero en una copia del juego en tu PC. Después copia los archivos que haya cambiado a `nfsu2/mods/MiMod`, en sus mismas carpetas.
- **Si dos mods traen el mismo archivo**, solo se usa uno: el último por orden alfabético. Pon `01_`, `02_`... delante del nombre para elegir. Los cambios de los dos no se mezclan.
- **Funcionan los mods de datos**: coches, texturas, vinilos, pistas, idiomas. **No funcionan** los que necesitan `.asi`, `.dll` o un `SPEED2.EXE` modificado, como Unlimiter o los plugins de ASI Loader.
- **Si el juego se cierra con un mod**, desactiva los mods y prueba otra vez antes de reportarlo.

## Patches Applied to pcrecomp

The project uses tailored patches over upstream pcrecomp located in `patches/pcrecomp/`:

| Patch | Name / Functionality |
|:---:|---|
| **0001** | `pe_analyze`: code range restricted to adjacent executable sections holding the entry point |
| **0002** | `lift32`: Complete MMX, SSE and SSE2 support via `simd32.py`; +40 SIMD difftest cases |
| **0003** | `RECOMP_STRICT_ICALL`: host dispatch hooks for unresolved indirect calls |
| **0004** | Lazy-flag `lahf` support and x87 environment save/restore |
| **0005** | Backward-branch yields for guest thread progress and cooperative multitasking |
| **0006** | Post-call instrumentation hooks and API tracing |
| **0007** | Pre-call hooks for native argument inspection and memory rewriting |
| **0008** | x87 TOP reporting, fair FIFO machine lock, and hashed symbol lookups |
| **0009** | Explicit sign handling for signed conditions (fixed race-loading crash and car rendering) |
| **0010** | `RECOMP_NATIVE_RANGE`: selective hybrid bisection execution against original code |
| **0011** | Thread-local xmm/mxcsr and guest CPU flag preservation per guest thread |

---

## Contributors

| Contributor | Contribution |
|---|---|
| [codepdbh](https://github.com/codepdbh) | Static recompilation, Windows host, Android port and launcher |
| [Manuel Peña (manuelpllull)](https://github.com/manuelpllull) | R36S handheld port ([nfsu2-recompiled-r36s](https://github.com/manuelpllull/nfsu2-recompiled-r36s)) and widescreen hook work |

Contributions are welcome through pull requests.

---

## Legal & Disclaimer

- Need for Speed, Underground, EA, and all associated game materials, logos, and trademarks are the property of **Electronic Arts Inc.**
- This project is a reverse engineering and static recompilation research initiative created for educational and archival purposes.
- All code authored in this repository (lifter tooling, Android bridge, WSI wrappers, launcher and scripts) is released under the **MIT License**.
- **No proprietary game binaries, copyrighted music, videos, or 3D models are distributed in this repository.**
