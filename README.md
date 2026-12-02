# RunnerRecompiled (Linux x86-64)

An unofficial, fan-made static recompilation of the **Windows PC (GOG)** version of *Mirror's Edge* (2009) running natively on **Linux x86-64**. No Wine, Proton, or CPU emulator runs at play time: the game's x86 machine code is statically lifted to C and compiled into a native Linux ELF binary (`me_pc`), with Direct3D 9 translated to Vulkan via DXVK Native and windowing/input/audio handled by SDL2 and PipeWire.

**No game files or copyrighted assets are included.** You must supply your own installed GOG copy of *Mirror's Edge* along with the required Visual C++ 2005 and PhysX 2.8 runtime DLLs.

## What Works on Linux

- **Native x86-64 Execution:** Full campaign, Time Trials, Speedruns, and offline Leaderboards running natively with PhysX 2.8 physics, OpenAL/waveOut audio, and Bink video playback.
- **Display & Widescreen:** Automatic borderless/fullscreen startup, `Alt+Enter` fullscreen/windowed toggle with proportional cursor scaling, centered splash screen, and widescreen FOV scaling without black bars.
- **In-Game Enhancement Overlay (`F1`):** Press `F1` at any time to open the live overlay with mouse-look and click lockout while adjusting:
  - **Horizontal FOV Slider (`1°–160°`, default `90°`):** Live widescreen FOV adjustment.
  - **FPS Indep (120FPS+ Slide Fix):** Decouples simulation/physics ticks (`62 Hz`) from unlocked rendering framerates to prevent high-FPS physics issues (such as restricted sideways movement when sliding down roofs), with camera interpolation (`OFF` by default).
  - **FPS Counter:** Toggles Unreal Engine 3's `stat unit` frame-time and FPS telemetry overlay.
  - **Instant Mouse (Exp):** Experimental raw mouse rotation late-latching while `FPS Indep` is active.
- **Controller & DualSense Support:** Hot-plug reconnection for gamepads, radial right-stick deadzone and balanced X/Y look sensitivity (`X=1.03, Y=2.2`), Switch Pro/Pro 2 controller rumble fallback, and DualSense USB 4-channel voice-coil haptics (`c2`/`c3`) paired with zero-latency leading-edge HID transient impulses.
- **Clean User Paths:** Saves and configuration files are stored cleanly in `~/.local/share/RunnerRecompiled/EA Games/Mirror's Edge/`.

## Controls & Hotkeys

| Input / Hotkey | Action |
|---|---|
| `F1` | Toggle in-game enhancement overlay (FOV slider `1°–160°`, `FPS Indep`, `FPS Counter`, `Instant Mouse`) |
| `Alt + Enter` | Toggle fullscreen / windowed mode |
| `-nostartupmovies` | Launch flag to skip intro Bink videos |

## Building on Linux x86-64

### Prerequisites

- **Compiler & LLVM:** `clang`, `lld`, `llvm-devel` (`libLLVM*.so`), and `python3`.
- **Libraries:** `SDL2` (`libSDL2-2.0.so.0`) and `DXVK Native` (`libdxvk_d3d9.so` built with `DXVK_WSI_DRIVER=SDL2`).
- **Required Files:** Your own installed GOG copy of *Mirror's Edge*, `msvcr80.dll` + `msvcp80.dll` (VC++ 2005 SP1 x86), and `PhysXCore.dll` + `PhysXCooking.dll` (PhysX 2.8.x).

### Initial Build

```bash
python3 pc/tools/build_linux.py \
  --game "/path/to/Mirror's Edge" \
  --crt "/path/to/vc2005_crt" \
  --physx "/path/to/physx" \
  --llvm "/usr/lib64" \
  --workspace linuxbuild
```

The resulting native executable is placed at `linuxbuild/work/pc-recomp/bin-linux/me_pc`.

### Fast Incremental Rebuilds

After modifying C files under `pc/runtime/`, delete the changed `.o` file and relink in ~1 second:

```bash
cd linuxbuild
rm -f work/pc-recomp/obj-linux/runtime/<file>.o
python3 -I ../pc/tools/build_pc_runtime.py --toolchain /usr/lib64 --work work/pc-recomp --linux
```

### Packaging Portable `.AppImage` & GUI `.run` Installer

Run `linuxbuild/build-release.sh` to bundle the Linux runtime into both a self-extracting GUI installer (`RunnerRecompiled-Linux-x86_64-Installer.run` with `zenity`/`kdialog` folder selection) and a portable AppImage (`RunnerRecompiled-Linux-x86_64.AppImage`):

```bash
./linuxbuild/build-release.sh "/path/to/Mirror's Edge"
```

## DualSense USB Voice-Coil Haptics

Connect your DualSense controller via USB and select its **Pro Audio** profile in your desktop sound settings (`PipeWire`). The runtime automatically routes close-range movement and impact foley to the controller's left/right voice coils (`c2`/`c3`) while sending zero-latency leading-edge HID impulses on footstep transients.

## Repository Layout

- `pc/tools/` — x86-to-C static lifter (`x86cfg.py`, `lift.py`) and Linux/PC build scripts (`build_linux.py`, `build_pc_runtime.py`).
- `pc/runtime/` — Native Win32/D3D9/OpenAL/DirectInput shims, SDL2 + PipeWire Linux host (`rt_host_linux.c`), UE3 enhancements (`rt_ue3.c`), and framerate independence / F1 overlay (`rt_framerate.c`, `rt_d3d9.c`).
- `pc/dxvk/` — DXVK Native patches and licenses.
- `linuxbuild/build-release.sh` — Packaging script for generating the GUI `.run` installer and `.AppImage`.

## Known Issues
- Music can sometimes get doubled, causing a slight chorus effect (for example at the end of the game when Still Alive plays). Not sure how consistently it can be reproduced.
- When `FPS Indep (120FPS+ Slide Fix)` is enabled, Faith's first-person body animations (`Mesh1p`) still step at the 62 Hz simulation rate and may appear stuttery/flickery when looking down while running.

## Known Issues
- Music can sometimes get doubled, causing a slight chorus effect (for example at the end of the game when Still Alive plays). Not sure how consistently it can be reproduced.

## Credits & Legal

- Upstream Android recompilation project by `singlemate`; widescreen, high-DPI font, and framerate independence logic based on `MirrorsEdgeTweaks` and `MirrorsEdgeFramerateIndependence` by `softsoundd`.
- Uses DXVK (zlib license) and SDL2 (zlib license). Original runtime code is MIT-licensed (see `LICENSE`).
- *Mirror's Edge* is a trademark of Electronic Arts. This independent fan project is not affiliated with or endorsed by EA or DICE.
