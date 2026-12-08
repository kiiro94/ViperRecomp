# ViperRecomp

A static recompilation of **Viper Racing** (MGI / Sierra, 1998) for Linux. The game's 32-bit x86 code is translated to C ahead
of time and compiled natively. The Windows and DirectX APIs it uses (Win32, DirectDraw, Direct3D, DirectSound, DirectInput)
are reimplemented on top of SDL3, with a software Direct3D rasterizer.

**The original game files are not included.** You need your own copy of Viper Racing.

## Requirements

- Linux x86-64
- gcc, make
- SDL3 development headers (Fedora: `sudo dnf install SDL3-devel`; Debian/Ubuntu: `sudo apt install libsdl3-dev`)
- glslang, to compile the GPU renderer's shaders (Fedora: `sudo dnf install glslang`; Debian/Ubuntu: `sudo apt install glslang-tools`)
- Python 3 with `venv` (used for the build tools only, not at runtime)

## Build

1. Clone the repository and put your copy of the game next to the code, in a folder named exactly `Viper Racing`:

   ```
   git clone https://github.com/kiiro94/ViperRecomp.git
   cd ViperRecomp
   cp -r "/path/to/your/Viper Racing" .        # or: ln -s "/path/to/your/Viper Racing" "Viper Racing"
   ```

   The executable that is recompiled is `Viper Racing/Data/race.bin`.

2. Create the Python environment for the tools:

   ```
   python3 -m venv .venv
   .venv/bin/pip install capstone pefile
   ```

3. Disassemble the game (about 6 seconds; writes `analysis/race.db`):

   ```
   .venv/bin/python -I tools/disasm.py "Viper Racing/Data/race.bin" analysis/race.db
   ```

4. Translate it to C (writes `build/gen_*.c`):

   ```
   make gen
   ```

5. Compile (about 10 seconds on 16 cores):

   ```
   make -j$(nproc) OPT=-O1
   ```

   `OPT` sets the optimisation level of the generated game code (the runtime is always built with `-O2`). The Makefile does
   not track flag changes: after changing `OPT`, run `rm -f build/*.o` first.

## Windows build

The Windows version is cross-compiled from Linux with MinGW-w64. After steps 1-4 above:

```
sudo dnf install mingw64-gcc mingw64-SDL3        # Fedora; other distros: a MinGW-w64 gcc and an SDL3 MinGW build
make -j$(nproc) OPT=-O1 windows
```

This produces `dist/ViperRecomp-win64/` (`viper.exe`, `SDL3.dll`, `README.txt`) and `dist/ViperRecomp-win64.zip`.
The exe needs only `SDL3.dll` and standard Windows DLLs (the MinGW runtime is linked statically). If SDL3 for MinGW is
installed somewhere else, pass `WSYS=/path/to/mingw/sysroot`.

To use it on Windows: unzip, copy your `Viper Racing` game folder next to `viper.exe`, double-click `viper.exe`. The full
player instructions are in [README-Windows.txt](README-Windows.txt), which ships in the zip as `README.txt`.

Building natively on Windows (MSYS2 MinGW64 with gcc, make, python and SDL3) should work with the same commands, but has not
been tested; the tested route is the cross-compile.

## Run

```
build/viper "Viper Racing"
```

The game opens in a resizable window at 2x size, with sound.

- Menus use the mouse. Default driving keys are the arrow keys; Space resets the car.
- Gamepads: plug one in before starting, then use Options > Controls > joystick preset. Tick *Force Feedback* for rumble.
- Anti-aliasing (MSAA): Options > Graphics > *Anti-aliasing*, OFF / 2X / 4X / 8X. This control is added by the
  recompilation; it is saved in `Viper Racing/Config/recomp.cfg`, which the original game does not read.
- Renderer: Options > Graphics > *Renderer*, GPU (default) or CPU. GPU draws the 3D scenes with Vulkan through SDL3;
  anti-aliasing is not implemented on it yet (the setting only applies to CPU). Without a working Vulkan driver the
  game falls back to CPU and the menu shows CPU. Also saved in `recomp.cfg`.
- Settings, saves and replays are written into `Viper Racing/Config`, as in the original game.

### Options (environment variables)

| Variable | Effect |
|---|---|
| `VIPER_SCALE=k` | initial window scale (default 2) |
| `VIPER_NOSOUND=1` | no audio |
| `VIPER_FILTER=0` / `1` | force point sampling / bilinear filtering (default: what the game asks for) |
| `VIPER_MSAA=1` / `2` / `4` / `8` | anti-aliasing for this run, overriding the saved setting (not saved) |
| `VIPER_RENDERER=cpu` / `gpu` | renderer for this run, overriding the saved setting (not saved) |
| `VIPER_THREADS=n` | rasterizer worker threads (default: cores - 1) |
| `VIPER_PROF=1` | print the frame rate every 100 frames |
| `VIPER_FFLOG=1` | print force-feedback forces and rumble levels |

Options for automated runs (scripted input, screenshots, a virtual gamepad, headless mode) are described in `NOTES.md`.

## Debugging

- `make dbg` builds `build/viper_dbg`, which dumps the last executed guest instructions when it hits a fatal error.
- `build/viper "Viper Racing" -t` traces every Windows API and COM call.
- The game's own logs are `Viper Racing/log.log` and `Viper Racing/except.log`.

## Testing

- Differential test of the translated code against the original instructions, run in the Unicorn emulator
  (needs `.venv/bin/pip install unicorn`; see `tests/difftest.py`).
- `VIPER_RENDERER=gpu VIPER_GPU_COMPARE=1` draws every batch with both renderers and prints how many pixels differ.
  `VIPER_GPU_DUMP=worst:<dir>` saves `cpu.ppm`, `gpu.ppm` and `diff.ppm` of the worst batch so far
  (`<n>:<dir>` for batch n); add `VIPER_GPU_PROBE=auto` to list the triangles covering the most-different pixel.
  To test without a GPU, use Mesa's software Vulkan driver:
  `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`.
- `tools/wine_compare.sh` runs the original game under Wine inside an invisible gamescope display and compares screenshots
  with the recompiled build. Needs Wine, gamescope, ImageMagick and libXtst.

## Layout

| Path | Contents |
|---|---|
| `tools/disasm.py` | disassembler: functions, jump tables, cross-references, into a SQLite database |
| `tools/lift.py` | x86 to C translator |
| `runtime/` | guest memory, PE loader, threads, Win32 / DirectX replacements, rasterizer, audio, input, SDL front end |
| `runtime/plat.c` | the only Linux/Windows-specific code: guest memory reservation, fibers/ucontext, paths, timing |
| `tests/` | differential tests |
| `NOTES.md` | detailed design notes and findings, in the order they were made |
