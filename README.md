![RunnerRecompiled](https://raw.githubusercontent.com/Cityzen825/RunnerRecompiledLinuxPC/refs/heads/main/.github/banner.svg)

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

### 1. Install Build Tools & Libraries

Install Clang, LLD, LLVM development headers, Python 3, SDL2, and DXVK Native (`libdxvk_d3d9.so` built with `DXVK_WSI_DRIVER=SDL2`):

- **Fedora / Bazzite / Nobara:**
  ```bash
  sudo dnf install clang lld llvm-devel python3 SDL2-devel
  ```
- **Ubuntu / Debian / Pop!_OS:**
  ```bash
  sudo apt install clang lld llvm-dev python3 libsdl2-dev
  ```
- **Arch / SteamOS / Manjaro:**
  ```bash
  sudo pacman -S clang lld llvm python sdl2
  ```

### 2. Gather Your Game & Runtime DLL Folders

Prepare three separate folders before running the build script:

1. **Game Folder (`--game`)**: Your installed GOG copy of *Mirror's Edge* (must contain `Binaries/MirrorsEdge.exe` and `TdGame/`).
   - Example (Heroic Games Launcher): `~/Games/Heroic/Mirror's Edge`
   - Example (GOG / Lutris): `~/GOG Games/Mirror's Edge`
2. **Visual C++ 2005 SP1 x86 CRT Folder (`--crt`)**: A folder containing `msvcr80.dll` and `msvcp80.dll` (32-bit x86 versions).
   - Where to get them: Copy them from a Windows x86 `WinSxS` folder (`x86_microsoft.vc80.crt_1fc8b3b9a1e18e3b_8.0.50727.*`), extract them from `vcredist_x86.exe` (VC++ 2005 SP1) using `7z x`, or copy them from a Wine/Proton prefix (`drive_c/windows/winsxs/x86_microsoft.vc80.crt_*/`).
   - Example: `~/recomp-deps/vc2005_crt`
3. **PhysX 2.8.x Folder (`--physx`)**: A folder containing `PhysXCore.dll` and `PhysXCooking.dll` (32-bit x86 versions).
   - Where to get them: Copy them from your installed *Mirror's Edge* `Binaries/` folder (if present) or from an NVIDIA PhysX Legacy System Software install (`C:\Program Files (x86)\NVIDIA Corporation\PhysX\Engine\v2.8.1\`).
   - Example: `~/recomp-deps/physx`

### 3. Run the Initial Build

Point `--llvm` to the directory containing `libLLVM.so` (`/usr/lib64` on Fedora/Bazzite, `/usr/lib/llvm-18/lib` on Ubuntu/Debian, `/usr/lib` on Arch):

```bash
python3 pc/tools/build_linux.py \
  --game "\$HOME/Games/Heroic/Mirror's Edge" \
  --crt "\$HOME/recomp-deps/vc2005_crt" \
  --physx "\$HOME/recomp-deps/physx" \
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

## Credits & Legal

- Upstream Android recompilation project by `singlemate`; widescreen, high-DPI font, and framerate independence logic based on `MirrorsEdgeTweaks` and `MirrorsEdgeFramerateIndependence` by `softsoundd`.
- Uses DXVK (zlib license) and SDL2 (zlib license). Original runtime code is MIT-licensed (see `LICENSE`).
- *Mirror's Edge* is a trademark of Electronic Arts. This independent fan project is not affiliated with or endorsed by EA or DICE.
