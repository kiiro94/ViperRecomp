# ViperRecomp

![Viper Racing running at 3440x1440 on the Vulkan renderer](screenshot.png)

A static recompilation of **Viper Racing** (MGI / Sierra, 1998) for Linux and Windows. The game's 32-bit x86 code is
translated to C ahead of time and compiled natively, as a 64-bit program. The Windows and DirectX APIs it uses (Win32,
DirectDraw, Direct3D, DirectSound, DirectInput) are reimplemented on top of SDL3, with a Vulkan renderer for the 3D
scenes and a software renderer as fallback.

**The original game files are not included.** You need your own copy of Viper Racing. Three versions are supported:

| Version | `Data/race.bin` | Options shows |
|---|---|---|
| 1.0 | the original 1998 release, dated 21 October 1998 | v1.0 |
| 1.1 | Sierra's official patch (`viper11.exe`, February 1999) applied to 1.0; `race.bin` dated 25 January 1999 | v1.1 |
| 1.1 community | a community-patched 1.1 distributed by Classic Gaming Network | v1.2.5 2016 |

One program runs any of them: at startup it identifies `race.bin` and uses the matching translation. It refuses other
versions with a message.

Differences you may notice:
- 1.1 adds Sierra's fixes: replay controls usable at high resolutions, a mirror sized for the resolution (also
  applied to 1.0 here), the
  `-nointro` flag, force-feedback strength, a garage lock-up and multiplayer fixes.
- 1.1 community adds 16 controller buttons instead of 8, and several joysticks. Its third-party edit that puts the
  spoiler on every car is undone here, so cars look as in 1.0 and 1.1.
- Rear-view mirror: 1.0 and 1.1 drew it only in the first three camera views; here every version draws it in views 0
  to 7, as the community build does. In 1.0 it gets 1.1's size and field of view (1.0's was a fixed 128x32 with a much
  wider view).

Sierra's patcher is a 16-bit Windows installer. On Linux it runs under a 32-bit Wine (Fedora: `wine-core.i686`); the
64-bit-only Wine crashes on it.

The Linux version is built on Linux; the Windows version on Windows (MSYS2) or cross-compiled on Linux.

- Linux: [build](#linux-build), [run](#linux-run)
- Windows: [build](#windows-build), [run](#windows-run)
- Both: [in-game settings](#in-game-settings), [options](#options-environment-variables), [debugging](#debugging),
  [testing](#testing), [layout](#layout)

**What works**
Everything, including multiplayer via TCP/IP.

## Linux: build

### Requirements

- Linux x86-64
- gcc, make
- SDL3 development headers (Fedora: `sudo dnf install SDL3-devel`; Debian/Ubuntu: `sudo apt install libsdl3-dev`)
- glslang, to compile the GPU renderer's shaders (Fedora: `sudo dnf install glslang`; Debian/Ubuntu:
  `sudo apt install glslang-tools`)
- Python 3 with `venv` (used for the build tools only, not at runtime)

### Steps

1. Clone the repository and put your copy of the game next to the code, in a folder named exactly `Viper Racing`
   (either version):

   ```
   git clone https://github.com/kiiro94/ViperRecomp.git
   cd ViperRecomp
   cp -r "/path/to/your/Viper Racing" .        # or: ln -s "/path/to/your/Viper Racing" "Viper Racing"
   ```

   The executable that is recompiled is `Viper Racing/Data/race.bin`. To build in more versions, also put them in
   folders named `viper_racing_1.1` and `viper_racing_1.1_community_1.2.5` (any version works in any of the three
   folders; `GAMES=...` on the `make gen` line below picks other folders).

2. Create the Python environment for the tools:

   ```
   python3 -m venv .venv
   .venv/bin/pip install capstone pefile
   ```

3. Disassemble the game and translate it to C (about 12 seconds per version; writes `analysis/<version>.db`
   and `build/<version>/`: `v10`, `v11`, `v11c`):

   ```
   make gen
   ```

   It translates every game folder it finds; the program then supports the versions translated.

4. Compile (about 45 seconds on 16 cores with all three versions; writes `build/viper`):

   ```
   make -j$(nproc) OPT=-O2
   ```

   `OPT` sets the optimisation level of the generated game code (the runtime is always optimised). The Makefile does
   not track flag changes: after changing `OPT`, run `rm -f build/*.o build/v*/*.o` first. `-O2` is clearly faster
   than `-O1` (about 25% in a race).

## Linux: run

```
build/viper "Viper Racing"
```

The argument is the game folder; without one, the game looks for `Viper Racing` next to the executable, then in the
current folder. The window's size follows Options > Graphics > Screen Resolution (see
[In-game settings](#in-game-settings)); Alt+Enter switches to fullscreen.

- Menus use the mouse. Default driving keys are the arrow keys; Space resets the car.
- Widescreen races (Custom/fullscreen, GPU): the tachometer sits in the bottom-left corner of the wide image.
- Gamepads: plug one in before starting, then use Options > Controls > joystick preset. Tick *Force Feedback* for rumble.
  Throttle and brake can go on the two triggers (bind them in Options > Controls by pressing each trigger) and work
  independently: pressing both gives throttle and brake together, as with real pedals. The game sees the left stick
  as X/Y, the left trigger as Z, the right trigger as Rz and the right stick as Rx/Ry. 1.0 and 1.1 only read X, Y, Z
  and Rz, so the right stick can't be bound there (the 1.1 community build reads it). Bindings made with an earlier
  build on the triggers ("JB Up" for the right trigger) need to be made again.
- Steam Deck / Steam Input: the game sees Steam's virtual controller like any gamepad, with the same axes.
- Settings, saves and replays are written into `Viper Racing/Config`, as in the original game.
- Messages are printed to the terminal.
- The GPU renderer needs a Vulkan driver (Mesa's RADV, ANV or NVK, or NVIDIA's driver); without one the game uses the
  CPU renderer.

## Linux: AppImage

An AppImage is a single file that runs on most Linux distributions without installing anything: it brings its own
SDL3 and needs glibc 2.35 or newer (Ubuntu 22.04+, Debian 12+, Fedora 36+, current Arch, SteamOS 3). After steps 1 to
3 of the [Linux build](#steps), with podman or docker installed:

```
make appimage
```

This compiles the program inside an Ubuntu 22.04 container (built once from `tools/appimage/Containerfile`, with SDL3
from source; the first run downloads the image and SDL3 and takes a few minutes), then packs
`dist/ViperRecomp-x86_64.AppImage` with appimagetool (downloaded once into `build/ai/`). The icon is taken from your
copy of the game.

To play: put the AppImage next to your `Viper Racing` folder and run it (or double-click it), or pass the game folder as
an argument, as with `build/viper`. Make it executable first if needed: `chmod +x ViperRecomp-x86_64.AppImage`.

## Windows: build

The Windows version can be built on Windows itself, with MSYS2 (compiler, make, SDL3) and Python, or cross-compiled on
Linux. Both produce `dist/ViperRecomp-win64/` (`viper.exe`, `SDL3.dll`, `README.txt`) and the same folder zipped as
`dist/ViperRecomp-win64.zip`. The exe needs only `SDL3.dll` and standard Windows DLLs (the MinGW runtime is linked
statically).

### On Windows

1. Install [MSYS2](https://www.msys2.org/) and [Python 3](https://www.python.org/downloads/windows/) (3.10 or newer;
   in the installer, tick "Add python.exe to PATH" or keep the `py` launcher).
2. Open **MSYS2 UCRT64** from the Start menu and install the build tools:

   ```
   pacman -S --needed git make zip mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-glslang
   ```

3. Still in that shell, clone the repository and put your copy of the game in it, in a folder named `Viper Racing`
   (see the version table at the top; the other folder names work the same way):

   ```
   git clone https://github.com/kiiro94/ViperRecomp.git
   cd ViperRecomp
   cp -r "/c/Games/Viper Racing" .        # your game folder; C:\Games\... is /c/Games/... in MSYS2
   ```

4. Create the Python environment for the tools. This one step runs in a normal **Command Prompt or PowerShell**, in
   the same folder (MSYS2's home is `C:\msys64\home\<you>`):

   ```
   py -m venv .venv
   .venv\Scripts\pip install capstone pefile
   ```

5. Back in the MSYS2 UCRT64 shell: translate and compile. `make` picks up `.venv\Scripts\python.exe` and, on Windows,
   builds the Windows version:

   ```
   make gen
   make -j$(nproc) OPT=-O2
   ```

The program is `dist/ViperRecomp-win64/viper.exe`; see [Windows: run](#windows-run). The generated C files have
Windows line endings there; that makes no difference.

### Cross-compiling on Linux

Install the [Linux requirements](#requirements) and do steps 1 to 3 of the [Linux build](#steps) first, then:

```
sudo dnf install mingw64-gcc mingw64-SDL3        # Fedora; other distros: a MinGW-w64 gcc and an SDL3 MinGW build
make -j$(nproc) OPT=-O2 windows
```

If SDL3 for MinGW is installed somewhere else, pass `WSYS=/path/to/mingw/sysroot`.

## Windows: run

1. Copy `dist/ViperRecomp-win64.zip` to the Windows PC and unzip it anywhere.
2. Copy your game folder next to `viper.exe`, named exactly `Viper Racing`:

   ```
   ViperRecomp-win64\
       viper.exe
       SDL3.dll
       README.txt
       Viper Racing\
           Data\
           Config\
           ...
   ```

3. Double-click `viper.exe`. To use a game folder elsewhere, start it from a command prompt with the path:
   `viper.exe "D:\Games\Viper Racing"`.

- Controls, gamepads and saves work as on Linux (see [Linux: run](#linux-run)).
- Started by double-click, messages go to `viper_log.txt` in the folder it was started from; from a command prompt
  they are printed there.
- The GPU renderer needs a Vulkan driver, which current drivers for AMD, NVIDIA and Intel graphics include; without
  one the game uses the CPU renderer.
- Windows SmartScreen may warn because the program is not signed: choose *More info* > *Run anyway*.

The player instructions in [README-Windows.txt](README-Windows.txt) ship in the zip as `README.txt`.

## In-game settings

The recompilation adds these controls to Options > Graphics. They are saved in `Viper Racing/Config/recomp.cfg`, which
the original game does not read (the Screen Resolution choice itself stays in the game's own `options.cfg`).

- *Renderer*: GPU (default) or CPU. GPU draws the 3D scenes with Vulkan through SDL3. Without a working Vulkan driver
  the game falls back to CPU, and the menu shows CPU.
- *Anti-aliasing* (MSAA): OFF / 2X / 4X / 8X, with either renderer. Until you pick a value it follows the renderer in
  use: 4X with GPU, OFF with CPU. On the GPU any setting costs little (if the device lacks a sample count, the nearest
  supported one is used). On the CPU, higher settings need more cores; 8X is meant for CPUs with 8 or more cores.
- *Screen Resolution > Custom* (windowed): a fourth choice next to the game's 640 x 480, 800 x 600 and 1024 x 768, with a box
  for the size: click at the end of the text, delete it with Backspace and type e.g. `2560x1440` (or just the height,
  `1440`, for 4:3). The game then runs at 1024 x 768 and, with the GPU renderer, draws the 3D scenes at your size;
  menus and the HUD stay at the game's resolution, upscaled. Widescreen sizes (16:9, 21:9, up to 32:9) show more of the
  track at the sides ("hor+"), with the HUD and the mirror kept 4:3 in the centre; menus get black bars at the sides.
  Sizes narrower than 4:3 become 4:3. The size applies when you press Enter or stop typing for a second; it starts as your
  screen's size. Screenshots taken with `VIPER_SHOT` are saved at that size. With the CPU renderer Custom is
  plain 1024 x 768.
- *Window size*: the window follows Screen Resolution: 640 x 480 gives a 640x480 window, Custom a window of the custom
  size, at start and as soon as you change the setting (shrunk to fit the screen if needed). The window cannot be
  resized by hand.
- *Top HUD strip*: with Custom or fullscreen (GPU renderer), the race view also fills the strip behind the top HUD
  instead of the game's black bar; the HUD panels stay on top. At 640 x 480, 800 x 600 and 1024 x 768 the bar stays.
- *Frame rate*: 62 (the original: the game's 16 ms timer paces the frames), SYNC (the default: frames follow the
  display's refresh rate, with vsync) or MAX (no limit, no vsync; may tear). The game's simulation runs on real time, so
  driving speeds and lap times are the same at any frame rate, and the camera keeps its original speed. At SYNC
  and MAX the physics runs once per frame (in steps as long as the frame), so cars move smoothly at the display's
  rate; the original ran fixed 16 ms steps, which `VIPER_VARSTEP=0` restores (the cars then move 62.5 times a
  second at any frame rate).
- *FPS counter*: ON (default) / OFF: a small counter at the top right during races shows the frames per second.
- *Brighter Cars* (under Bilinear Filtering): ON (default) / OFF (as in the original). With *Shading* on, the game
  lights the cars by the angle to the sun: a panel facing the sun is full bright, one side-on to it half, one facing
  away black, so most of a car is drawn at half brightness or less. With ON the darkest panels stay at 35 % and
  side-on ones at about 68 %; the side facing the sun is unchanged. Only affects Shading ON.
- *Fullscreen*: OFF (default) / ON, or press Alt+Enter at any time. Borderless: the window covers the whole monitor at
  the desktop's own resolution, so switching is instant. In fullscreen the game always renders at the monitor's
  resolution (e.g. 3440x1440 on an ultrawide, widescreen included) with the GPU renderer; Screen Resolution and the
  Custom size are the windowed settings and only apply in a window.

It also adds a *Game* tab to Options (on the upper row, next to Hacks), saved in the same file:

- *Spoilers in Quick Race*: ON (default) / OFF (as in the original). With ON every car in a Quick Race has the rear
  spoiler; with OFF none has. Career races and testing are unaffected: a car there has the spoiler only as the game
  decides (once the upgrade is bought). Applies to all three versions; the community 1.1's own patch that put the
  spoiler on every car is undone.
- *New AI behaviour*: ON (default) / OFF (as in the original). The original AI lifts off before the finish line at
  the end of each lap, most visibly on fast finishes such as Bemidji: it races to a target lap time set by AI Skill,
  and any lead over its schedule is cut back in the time left in the lap, so a small lead throttles it down hard in
  the last seconds. With ON the lead is shed evenly over a longer stretch and what is left at the line carries into
  the next lap, so the AI drives through the line but still keeps to its difficulty's lap times. It also tames the
  AI's swerve away from a car alongside: in the original it keeps steering away for as long as the other car is
  there, often into the wall or the grass, so pulling alongside an opponent wins the race; with ON it is a small,
  short move that never takes the car near the edge of the road. Every race, career included, in all three
  versions.

## Multiplayer

Multiplayer over TCP/IP works as in the original, on a LAN (or any network where the players can reach each other's
address). The game talks over UDP port 2001: allow it through the firewall on every machine (Windows asks the first
time; on Fedora: `sudo firewall-cmd --add-port=2001/udp`, add `--permanent` to keep it). The game checks versions: 1.0
only plays with 1.0 (from 1.1, a 1.0 game is listed as *Older Version* and joining it fails with *Version Mismatch*),
while 1.1 and the community 1.1 can join each other. Every player also needs the same ViperRecomp version: a game
from another version (or from the original Windows game) is not listed and cannot be found, and the top of the screen
says which version the other player runs. Players can use different Frame rate settings: in multiplayer the game
keeps the original 16 ms physics steps at SYNC and MAX too (one step per frame makes the players' games disagree:
cars jump and slide on the other screens), so cars move 62.5 times a second there, as at 62.

- Host: Multiplayer > LAN > TCP/IP > *Create*, name the server (a password is optional), then choose the track and
  settings. Your address is shown at the top right (1.1 and community 1.1).
- Join: Multiplayer > LAN > TCP/IP. Games on the same network appear under Local Games; otherwise *Find* and type
  the host's address, close the dialog once it says *Request Succeeded*, select the game and *Connect*.
- Then everyone picks a car and clicks *Race*; the host's *Close Entry* stops new players joining.

IPX and modem play (the IPX button, the DIRECT and MODEM tabs) are not available.

## Options (environment variables)

| Variable | Effect |
|---|---|
| `VIPER_SCALE=k` | window size, k times the game's mode, instead of following Screen Resolution |
| `VIPER_NOSOUND=1` | no audio |
| `VIPER_FILTER=0` / `1` | force point sampling / bilinear filtering (default: what the game asks for) |
| `VIPER_RENDERER=cpu` / `gpu` | renderer for this run, overriding the saved setting (not saved) |
| `VIPER_GPU_READBACK=1` | GPU renderer at Custom or fullscreen: copy each frame's 3D back to the game like at 1x (slower; for comparisons) |
| `VIPER_FULLSCREEN=0` / `1` | fullscreen for this run, until Alt+Enter or the menu changes it |
| `VIPER_FPS=62` / `vsync` / `uncapped` | frame rate for this run (not saved) |
| `VIPER_VARSTEP=0` | at SYNC/MAX, keep the original fixed 16 ms physics steps |
| `VIPER_MSAA=1` / `2` / `4` / `8` | anti-aliasing for this run, overriding the saved setting (not saved) |
| `VIPER_RESOLUTION=2560x1440` | Custom size for this run, overriding the saved one (not saved); applies when Custom is selected |
| `VIPER_THREADS=n` | CPU renderer worker threads (default: cores - 1) |
| `VIPER_PROF=1` | print the frame rate every 100 frames |
| `VIPER_FFLOG=1` | print force-feedback forces and rumble levels |
| `VIPER_NET_DEBUG=1` | print every multiplayer network call |
| `VIPER_MP_DEBUG=1` | print the game mode, physics steps and every car's position on each tick |
| `VIPER_NET_BIND=a.b.c.d` | multiplayer: use this local address instead of all of them (two games on one machine: `127.0.0.1` and `127.0.0.2`, then Find `127.0.0.1`) |

On Linux, put them before the command: `VIPER_SCALE=1 build/viper "Viper Racing"`. On Windows, set them in a command
prompt first (`set VIPER_SCALE=1`), then start `viper.exe` from the same prompt.

Options for automated runs (scripted input, screenshots, a virtual gamepad, headless mode) are described in `NOTES.md`.

## Debugging

- `-t` after the game folder traces every Windows API and COM call: `build/viper "Viper Racing" -t`, or
  `viper.exe "Viper Racing" -t` on Windows.
- `make dbg` builds `build/viper_dbg` (Linux only), which dumps the last executed guest instructions when it hits a
  fatal error.
- The game's own logs are `Viper Racing/log.log` and `Viper Racing/except.log`.

## Testing

These run on Linux.

- Differential test of the translated code against the original instructions, run in the Unicorn emulator
  (needs `.venv/bin/pip install unicorn`; see `tests/difftest.py`).
- `VIPER_RENDERER=gpu VIPER_GPU_COMPARE=1` draws every batch with both renderers and prints how many pixels differ.
  Comparison runs at the game's own resolution. `VIPER_GPU_DUMP=worst:<dir>` saves `cpu.ppm`, `gpu.ppm` and `diff.ppm` of the worst batch so far
  (`<n>:<dir>` for batch n); add `VIPER_GPU_PROBE=auto` to list the triangles covering the most-different pixel.
  To test without a GPU, use Mesa's software Vulkan driver:
  `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`.
- `tools/wine_compare.sh` runs the original game under Wine inside an invisible gamescope display and compares screenshots
  with the recompiled build. Needs Wine, gamescope, ImageMagick and libXtst.

## Layout

| Path | Contents |
|---|---|
| `tools/disasm.py` | disassembler: functions, jump tables, cross-references, into a SQLite database |
| `tools/lift.py` | x86 to C translator (`VERSIONS`: what it hooks, per game version) |
| `tools/gen.sh` | `make gen`: disassemble and translate each game folder into `build/<version>/` |
| `tools/version.sh` | ViperRecomp's version (`make print-version`), from `CHANGELOG.md` |
| `tools/appimage.sh`, `tools/appimage/` | `make appimage`: container build environment and AppImage packing |
| `tools/exeicon.py` | extracts the game's icon from `race.bin` as a PNG |
| `runtime/ver.c` | the supported versions and, for each, every game address the runtime uses |
| `runtime/` | guest memory, PE loader, threads, Win32 / DirectX replacements, renderers, audio, input, SDL front end |
| `runtime/gpu.c`, `runtime/shaders/` | Vulkan renderer (SDL3 GPU API) and its shaders |
| `runtime/gfxopts.c` | the settings the recompilation adds to Options > Graphics, and `recomp.cfg` |
| `runtime/net.c` | Multiplayer: the game's Winsock calls on the system's sockets, and the ViperRecomp version check |
| `runtime/carlight.c` | Brighter Cars: the cars' lighting ramp with a floor |
| `runtime/ai.c` | New AI behaviour: the AI's pacing without the lift before the finish line |
| `runtime/gameopts.c` | the Options > Game tab and its settings (spoilers in Quick Race, new AI behaviour) |
| `runtime/camera.c` | frame-rate handling: per-frame physics, camera, input and sound timing at SYNC/MAX |
| `runtime/plat.c` | the only Linux/Windows-specific code: guest memory reservation, fibers/ucontext, paths, timing |
| `tests/` | differential tests |
| `README-Windows.txt` | player instructions shipped in the Windows zip |
| `NOTES.md` | detailed design notes and findings, in the order they were made |
