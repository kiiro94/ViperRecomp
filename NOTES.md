# Viper Racing static recomp — notes

## Layout of the original
- `Viper Racing.exe` (389 KB): launcher stub. 16 KB code, imports only KERNEL32/USER32/ADVAPI32/WSOCK32/VERSION.
  Looks for `Data/race.bin`; error string "Can not find race.bin!!!" is in Data/ResolutionChanger.exe.
- `Data/race.bin`: **the real game**, a PE32 i386, ImageBase 0x400000.
  .text 0xC630D bytes @0x401000 (~236k insns, 8.7k funcs by `ret` count, clean decode),
  .rdata @0x4C8000, .data @0x4CF000 (0x1F000), .rsrc @0x571000, entry RVA 0xBDE10.
  Heavy x87 (21k insns) = physics, so recomp must keep exact x87 semantics (80-bit / precision control).
- Assets: `*.res/*.trk/*.car` start with magic `0TSR` (reversed "RST0") = resource-table container; `.tex` = "0SER XET" ("TEX RES0").
  `Config/*.sco` scores, `options.cfg` text.

## API surface to shim (from imports + GUIDs in rdata)
- DDRAW: DirectDrawCreate, DirectDrawEnumerateA; IDirectDraw/2, IDirectDrawSurface/2/3
- D3D: **IDirect3D2** (DX5 DrawPrimitive-style, HAL/RGB/Ramp/MMX device GUIDs). No D3D7+.
- DSOUND (DirectSoundCreate), DINPUT (DirectInputCreateA, keyboard+joystick), WINMM (2), WSOCK32 (18, multiplayer), TAPI32 (12, modem), KERNEL32 (105), USER32 (36), GDI32 (5), ole32 (3)
- Game also has its own software blitters (alpha blit, clear_noalpha_16).

## Plan
1. Disassembly DB: recursive descent from entry + vtable/ jump-table discovery; function list, xrefs, import thunks. (`tools/`)
2. Lifter: x86 -> C (flat memory, register vars, lazy flags, x87 as long double). Load .data/.rdata at original addresses (32-bit; map at 0x400000 via mmap or build as -m32).
3. Win32 / DDraw / D3D2 / DSound / DInput shims on SDL3 + Vulkan (D3D2 vertex/texture/state -> Vulkan pipeline).
4. Bring-up: boot to menu, then race; fix lifter bugs by diffing against Wine run.

## Open decisions
- Build as 32-bit (-m32, needs glibc-devel.i686 + 32-bit SDL/Vulkan) vs 64-bit with emulated 32-bit address space (preferred: 64-bit host, guest memory = 4 GB mmap'd window, all guest pointers are u32).

## Progress
- [x] Step 1: `tools/disasm.py` -> `analysis/race.db` (sqlite: insns, funcs, xrefs, thunks, jtables, gaps, meta).
  Run: `.venv/bin/python -I tools/disasm.py "Viper Racing/Data/race.bin" analysis/race.db` (~7 s).
  Result: 8485 funcs, 224k insns, 93.4% of .text covered, 0 `(bad)` insns, 39 IAT thunks, 98 jump tables (895 targets).
  Seeding: entry + call targets + code pointers in data/immediates + gap-driven (skip lea/nop padding,
  skip dword jump tables, trial-decode all local control flow must decode cleanly). Leftover gaps are
  mostly byte lookup tables embedded in .text. Jump tables are bounded by the preceding `cmp reg,N; ja`.
  Indirect calls (~1170, mostly `call [eax+off]` COM vtable calls): NOT resolved statically by design --
  lifter emits a runtime dispatch through guest memory; shim COM objects get vtables whose slots hold
  guest-address stubs that trap into host functions (same mechanism for IAT imports).
- [~] Step 2: lifter. `tools/lift.py` + `runtime/rt.h`, `runtime/rt.c`.
  Generate: `.venv/bin/python -I tools/lift.py "Viper Racing/Data/race.bin" analysis/race.db --all build/` (copy runtime/rt.* into build/),
  build: `gcc -O0 -w -c gen_NNN.c` each, link with rt.c (-DRT_MAIN gives `rt_test <exe> <hexaddr> args...`).
  Model: guest regs are globals (eax..edi), flags are per-function locals (eager, gcc DCEs them), x87 = long double stack
  with precision-control rounding (fprc), guest memory = 4 GB mmap window `G`, call = push retaddr + C call, `ret N` pops.
  Indirect call/jmp -> `dispatch(addr)` (binary search in gen_tab; imports will be host shims at 0xF0000000+4n).
  Status: all 8.5k funcs lift and compile (syntax-checked, -O0 builds+links in 5 s). ~800 gap-seeded junk functions are
  rejected (data decoded as code; should be purged from disasm.py). Still UNIMPL: pushfd/popfd (55), idiv r/m8 (14),
  rcr/rcl (16), shld (5), a few x87 (fxam, fldenv/fnstenv), `fs:` writes.
  Tested by hand: tests/t_fpu.c (fld/fmul/fadd/ret 4 -> OK), cmp/sbb/inc leaf OK. NO differential testing yet
  (no x86 oracle: pip install of unicorn was blocked by the permission classifier -- user must allow it or use Wine/qemu-user).

## Differential testing (tests/difftest.py)
- Oracle = Unicorn running the original code; lifted C is built as `build/libgen.so` (gcc -shared -fPIC, rt.c + gen_*.c) and
  driven via ctypes. Random regs/args/arena/demand-paged memory, compares GPRs, x87 stack, memory. Only runs the lifted side
  when Unicorn completed cleanly. `--trace` (needs `libgen_trace.so`, built with -DRT_TRACE) does a lockstep per-insn register
  diff and prints the first divergence. Only `source in (call,entry)` funcs are tested by default (ptr/gap seeds are partly bogus).
  Parallel: 8 workers with --skip/--limit. NB: `pgrep -f` in a wait-loop matches itself -- poll for output files instead.
- State (2026-12-06): 9559 ok vs 85 mismatching runs over ~2.9k real functions x10 trials. Known benign noise: rdtsc,
  x87 NaN sign, QEMU-vs-libm sin/cos/atan last-bit, fsw exception bits. Unexplained: 0x405710, 0x427db0, 0x401990, 0x436030,
  0x42a7d0, 0x476780, 0x49bc00 (small counts) -- investigate with --trace.
- Bugs this found+fixed: entry label (fn body can start before its entry), overlapping `rep movsd`, non-LIFO `ret`
  (push retaddr; jmp / pop;jmp) -> `RA` global + UNWIND switch, x87 empty-tag tracking (fxam), rcr/rcl/shld/pushfd etc.
- Coverage caveat: random inputs mean deep/state-dependent paths (most game logic behind globals) are barely exercised;
  next real validation is whole-program bring-up vs Wine.

## Step 3: shims / boot (state 2026-12-06)
- Layout: `runtime/{rt.h,rt.c}` (guest mem, dispatch), `shim.{h,c}` (import binding by name, WSOCK32 ordinals, guest heap, `guest_call`),
  `shim_kernel.c` (KERNEL32, registry-less file/path mapping, named objects, WSOCK/TAPI stubs), `shim_user.c` (USER32/GDI32/registry from
  viper.reg, DirectX entry points = stubs), `threads.c` (cooperative guest threads via ucontext; switch only at Sleep/Wait/CS contention),
  `main.c` (boot driver). Build: `make -j16` (build/viper), `make dbg` (build/viper_dbg: ring buffer of last 8192 guest insns dumped on
  fatal errors), `make gen` re-lifts. Run: `build/viper "Viper Racing" [-t]` (-t traces every import call). The game writes its own
  log to `Viper Racing/log.log` -- very useful.
- Shim API: `SHIM(Name, nargs) { ... A(i) ... return eax; }` auto-registers; unknown imports abort with the name.
- Findings: race.bin is launched by the stub exe which pre-creates semaphore "MGI Viper Racing 1998 Canary" (we do it in main.c);
  `C:\\Viper\\` maps to the game dir; thread id passed to CreateThread must equal GetCurrentThreadId() in that thread; DuplicateHandle+
  CloseHandle is used as a flush idiom (needs real dup).
- Lifter bug found by boot: `push [esp+x]` / `call [esp+x]` must evaluate the operand before decrementing esp (fixed).
- Boot now gets through CRT init, loading window, worker thread, main window creation, then exits at "Unable to create DirectDraw Object".
- NEXT: COM shims. Plan: COM object = guest block [vtbl][refcnt][host id]; vtable slots hold dynamic import-stub addresses;
  start with logging stubs for IDirectDraw/2, Surface/2/3, Palette, Clipper, IDirect3D2, Device2, Texture2, Viewport2, Material2, Light,
  IDirectSound(+Buffer), IDirectInput(A)+Device(A) to learn the call sequence, then implement for real (SDL3 window + software rasterizer
  for D3D2 first; Vulkan later). SDL 3.4.22 headers are installed.

## COM layer (2026-12-06)
- `runtime/com.{h,c}`: interface tables (method name + stdcall arg count incl. `this`) for IDirectDraw/2, Surface/2/3, Palette, Clipper,
  IDirect3D2, Device2, Texture2, Viewport2, Material2, Light, IDirectSound(+Buffer), IDirectInputA/2A, DeviceA/2A. A COM object is a guest
  block [vtbl][iface idx][host obj id]; vtable slots are dynamic import stubs (`import_register_dynamic`) -> generic handler that logs
  (`-t`), handles QueryInterface (by IID table; unknown IIDs are logged + E_NOINTERFACE)/AddRef/Release, else dispatches to an override
  registered with `COM(IDirectDraw, Method) { ... A(1).. }` (family names: IDirectDraw covers DD/DD2, IDirectDrawSurface covers 1/2/3, ...).
  Unimplemented methods log and return S_OK -- DANGEROUS if the method has out-params (game then derefs NULL): implement those.
- `shim_dx.c`: DirectDraw (modes, caps, real memory-backed surfaces: primary flip chain, backbuffers, zbuffer attach, Lock/Unlock, Blt/BltFast with
  colorfill/colorkey/stretch, Flip swaps pixel memory and calls `present_hook`), DirectInput (keyboard device, joystick = not installed),
  DirectSound (buffers with memory, silent). `shim_d3d.c`: D3D2 object plumbing, caps (HAL), texture formats; all drawing is a no-op.
- GOTCHA: always honor the caller's `dwSize` for out-structs (game was built with DX3 headers: D3DDEVICEDESC is 204 bytes, we wrote 252 and
  clobbered a return address).
- STATE: the game now runs its main loop: loads *.res (CreateFileMapping fails -> it falls back to "fake memory map" = read whole file),
  skips the intro video (DirectShow CoCreateInstance fails gracefully), pumps DirectInput, BeginScene/EndScene, Lock/Unlock primary.
  Nothing is displayed yet.
- NEXT: (1) SDL3 window + present_hook (blit primary surface 16bpp -> texture) + message pump (WM_* from SDL events into the guest wndproc,
  GetMessage/PeekMessage), keyboard state for DirectInput; (2) D3D2 rasterizer: DrawPrimitive/DrawIndexedPrimitive with D3DTLVERTEX
  (pre-transformed) or D3DVERTEX/LVERTEX (needs transform/lighting), texture handles -> surfaces, render states, Viewport Clear;
  (3) DirectSound mixing via SDL audio; (4) CreateFileMapping/MapViewOfFile for the .res files; (5) differential-test regression suite
  after lifter changes.

## SDL front end (2026-12-08)
- `runtime/sdl.c`: window opens on first Flip; `present_hook` uploads the front buffer (RGB565/XRGB8888/8-bit via palette) to a streaming
  texture, letterboxed + nearest scaling. SDL keyboard -> DirectInput state (`di_keys`, DIK set-1 codes) + WM_KEYDOWN/UP (VK codes);
  mouse -> WM_MOUSEMOVE/LBUTTON* in 640x480 logical coords. Message queue serves PeekMessage/GetMessage; DispatchMessage calls the guest
  wndproc (window procs now looked up by class name). ShowWindow(main) sends WM_ACTIVATEAPP/NCACTIVATE/ACTIVATE/SETFOCUS.
- Automation env vars: `SDL_VIDEO_DRIVER=offscreen` (no window), `VIPER_SHOT=N:file.png`, `VIPER_EXIT_AFTER=N`,
  `VIPER_SCRIPT="frame:click:x,y;frame:key:VK;frame:dik:C8=1;frame:shot:file.png"`, `VIPER_SCALE=k`.
  `VIPER_CMD_FILE=path`: actions while the game runs, one `action:argument` per line, read twice a second and the
  file removed (`echo click:560,260 > path`; `wshot:file.png` saves what the window shows, overlays included).
- Build: `make -j16 OPT=-O1` (11 s from clean; flags are not tracked -> `rm build/*.o` when changing OPT). `make dbg` for the ring-buffer build.
- STATE: main menu and Quick Race screen render correctly and respond to mouse (shots/f300.png, shots/qr2.png). The 3D car preview is empty
  (D3D draws are no-ops). Main menu "Quick Race" button = (560,160) logical.
- NEXT: D3D2 rasterizer (DrawPrimitive/DrawIndexedPrimitive, textures via IDirect3DTexture2 handles, render states, Viewport Clear,
  z-buffer), then DirectSound output, then CreateFileMapping.

## D3D software rasterizer (2026-12-08)
- `runtime/raster.c`: DrawPrimitive/DrawIndexedPrimitive (tri list/strip/fan; points/lines ignored), D3DVERTEX/LVERTEX/TLVERTEX
  (D3DVERTEX lighting NOT implemented: drawn white; the game uses LVERTEX for everything seen so far). World*View*Proj transform,
  near/far clipping, viewport mapping (SetViewport2 + v1 SetViewport), perspective-correct UVs, gouraud/flat, 16-bit z-buffer with
  all compare funcs, colour key (COLORKEYENABLE), alpha test, alpha blend (all D3DBLEND factors), specular add, vertex fog,
  texture blend modes DECAL/MODULATE/DECALALPHA/MODULATEALPHA/COPY, wrap/clamp addressing, cull modes. Point sampling only.
  Viewport Clear uses the background material colour.
- Textures: `Texture2::GetHandle` maps handle -> surface; `Load` copies pixels + colour key. Each surface keeps an ARGB8888 cache
  (`tcache`/`tkey`) rebuilt when `tdirty` (set by Unlock/Blt/BltFast/SetColorKey/Load).
- Deferred + parallel: triangles are queued with a snapshot of render state; `raster_flush()` rasterizes 16-row bands on a thread
  pool (`VIPER_THREADS`, default nproc-1) at EndScene, Clear, SetRenderTarget, Texture Load and every DirectDraw surface
  Lock/Blt/BltFast/Flip/GetDC/SetColorKey. Order is preserved within each band, so the output equals the serial result.
- Bug fixed: z-buffer surfaces were detected with caps 0x400 instead of DDSCAPS_ZBUFFER (0x20000) -> no depth test.
- Perf (16 cores, -O1 game code, -O2 runtime via RTOPT): race at Dundas ~62 fps (looks like the 60 Hz vsync cap), was 20 fps serial.
  `VIPER_PROF=1` prints fps every 100 frames.
- STATE: menus, car preview, starting grid and a full race at Dundas render correctly; throttle via DirectInput works
  (shots/p1600.png). Race start script: `VIPER_SCRIPT="320:click:560,160;400:click:552,440;600:click:552,440"`.
- NEXT: DirectSound output via SDL audio; bilinear filtering (TEXTUREMAG/MIN = LINEAR) as an option; CreateFileMapping;
  D3DVERTEX lighting if anything uses it; joystick/gamepad via SDL; compare against Wine screenshots.

## Sound (2026-12-08)
- The game mixes everything itself and writes the DirectSound PRIMARY buffer (coop level 4 = WRITEPRIMARY, one buffer with
  DSBCAPS_PRIMARYBUFFER, format 22050 Hz / 16-bit / stereo via SetFormat). It locks small chunks at the write cursor each frame.
- `runtime/audio.c` (DirectSound moved out of shim_dx.c): the primary buffer is a ~250 ms ring in guest memory created at SetFormat;
  an SDL3 audio stream callback copies from the ring at the play cursor and advances it, so GetCurrentPosition tracks the real
  device. Write cursor = play + 10 ms. Lock handles wrap-around and FROMWRITECURSOR/ENTIREBUFFER. Play/Stop/GetStatus/GetFormat/
  SetCurrentPosition/GetCaps (reports the ring size). Secondary buffers are memory only (the game does not use them).
- Without an audio device the cursor advances by wall clock. `VIPER_NOSOUND=1` disables audio, `VIPER_WAV=file.raw` dumps the
  exact device stream (s16 stereo 22050). Device opens via PipeWire on this machine.
- Verified: a race capture (shots/race_audio.wav) is continuous, smooth signal (no garbage/noise), little clipping.

## Texture filtering (2026-12-08)
- Bilinear filtering in raster.c when TEXTUREMAG (0x11) or TEXTUREMIN (0x12) asks for LINEAR (the game sets both to 2). Colour-keyed
  texels are dropped from the 2x2 footprint and the rest renormalised; a pixel whose unkeyed weight is < 0.5 is discarded, which
  gives clean cut-out edges (trees, fences) without dark fringes. No mipmaps (the game doesn't use them; distant detail aliases).
- `VIPER_FILTER=0` forces point sampling, `=1` forces bilinear. Race stays at the ~62 fps cap either way. Compare shots/filt0.png / filt1.png.

## Gamepad (2026-12-08)
- The game creates DirectInput 5, enumerates joysticks (EnumDevices type 4, ATTACHEDONLY), creates device 0 with c_dfDIJoystick,
  QIs IDirectInputDevice2, sets DIPROP_DEADZONE, creates 2-3 force-feedback effects, and reads it with Poll + GetDeviceState(0x50)
  from the input tick (0x416ea0, axis = (v - 32768) / 32768). It only polls joysticks referenced by a binding.
- `runtime/input.c` (DirectInput moved out of shim_dx.c): first SDL gamepad = DirectInput joystick "VIPRJOY0". Axes X/Y = left stick,
  Z = LT - RT (XInput-style shared trigger axis), Rx/Ry = right stick; buttons 1-10 = A B X Y LB RB Back Start LS RS; POV = d-pad.
  SetDataFormat is honoured generically (object GUID/type -> offset); DIPROP_RANGE/DEADZONE/SATURATION per axis; GetCapabilities,
  EnumObjects, GetDeviceInfo, GetDeviceStatus. Force-feedback effects are stub objects (IDirectInputEffect) - no rumble yet.
- CRITICAL BUG FIXED: COM argument counts were wrong for CreateEffect (5), EnumCreatedEffectObjects (4), SendDeviceData (5) and also
  EnumAttachedSurfaces (3), UpdateOverlay (6), BeginIndexed (6). CreateEffect's wrong count corrupted the guest stack: with any
  gamepad attached the game silently returned from its entry point at startup. Whole table audited against the DX5 headers.
- Bindings: use the in-game Options > Controls presets (keyboard / joystick / wheel) or click a field and press a control.
  Joystick preset = steer "Joy Left/Right" (X axis), throttle Button 1 (A), brake Button 2 (B). Hand-written "Joy AX+" style
  entries in options.cfg are rewritten by the game; don't hand-edit.
- Main thread now yields to the other cooperative guest threads at every PeekMessage and Flip (Windows would preempt there).
- Testing without hardware: `VIPER_VIRTUALPAD=1` attaches an SDL virtual gamepad; script actions `pad:AXIS=float` (SDL axis index)
  and `padb:BUTTON=0/1`. `VIPER_JOYLOG=1` logs what GetDeviceState returns. Verified: joystick preset + A + stick right -> 74 mph and
  steering (shots/padrace.png). Testing used a scratch game dir (Data symlinked, Config copied) so the real options.cfg is untouched.

## File mappings (2026-12-08)
- The game maps its .res resource files read-only (CreateFileMappingA PAGE_READONLY + MapViewOfFile whole file) and previously fell
  back to reading them into heap memory ("Couldn't create file mapping" in log.log).
- shim_kernel.c: H_MAPPING handles (dup'd fd, size, protect). Views live in a dedicated guest range 0x60000000-0x7f000000 (after the
  GH heap), 64K-granular first-fit with reuse; MapViewOfFile mmap(MAP_FIXED)s the file into the guest window at that address
  (MAP_SHARED for FILE_MAP_WRITE on a writable mapping, else MAP_PRIVATE so stray writes never reach the file). UnmapViewOfFile
  restores anonymous memory. Pagefile-backed sections (hFile = -1) use memfd. Writable mappings larger than the file extend it;
  read-only ones fail like Windows. Offsets must be 64K-aligned (ERROR_MAPPED_ALIGNMENT). Named sections are not shared by name.
- Verified: 10 map/unmap pairs during boot + race, address reuse works, log.log no longer reports the failure, race renders.

## Rumble (2026-12-08)
- With Options > Controls > Force Feedback on, the game creates two DirectInput constant-force effects (X and Y axis of an FF
  stick/wheel) and a spring (GUID_Spring), starts them, and updates both constant forces ~30x/s via SetParameters(DIEP_TYPESPECIFICPARAMS).
  The X force follows steering load, Y follows longitudinal load; both jump on impacts and kerbs.
- input.c: real IDirectInputEffect state (type, gain, magnitude, playing) incl. Start/Stop/Unload/GetEffectStatus and
  SendForceFeedbackCommand (reset/stopall/pause/continue/actuators on/off). ff_update() maps the force vector to
  SDL_RumbleGamepad: low-frequency motor = peak-held (120 ms decay) size of sudden force changes x2.5 (bumps, impacts);
  high-frequency motor = 35% of the steady force magnitude (road load). 250 ms duration, refreshed on every update, so rumble
  stops by itself if the game stops sending. The spring has no rumble equivalent and is ignored.
- `VIPER_FFLOG=1` logs forces and motor levels; the virtual pad logs received rumble. Verified end to end: during a scripted race the
  virtual pad received 600 rumble updates, peaks low=65535 (wall hit) / high=25524.
- Tuning knobs if it feels wrong on real hardware: the 2.5 jolt gain, 0.12 s decay and 0.35 steady share in ff_update().

## Wine side-by-side (2026-12-08)
- `tools/wine_compare.sh` runs the original game under Wine 11 inside a headless gamescope (`--backend headless`, 1024x768; no window,
  no mode switch on the real desktop), Wine audio off, throwaway prefix, scratch game copy. `tools/xtool.c` (XTest via libXtst.so.6
  without headers) injects clicks/keys and grabs the game window (XGetImage, clipped, with fallbacks). The same steps run on the
  recompiled build by frame number; shots/{wine,recomp,cmp} + pixel-diff summary. Our screenshots now save the game's front buffer
  at native resolution (not the scaled window).
- Results: main menu identical (0 px at 4% fuzz); quick race / grid differ only by the rotating car preview, cursor and edge pixels;
  race views match in content, colour, fog and HUD (regional mean colours within 1/255) - remaining per-pixel differences are on
  edges/texture detail from the ~0.2 s timing offset between captures (Wine runs on wall clock).
- BUG FOUND + FIXED: GetLocaleInfoA was a stub returning 0 with the buffer untouched, so the CRT's decimal point (LOCALE_SDECIMAL)
  was garbage and the lap timer read "0:18E5" instead of "0:18.5". Now returns en-US values for all common LCTYPEs.
- Capture robustness: xtool nudges the pointer before each click (a click at the previous click's position was ignored), clicks
  RACE twice, and grabs the TOPMOST visible window (Wine leaves the old 640x480 window around with a stale frame after the race's
  mode switch). Waits are generous because Wine runs on wall clock; race captures therefore land at different race times
  (e.g. lap time 0:15 vs 0:10) - compare race shots by eye / regional means, menus by pixel diff.
- Not a bug: under Wine in a 640x480 display the race runs at 640x480 (only mode offered); with 1024x768 available the game picks
  1024x768 for races in both builds, and the HUD is then 640 px wide, centred - identical in Wine and ours.

## Windows build (2026-12-08)
- `make OPT=-O1 windows` cross-compiles with MinGW-w64 (Fedora: mingw64-gcc, mingw64-SDL3) into build/win/ and packages
  dist/ViperRecomp-win64{,.zip} = viper.exe + SDL3.dll + README-Windows.txt. Imports: SDL3.dll + system DLLs only
  (-static-libgcc, static winpthreads). GUI subsystem; 16 MB main stack (Windows default is 1 MB).
- runtime/plat.{h,c} holds all host-specific code; shims never include <windows.h> (its macros clash with the Win32 names
  they implement). Windows specifics:
  - guest memory: 4 GB MEM_RESERVE + vectored exception handler that commits 64K on first touch. The kernel does not run
    user exception handlers, so anything the OS writes into guest memory must be committed first: plat_commit() in
    ReadFile/WriteFile and MapViewOfFile.
  - guest threads: fibers (ConvertThreadToFiber/CreateFiber/SwitchToFiber) instead of ucontext.
  - error escape: __builtin_setjmp/__builtin_longjmp on both platforms (MinGW's longjmp does SEH unwinding).
  - no weak symbols on PE (import_dispatch / present_hook defaults are #ifndef _WIN32).
  - files opened O_BINARY; FindFirstFile uses plat_wildcard (no fnmatch); localtime_r -> localtime_s.
  - file views: the file is read into the view (written back on unmap if shared+writable) instead of mmap.
  - console: attaches to the parent console when started from a terminal, otherwise logs to viper_log.txt.
- main.c: with no argument the game folder defaults to "Viper Racing" next to the executable (SDL_GetBasePath), then the
  current directory; a missing folder gives a message box.
- Verified under Wine 11 (headless gamescope): the zip layout with no arguments boots, reaches a race at 60 fps and exits
  cleanly; race screenshot matches the Linux build. Not verified on real Windows; audio and gamepad untested there.
- Linux regression after the port: main menu pixel-identical, race, threads and file views OK.

## MSAA + settings injected into the game's Options page (2026-12-08)
- rt_hook(addr, pre, post) in rt.c: host code around a guest function reached through dispatch() (indirect/vtable calls
  only; direct calls in lifted code bypass it).
- Options > Graphics is built by 0x47d900 (thiscall, ecx = page, vtable 0x4cb788): it fills 56-byte control records with
  the constructor 0x408f30 (thiscall on the record, 14 stdcall args: 0 type [5 text, 8 cycler, 0xb checkbox, 0xc radio],
  2 x, 3 y, 6 text char* / cycler list, 8 &var, 9 style [cycler 0x15, checkbox 7, text 0xb/0xc]), ends the array with
  the terminator record at 0x563828 and passes it to 0x4790c0 (thiscall page, array). Cycler lists are packed
  multi-strings "OFF\0LOW\0HI\0\0" (built by 0x475db0 from localized strings); the variable is a u32 index.
  The page's label objects are C++ statics (ctor 0x418f70 with the "GraphicsOptions:..." key; +4 = translated text).
  There is an unused GraphicsOptions:Fog string; no Fog control is built.
- runtime/gfxopts.c hooks 0x47d900 and adds an "Anti-aliasing" cycler (OFF/2X/4X/8X) + label below Reflections
  (0x1b8,0x140 / 0x1ed,0x142). gfxopts_poll() (every present) watches the variable, sets msaa_want and saves
  Config/recomp.cfg ("msaa N"). VIPER_MSAA overrides for one run without saving.
  Pitfall found: the variable must be initialised to the saved index before the first poll, or the first frame reads 0
  and switches MSAA off (and saves "off").
- raster.c MSAA: host-side buffer per 16-bit render target with n colour + n depth samples (u16) per pixel, standard
  D3D sample positions. Coverage and depth per sample, shading once per pixel at the centre. A pixel's colour samples
  are loaded from the guest surface on first touch in a batch (pgen[] == ms_gen), and touched pixels are averaged back
  into the surface per band at raster_flush, so 2D drawing (Blt, Lock, HUD) never sees the sample buffer. Depth samples
  persist; Viewport::Clear(Z) clears them; switching modes writes sample 0 back to the guest z-buffer.
  Mode changes are applied only between batches (apply_msaa at the end of raster_flush).
  VIPER_MSAA_DEBUG=1 starts samples as magenta instead of the surface pixel: any magenta in a race = a crack (none found
  at 4x/8x).
- Speed work done at the same time (all modes): integer bilinear fast path (two channels per 32-bit lerp, 8-bit
  weights, rounded; float path kept for colour-keyed texels), raster.c at -O3 -fno-math-errno, MSAA interior fast path,
  per-sample depth offsets, branch-free depth tests.
  Race at 1024x768, 16 threads, VIPER_PROF share of frame time in the rasterizer: off 39%->32%, 2x 50%->40%,
  4x 60%->47%, 8x 82%->60%; all hold the ~62 fps cap. Single-threaded, no MSAA: ~26 ns/pixel -> ~21 ns/pixel,
  ~1.6M span pixels per frame (overdraw ~2). VIPER_PROF now also prints flushes, triangles, span pixels and
  rasterizer thread-time per frame.

## GPU renderer, step 1 (2026-12-09)
- runtime/gpu.c: SDL3 GPU API on Vulkan. raster.c still produces screen-space triangles and state snapshots; at each
  flush the batch goes to gpu_flush() instead of the CPU bands (flush_gpu() in raster.c). Colour targets are
  B5G6R5_UNORM (bit-identical to the guest RGB565), depth is D16 and lives only on the GPU (Viewport::Clear records
  pending clears; partial ones are drawn as a full-screen depth-only triangle with a scissor). The touched rectangle is
  uploaded from guest memory before drawing and read back after, so HUD/menus/Lock see the same memory as with the CPU.
- Shaders in runtime/shaders (GLSL -> SPIR-V by glslangValidator at build time, embedded via build/gpu_shaders.h).
  d3d.frag reproduces shade()/outpix(): integer bilinear path, keyed texels excluded, blend modes, specular, fog,
  alpha test, and the CPU's 8-bit round + 5/6/5 truncation when not blending.
- Setting: Options > Graphics > Renderer (CPU/GPU, gfxopts.c), saved as `renderer cpu|gpu` in recomp.cfg;
  VIPER_RENDERER overrides. Default GPU since 2026-12-09 (menu shows CPU when Vulkan is unavailable, without saving). MSAA on the GPU: see step 2 below.
- Lessons:
  * The first run on the real Radeon RX 7800 XT hung the GPU ring (amdgpu reset the context; the desktop survived).
    Since then all GPU testing uses lavapipe (VK_ICD_FILENAMES=.../lvp_icd.x86_64.json). Likely causes, all fixed:
    near-plane-clipped vertices hundreds of thousands of pixels off-screen; texture copy offsets not aligned to the
    texel size; clip rects/scissors not clamped to the target; texelFetch able to go out of bounds for wrapped
    non-power-of-two textures with huge coordinates. Now: triangles are clipped to the clip rect on the CPU (every svx
    field is screen-linear, so this is exact), every upload section is 256-byte aligned, rects are clamped, wrapc()
    clamps, non-finite vertices are dropped, and resource creation failures fall back to the CPU renderer.
  * lavapipe's clipper interpolates `noperspective` attributes wrongly when it has to clip: colours came out 0 on
    road polygons crossing the screen edge (12% of race pixels differed). Colours/specular/fog are now sent
    premultiplied by w and perspective-interpolated, then multiplied by gl_FragCoord.w in the fragment shader, which
    is exactly screen-linear without relying on noperspective.
  * Runs are not repeatable frame for frame (game timing), so compare tooling must work inside one run:
    VIPER_GPU_COMPARE=1, VIPER_GPU_DUMP=worst:<dir>, VIPER_GPU_PROBE=auto|x,y.
- Status on lavapipe: race ~1.5-2% of touched pixels differ, ~0.1% by more than one 565 step (mostly z-fighting of
  coplanar road/grass edges with 16-bit depth). Windows build: GPU renderer works under Wine (on lavapipe).
- Real hardware (RX 7800 XT, RADV), after the fixes: full race, no hang, no kernel messages. Compare: ~5-7% of
  pixels differ, ~0.4% by more than one step, almost all in stacked translucent tyre smoke (the GPU's blend unit rounds
  each layer to 565 differently from the CPU's 8-bit blend + truncation; visually identical). Frame share spent in the
  rasterizer: CPU 31-46%, GPU 9-11% (including the per-flush readback); both hold the 62 fps cap.

## GPU renderer, step 2: MSAA (2026-12-09)
- Same rule as the CPU MSAA: each batch starts with every sample = the surface pixel; only depth stays per-sample
  across batches. gpu.c uploads the rect into a 1x sampled texture (grt.src), a full-screen pass (copy.frag) writes it
  into all samples of the multisampled 565 target (grt.ms), the batch draws there with a multisampled D16 (grt.zms),
  and the render pass resolves into the 1x target (grt.c), which is read back as before.
- Pipelines are keyed by sample count; aux_pipeline() makes the per-count depth-clear and load pipelines. Changing the
  sample count drops depth for that frame (clr_all).
- If the device lacks the requested count, samples_for() picks the nearest supported one (higher first). lavapipe has
  4x and 8x but not 2x; the RX 7800 XT (RADV) has all three.
- Compare mode now lets the CPU reference keep its own MSAA, so both sides use the same setting. On lavapipe 4x/8x:
  ~0.1-0.2% of pixels differ by more than one step (as without MSAA). On the RX 7800 XT: ~0.4% (the tyre-smoke
  blending difference seen without MSAA), no errors. Speed on the RX 7800 XT: 8x costs ~1% of the frame (9% -> 10%).
- Default anti-aliasing (gfxopts.c): until a value is picked in the menu, msaa_index = -1 and the effective value
  follows the renderer in use: 4x with GPU, off with CPU (also after a fallback to CPU). The menu shows the effective
  value; recomp.cfg gets an `msaa` line only once a value is picked. VIPER_MSAA is a separate per-run override and is
  never saved.

## GPU renderer, step 3: custom resolution (2026-12-09)
- Went through an integer "Render scale" cycler and a "Resolution" cycler of 4:3 sizes; ended as a "Custom" choice in
  the game's own Screen Resolution radios plus a size box (gfxopts.c).
- The game: page builder 0x47d900 makes radios (record type 0x0c: text, value, &video_mode at page+0x18, style 8) for
  video_mode 1..4 = 512x384, 640x480, 800x600, 1024x768, each only if 0x44f4c0(mode) says the display mode exists
  (512x384 never does here). The page saves video_mode to options.cfg on exit (0x47e550); race start (0x460560) reads
  it, checks 0x44f4c0 (unavailable -> 2) and calls 0x448c10(mode), whose jump table sets the size (5+ = error).
- Custom = video_mode 1. Our radio shares the variable, so the group works natively. Hooks (direct calls routed through
  dispatch() by HOOKED_CALLS in tools/lift.py): 0x44f4c0 reports mode 1 available, except inside the page builder
  (else the game adds its own 512x384 radio); 0x448c10 turns 1 into 4 (the game runs at 1024x768); 0x47e550 (page
  closes) reads video_mode and the size box. At start the game's options.cfg is read for video_mode.
- Size box: record type 9, as the main menu's name box (0x481510 builds it by hand): x, y, w, h, 1, -(max+1), buffer,
  style 9; the control edits the buffer in place (click sets the cursor, Backspace, WM_CHAR). Width under 0x78 clips
  the text. Parsed as WxH or a height; width = height * 4/3. Saved as `custom WxH` in recomp.cfg; default the desktop
  height. VIPER_RESOLUTION overrides the size for a run. Script action `type:<text>` sends WM_CHARs.
- The window follows the Screen Resolution setting (gfx_window_size: the mode's size or the custom size, fitted to
  the usable display area): at creation, and via sdl_window_follow() as soon as the setting changes; not on the game's
  own mode switches (menus are always 640x480). VIPER_SCALE overrides. The window is not resizable (no
  SDL_WINDOW_RESIZABLE); only the setting sizes it. While the page exists (live_page: built ..
  saved) gfxopts_poll reads video_mode every frame (radio clicks apply at once) and the size box after a 1 s pause or
  on Enter (sdl_enter_count), since typing "1600x1200" passes through "1600", a valid height.
- Any surface (640x480 menus, 1024x768 race) is drawn at the chosen width, same aspect; factors are non-integer (1.875
  for 1920 over 1024), so the shaders map with floor(frag * w / hw) and down.frag averages the hi-res pixels whose
  centres fall inside each 1x pixel. Scissors/clear rects map edges with hx()/hy() (rounded).
- gpu.c, per target with a hi-res size: hi-res colour hi[] (two when MSAA resolves into it: ping-pong, since a texture
  cannot be sampled and resolved into in the same pass) and hi-res depth (zh, or zms with MSAA).
  Per batch: upload the rect into src (1x); hload.frag copies into hi the pixels where src != c (c = last 1x GPU
  result = what the game's memory held after the last batch), i.e. what the game's 2D code changed; draw at the hi-res size;
  down.frag box-filters hi into c, which is read back as before. A fresh hi image loads the whole surface (hfresh).
- Presentation: Flip passes the back surface (present_back), whose grt holds the frame. gpu_compose() uploads the
  flipped frame into src and comp.frag picks hi where frame == c, else the frame's own pixel (HUD, text). Only when the
  target was drawn since the last present (drawn_seq), so menus without 3D never show stale hi-res pixels.
- The window is presented through the same Vulkan device (SDL_CreateGPURenderer, set up by sdl_gpu_device() when the
  GPU renderer starts) and the composed texture is wrapped with SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, so it never
  leaves the GPU. If that renderer cannot be made, the image is read back and uploaded (also used for screenshots).
  The window image is BGRA8 (SDL_PIXELFORMAT_ARGB8888): SDL's GPU renderer has no RGB565 textures (it converts 565
  uploads, but cannot convert a wrapped GPU texture), and the first version, 565, showed a black window as soon as the
  hi-res image was used. Screenshots read the image directly and did not show it; the script action
  `wshot:<file>` saves what the window renderer actually drew (SDL_RenderReadPixels).
- RX 7800 XT, race at 4x MSAA: share of the frame in the renderer 9% (1024x768), 10% (1440x1080), 12% (1920x1440),
  15-16% (2880x2160), all at the 62 fps cap. Works headless on lavapipe and in the Windows build under Wine.

## Widescreen (2026-12-09)
- Custom sizes may be wider than 4:3 (parse_size: 4:3 .. 32:9; default the desktop's size). Hor+: the game still
  renders its 4:3 frame (1024x768); the hi-res image is the chosen size, the surface mapped to its centre
  (x -> ox + x * cw / w, cw = w * hh / h; gpu.c target_size / hx). The game sends untransformed LVERTEX geometry and
  raster.c clips only at the near plane, so triangles beyond the 4:3 view reach gpu.c; batches whose clip rect spans
  the surface's full width (the race view; not the mirror, a sub-rect) are clipped to the whole hi-res width
  (ext0/ext1) and their scissors, depth clears and colour clears (gpu_clear_c, hload mode 2) extend to the sides.
  The game's own culling did not show missing objects at the sides in race shots (city track, 2560x1440, 3440x1440).
- comp.frag: side columns show the hi-res image, or the frame's edge pixel where the game's 2D covers it on that row
  (the black band behind the top HUD, fades), so 2D bands continue across. Menus without 3D are letterboxed by SDL;
  menus with 3D get a hi-res image with black sides (hload mode 1 on a fresh image).
- sdl.c: logical presentation = the shown image (hi-res or the game's frame); mouse coordinates are mapped through
  the centre rectangle (pres_ox, pres_cw). Script action `wclick:x,y` sends a real SDL click at window coordinates.
- RX 7800 XT, 4x MSAA: 12% of the frame in the renderer at 2560x1440, 14-15% at 3440x1440, 62 fps.

## Fullscreen (2026-12-09)
- Options > Graphics > Fullscreen (cycler OFF/ON at 0x1b8,0x168, the row the Resolution cycler once used), Alt+Enter
  (sdl.c, from the event's own modifiers), saved as `fullscreen on|off`; VIPER_FULLSCREEN for a run. Borderless:
  SDL_SetWindowFullscreenMode(win, NULL) + SDL_SetWindowFullscreen. Leaving it resizes the window to the setting again.
- Fullscreen ignores Screen Resolution (that is the windowed setting): res_apply() draws at the monitor's desktop
  size (sdl_monitor_size) whatever video_mode is, and avail_pre() turns the race start's video_mode into Custom
  (return address 0x46058f of the 0x44f4c0 check: writes 0x540340 and the pushed argument), so the race runs at
  1024x768 with the 3D at the monitor's size. options.cfg keeps the user's choice. Frames shown at the game's own
  size (CPU renderer, menus without 3D) are letterboxed (SDL logical presentation, SDL_SCALEMODE_PIXELART).
- The custom size is written to recomp.cfg only once chosen (custom_chosen): saving another setting must not freeze
  the desktop-size default.
- Tests: Linux build inside `gamescope --backend headless -W 1920 -H 1080` with SDL_VIDEO_DRIVER=x11 (a real
  monitor size; offscreen's display is 1024x768). Script action `wkey:SCANCODE[,alt]` injects SDL key events
  (SDL_Event must be memset: `= {0}` zeroes only the union's first member, the first injected event carried a
  garbage `repeat`).

## Race view behind the top HUD (2026-12-09)
- The race view is a full-width viewport 1024x704 at y 64 (the mirror is 204x51 at 410,64). gpu.c detects it per
  flush (full width, top edge 1..H/8, reaching the bottom: g->band = its top) and, with a hi-res target only, draws
  it and its colour clear (hload mode 3) up to the top. The game's projection already covers the band (clip
  y 0.6875/1.375 of a 1024x704 view): the geometry above is sent anyway, like the widescreen sides.
- Presentation (comp.frag): rows above the band show the hi-res image where band_mask() says the game's pixel is
  background: black (0) and 4-connected through black to the band's edges (flood fill on the CPU per presented
  frame, uploaded as an R8 texture). HUD art, including black details enclosed by it, stays. g->band is reset after
  each compose, so screens without the race view keep their strip.
- At the game's own resolutions (no hi-res target) nothing changes. RX 7800 XT 3440x1440 4x MSAA: 62 fps, raster
  15-17% (was 14-15%).

## Frame rate (2026-12-09)
- The 62 fps cap is the game's own: thread loop 0x414a80 (created by 0x4149f0 from 0x4164d0 with period 0x10 ms)
  runs 0x416520, which calls the tick list at 0x4f2bc0 (race state machine 0x425eb0, 0x46e880, ...), then sleeps
  period - elapsed (Sleep via 0x414cc0, return 0x414af4). The main thread draws and Flips once per tick.
- The simulation uses real time (QueryPerformanceCounter through 0x413a20): at 2x ticks and uncapped, speed vs lap
  time matches 62 within a few mph (37@3.3 s / 38@3.4 s; 44@3.0 s / 47@3.0 s; 79@9.8 s / 80@10.0 s; 88@11.2 s).
- Options > Graphics > Frame rate (cycler at 0xfa,0x154): 62 / SYNC / MAX, saved as `framerate 62|vsync|uncapped`,
  VIPER_FPS for a run. SYNC and MAX make that one Sleep (return 0x414af4, callback [esp+0x24] == 0x416520) a yield;
  SYNC keeps SDL_SetRenderVSync(1) so the present paces the frames, MAX sets it to 0.
- Measured (RX 7800 XT, 1024x768 4x MSAA): headless gamescope -r 144: SYNC 144.0 fps, MAX ~190, 62 62.3.
  Offscreen MAX: GPU ~200-236, CPU renderer ~138 in a race; menus run at thousands of fps.
- recomp.cfg now stores saved copies (renderer_saved, fullscreen_saved, fps_saved): the VIPER_RENDERER /
  VIPER_FULLSCREEN / VIPER_FPS overrides were written to the file whenever another setting was saved.

## Camera at frame rates above 62 (2026-12-09)
- The race tick 0x420a10: 0x422ab0 (ecx 0x50b648) returns the physics steps due by real time (16 ms each), the
  tick runs them (0x4212a0 + inc [0x50bc3c]), then calls the camera controller 0x421370 once (snapshot+4; camera
  block 12 floats; mode at snapshot+0x34, return value at +0x38). The controller advances smoothing (0.95/0.05 at
  0x421758), the countdown orbit and F5/F6 transitions per call.
- runtime/camera.c (both functions in HOOKED_CALLS; rt_hook_skip lets a pre hook skip the original with a plain
  ret): at 62 pass-through. At SYNC/MAX the controller runs only on ticks with >= 1 physics step and skipped ticks
  get the last camera, so camera and cars change on the same ticks (measured: 375 joint changes in 6 s, none
  apart). Outside normal racing (paused 0x50bf08, 0x50bc28, game mode [0x4d7028] != 1) 0x422ab0 returns 1 per
  call regardless of time; there the call itself is let through once per 16 ms of real time.
- First attempt (camera on its own 16 ms clock, interpolated relative to the car) stuttered when turning: the two
  16 ms clocks drift against each other. Don't reintroduce a separate camera clock.
- Finding: car+0x38 changes only every ~16 ms at any tick rate: physics steps at a fixed 62.5 Hz on real time, and
  the cars are drawn at the last step's position (a car body's world matrix repeats for ~3 frames at 374 fps). So
  SYNC/MAX do not add motion smoothness by themselves; that needs render interpolation of the cars (prev/cur
  matrices per physics step, written interpolated around the frame's draw 0x45cc20 and restored after) plus the
  camera computed at render time. Unknown yet: whether wheels/parts derive from car+0x38 at draw time.
- Debugging aids used: a page-protection write watch (mprotect + single-step, host RIP -> lifted function name via
  addr2line, guest return addresses from the guest stack) found 0x50d440 (view matrix) <- 0x44e100 <- camera
  0x53de48 <- snapshot (0x425bd0) <- 0x421370. Script: VIPER_SCRIPT_MS=1 times VIPER_SCRIPT/VIPER_EXIT_AFTER in ms.

## Variable physics steps (default at SYNC/MAX since 2026-12-09; VIPER_VARSTEP=0 turns them off)
- Only at SYNC/MAX and in normal racing. 0x422ab0 still computes the 16 ms grid steps (N); its result is replaced by
  one step per frame of the frame's real length (2..16 ms; longer frames split, at most 4). The physics reads its
  step from float constants in .rdata, set to that length during the steps and restored before the camera call:
  0.016 at 0x4c8f88 0x4c9108 0x4c9580 0x4c9944 0x4c99cc 0x4c9d14; 62.5 at 0x4c9830 0x4c9940 0x4c99d0 0x4c9cb4
  0x4c9cc8; 0.008 at 0x4c9c5c; 31.25 at 0x4c8d64.
  Also step constants the compiler pre-multiplied: 0.128 = 8 dt at 0x4c99dc (clutch travel per step in the gearbox
  state machine 0x43ffc0, gearbox at car+0xc98, clutch car+0xcf8: shifts took ~34 ms instead of 160-257 ms at MAX),
  0.512 = 32 dt / 0.256 = 16 dt at 0x4c91c4 / 0x4c91c8 (ramps in 0x4330c0). Ambiguous and left alone: 0.4 / 2.5 /
  12.5 (0x4c8da0 0x4c8dd0 0x4c8e8c 0x4c8e90 0x4c9138 0x4c9148 0x4c96cc 0x4c983c 0x4c9ca8). Left alone: 0x4c8ae0/e4 (0x422ab0), 0x4c8b20 (race clock
  0x425ae0 = counter * 0.016), 0x4c8cac (replay seek 0x426950/0x426fb0), 0x4c8634 (0x40e510).
  One `push 0x3c83126f` (0.016f as an argument, 0x4408e3) is lifted as a read of 0x4c99cc (PUSH_FROM_MEM, lift.py).
- The step counter [0x50bc3c] (race clock, replay recording 0x427320 writes only when its slot changes) is kept
  on the grid: each variable step sees base + N*i/n (hook on 0x4212a0, now in HOOKED_CALLS), after the loop base + N.
- The camera controller runs on its own regular 16 ms clock (accumulator of real time), not on the grid steps:
  0x422ab0's grid steps are seen at irregular tick times (13.7-19.1 ms apart), and blending on them jittered
  (user report). Between controller steps the camera is interpolated relative to the followed car, alpha =
  accumulator / 16 ms. Measured per-frame jitter (p95, residual from the neighbouring frames): car in view
  0.71 -> 0.08 mm, camera path 21 -> 1.3 mm (about the car body's own).
- Minimum variable step 0.5 ms: with 2 ms the car moved only every 3rd frame at ~530 fps (uneven motion).
- Measured (Sunset Mesa, MAX, offscreen GPU): speed vs race clock matches 62 within 1-2 mph until the car leaves
  the road; per-step speed (distance / step length) changes 0.1% step to step, so the motion is continuous.
  Not checked: AI over a full lap, replays and ghosts recorded with it, sound, collisions, other tracks.
- Input at SYNC/MAX (camera.c, 0x43b720 and 0x4452c0 in HOOKED_CALLS): the frame loop 0x4022e0 calls 0x425c70 per
  frame, which runs the input mapping 0x43b720(dt) with dt = race-clock advance clamped to 0.01..0.25 (most frames
  got the 0.01 floor at high frame rates: keyboard steering ramps ran ~80% fast at 144). 0x43b720 polls the
  controllers (0x4452c0 with flag 1) only every 1/18 s of that dt: ~15 times a second at 62 fps, so analog steering
  (global 0x50c878 -> 0x43bdf0 -> rate limit 0x433530, 0.24 per call -> car+0x500, front wheel angle car+0x630/
  +0x7d4) moved in steps. Now dt = real time since the previous call and the controllers are read on every call.
  Measured with a virtual pad sweeping the stick: wheel angle changes 15/s at 62, 154/s at 155 drawn fps.
  Note: at MAX the tick thread (camera calls) ran 465/s while the main thread drew 155 fps; logs per camera call
  count ticks, not drawn frames.
- Sound at SYNC/MAX (camera.c): the sound engine update 0x46ec50 (tick-list function pointer [0x4e00ac], tick
  thread) advances voices per call (engine start, envelopes, engine loop) and mixes ahead (0x471750, ~80 ms lead,
  0x200-byte chunks). Once per tick, it ran hundreds of times a second at MAX: engine start short, countdown beeps
  weak/missing, and 33 discontinuities in 3 s of engine loop (max step 2199-3058 vs 607 at 62). Now it runs once
  per 16 ms of real time (own accumulator; skipped calls are a plain ret): race-start envelope and beep timing
  match 62, 0 discontinuities (max step 625-687). Measured with VIPER_WAV + SDL_AUDIO_DRIVER=dummy.

## Independent triggers (2026-12-09)
- The pad's triggers share the DirectInput Z axis (LT - RT), so throttle and brake bound to its two halves ("JB Up" /
  "JB Down", binding type 2 codes 6 / 7) cancelled each other: both pressed gave throttle - brake.
- The game evaluates every analog binding in 0x447390(binding) (+0 type: 1 key, 2 axis half, 3 button, ...; +4 code;
  +8 joystick; axis codes: even = negative half, odd = positive half; codes 6/7 read block +8 = lZ, the block filled
  by 0x416ea0 from DIJOYSTATE as (v - 32768) / 32768). 0x447e10 ("pressed") calls it too.
- input.c hooks it (HOOKED_CALLS 0x447390): for type 2 codes 6/7 it returns the single trigger (code 6 = RT, code 7 =
  LT), scaled through the device's range/deadzone like the Z value would be. Menu binding still sees the shared Z, so
  existing bindings and the preset keep working. Physics takes them separately (throttle car+0xde0 -> engine,
  brake car+0xde4 -> wheels).
- Test: VIPER_VIRTUALPAD now picks the virtual pad even when a real controller is connected (before, the real one won
  and scripted pad actions did nothing). Virtual triggers rest at -1: pad:5=1 presses RT, pad:5=-1 releases it.
  Measured: RT alone -> throttle 1 brake 0; RT + LT -> 1 / 1; LT alone -> 0 / 1.

## Tachometer in the wide image's corner (2026-12-09)
- Widescreen race view (GPU, hi-res, band found, ox > 0, game frame 1024x768): comp.frag moves the tachometer the
  game draws at frame x 14..146, y 622..753 to the wide image's bottom-left corner (same 14 px margin, now in the side
  column). Its pixels are taken where the game drew over the 3D (front != prev); the old spot shows the hi-res 3D.
- Risk: any other 2D drawn inside that old rectangle during a race (fades, overlays) is hidden there.

## Spoiler on every car: a third-party patch in race.bin (2026-12-09)
- This copy of race.bin (dated 2016, from a CGN release) has two NOPs at 0x4673d7 in the car loader 0x466e70, in place
  of `je 0x467400` (74 27). The jump skips loading the spoiler model (%ss.mod, e.g. vipers.mod) unless the flag from
  0x464970 is set: car tag 'RACA' with upgrade level >= 4, or 'RACP' with level >= 3 and a setup value < -0.6. With
  the NOPs every car, including a new career car and Quick Race, has the spoiler.
- tools/disasm.py Image.unpatch() restores the original bytes (only if the NOPs are there), so both the disassembler
  and the lifter translate the original code. A scan for other `cmp/test` + `nop` sites found no other patch.
- Rebuild after pulling: tools/disasm.py, make gen, make.

## Based on version 1.0 (2026-12-09)
- The project now targets Viper Racing 1.0 (race.bin PE timestamp 0x362dfdc2, 21 Oct 1998). The copy used before was
  1.1 (Sierra's patch of Jan 1999), re-linked in 2004 by the CGN release, with two third-party code edits: the spoiler
  `je` at 0x4673d7 NOPed (spoiler on every car; 1.0 has `74 27` there) and the `add [esp+4], 0x96000` after
  GetAvailableVidMem at 0x44fd06 NOPed (likely a fix for big video memories; our shim reports 32 MB). The disassembler's
  un-patch was removed; main.c refuses any race.bin but 1.0.
- Port of the runtime's addresses: functions matched between the two disassemblies (8504 of 9344 identical modulo
  addresses, the rest by sequence similarity), then aligned instruction by instruction; data/constant addresses by
  operand votes. Every address checked (values of the dt constants, call sites before return addresses, field use).
  Differences found: two 0.016 constants of 1.1 are one in 1.0 (0x4c7da0); the second ramp constant in 0x432c80 is
  0.128 in 1.0 (0.256 in 1.1); 1.0's binding reader 0x446980 is simpler (no joystick index, 4 axes X/Y/Z/Rz at
  0x509888.. filled by 0x416d30, buttons 1-8 only), codes 6/7 are still the Z halves (the triggers).
- 1.0 lacks 1.1's fixes: replay controls at high resolutions, mirror size per video mode, garage lock-up, force
  feedback strength, multiplayer fixes, "-nointro". Both show a Hacks tab in Options (Horn Ball, Pave The World,
  Wheelie, vehicle: exotic/plane/sedan/sports/viper). The 1.1 copy labels itself "v1.2.5 2016" (race.bin string).
- tests/t_fpu.c still names a 1.1 address (0x41e660).
- The user's 1.1 Config (career, ghosts, scores, setups) is backed up in ../ViperRecomp-backup-1.1-Config; only
  options.cfg and recomp.cfg were copied into the 1.0 folder.

## Both versions in one program (2026-12-09)
- `make gen` (tools/gen.sh) disassembles and translates every game folder in GAMES (default "Viper Racing",
  "viper_racing_1.1") into build/<version>/ (analysis/<version>.db); functions are named v10_f_<addr> / v11_f_<addr>,
  tables v10_gen_tab / v11_gen_tab. The Makefile builds in the translations present (-DHAVE_v10 / -DHAVE_v11 for
  ver.c), so owning one version is enough to build. Program size ~66 MB with both.
- runtime/ver.c: per version, every guest address the runtime uses (struct gamever); main.c picks it by the PE
  timestamp (1.0 0x362dfdc2, 1.1 CGN 0x40e074ad) and refuses others. lift.py VERSIONS: hooked calls and the
  push-from-memory operand per version. disasm.py UNPATCH: the CGN 1.1 spoiler NOP is undone again (0x4673d7).
- tests/difftest.py: build libgen.so from rt.c ver.c (-DHAVE_vNN) and build/vNN/gen_*.c; rt_init picks the version.
- Both tested headless: menus, Quick Race (no spoiler in either), race at MAX (~150-200 fps), per-frame physics.
- Mirror: 1.0 draws it only in camera views 0-2 (0x45dab0: view in {0,1,2}); the community 1.1 in views 0-7 (0x45ea20). The
  user's saved view 4 therefore shows no mirror in 1.0. Game behaviour, not a port bug.

## Official 1.1 as a third version (2026-12-09)
- viper_racing_1.1 = 1.0 + Sierra's viper11.exe (Wise 16-bit installer, Feb 1999). It replaced race.bin (binary diff in
  Wise's format: header 01, crc32 fields, new size 0x13d800, source crc32 0x358d5bed / size 0x13d000 = 1.0), race.res
  (identical to the community copy's), Sierra.inf, added readme1.txt. Run under a 32-bit Wine (wine-core.i686,
  WINEARCH=win32, wine32) in headless gamescope; the 64-bit-only Wine crashes in winevdm. Result: 1300480 bytes,
  crc32 0x1023274d (as in the diff header), PE timestamp 0x36acae44.
- Version names: v10 (1.0), v11 (official 1.1), v11c (community 1.1, PE 0x40e074ad, "v1.2.5 2016"). Official 1.1's
  addresses mapped from the community build's by matching disassemblies, then checked (call before each return
  address, constant values, the variables' read/write pattern; 31.25 at 0x4c8a30 found by value).
- Official 1.1 is close to 1.0 where the community build differs: the binding reader has 1.0's layout (8 buttons, one
  joystick), the mirror is drawn in camera views 0-2 only (0x45de60). So the mirror in views 0-7 and the 16 buttons /
  several joysticks are community changes, not Sierra's.
- lift.py: a function whose entry does not decode is junk (official 1.1 has a data word pointing into an instruction,
  0x455241).

## Money and dates (2026-12-09)
- GetCurrencyFormatA and GetDateFormatA were stubs returning 0: the career's funds (career screen, log book, upgrade
  shop) showed nothing or stale memory, and item prices in the upgrade shop were missing; log.log said
  "GetDateFormat fails". Both now format en-US (shim_kernel.c): currency per CURRENCYFMTA or "$1,234.00" defaults
  (the game shows "$500", "$1,500"), dates per picture or "M/d/yyyy" / DATE_LONGDATE.

## Mirror in every camera view for 1.0 and 1.1 (2026-12-09)
- tools/disasm.py's byte-edit table (UNPATCH) now also holds deliberate changes: in the "mirror wanted?" function
  (1.0 0x45dab0, 1.1 0x45de60) `cmp eax, 2; je` becomes `cmp eax, 7; jbe` (1.0 0x45dac4, 1.1 0x45de74), the community
  build's change (0x45ea20); the functions are otherwise byte-identical. Checked in a race with camera view 4.

## Building on Windows (2026-12-09)
- Makefile: with OS=Windows_NT (any Windows shell) `make` builds the Windows target with WCC=gcc and
  WSYS=$(MINGW_PREFIX) (MSYS2 UCRT64: /ucrt64, SDL3.dll in its bin); PY prefers .venv/Scripts/python.exe (a
  python.org venv; MSYS2 has no Python capstone package, pip has win_amd64 wheels). vers.stamp no longer needs cmp.
  tools/gen.sh strips the \r of Windows Python's output.
- Checked here: `make -n OS=Windows_NT` picks the native commands; the Windows Python 3.12 (embeddable, capstone
  5.0.7 / pefile wheels) under Wine ran gen.sh: same disassembly (9711 functions, 215242 insns) and C files identical
  to Linux's apart from CRLF. Not run: MSYS2 itself (pacman packages, its make and gcc) on a real Windows.

## Linux AppImage (2026-12-09)
- `make appimage` (tools/appimage.sh): compiles build/ai/viper in an Ubuntu 22.04 container (podman/docker, image from
  tools/appimage/Containerfile: SDL3 3.4.22 from source in /opt/sdl3) -> glibc 2.35+. The host build needs glibc 2.38
  (C23 __isoc23_strtol & co.) and Fedora's SDL3 2.43, too new to ship. AppDir: usr/bin/viper (rpath $ORIGIN/../lib),
  usr/lib/libSDL3.so.0, AppRun, .desktop, icon from race.bin (tools/exeicon.py: 32x32 4bpp DIB scaled to 256).
  appimagetool (continuous) runs with --appimage-extract-and-run, so no FUSE is needed to build.
- main.c: without a game-dir argument, "Viper Racing" is looked for next to $APPIMAGE (the .AppImage file) rather
  than next to the program, which is inside the read-only mount. Checked with the host build and a fake $APPIMAGE.

## Gamepad axes: triggers on Z and Rz (2026-12-10)
- Reported on Steam Deck (AppImage, Steam Input): only the left stick could be bound. Two causes:
  1. 1.0 and official 1.1 read only four axes: the poll (1.0 0x416d30) converts DIJOYSTATE X, Y, Z, Rz (and Rx/Ry,
     unused) into floats at 0x509888 (1.1 0x50abc8); binding codes 0/1 X, 2/3 Y, 4/5 Rz, 6/7 Z (halves), 8-15 the same
     as 0..1 ranges. Our right stick is Rx/Ry, so it can't be used there. The community build reads 8 axes ("JoyC..").
  2. The trigger separation hook on the binding reader (0x446980) answered with live values also when Control Detect
     evaluates its rest snapshot (0x446de0 / 0x446e90 copy the snapshot into the state and call the reader), so the
     difference was always 0 and triggers were never detected.
- Now the left trigger is Z and the right trigger Rz, each resting at the centre (input.c pad_axis), and the hook is
  gone: the triggers are two independent axes, detected normally ("Joy BDown" = Z+, "JB Right" = Rz+). Checked in
  1.0: both bound in Control Detect; in a race, right trigger alone 48 mph after 6 s, both held 0 mph, releasing the
  left trigger 31 mph 2 s later. Community: right stick binds as "JoyCLeft". Old trigger bindings must be redone.
  V->binding_fn and the lifter's hook entry stay (unused).

## Performance pass (2026-12-10)
- Reported: Steam Deck OLED (90 Hz) runs at 65-75 fps even at SYNC/MAX while drawing ~8 W: single-thread bound.
- Measured here (race at MAX, Custom 1280x800, 4x MSAA, RX 7800 XT / 5800X3D) with a SIGPROF sampler (temporary):
  - truncl ~8%: fround_int (x87 fistp/frndint, MSVC _ftol) called libm. Now an inline path for |v| < 2^62 (checked
    against libm in all four rounding modes, signed zeros and halves included).
  - the generated code still included a stale build/rt.h (copied only by `make gen`): Makefile rule keeps the copies
    of rt.h / shim.h current.
  - dispatch(): binary search over ~9700 functions -> direct table over the code range (built on first use).
  - the low-res frame was uploaded to the window texture every frame even when the hi-res image is shown: skipped.
  - -O2 instead of -O1 for the generated code (+20%). Strict aliasing is part of the gain but the game type-puns guest
    memory (float stored, read back as int; word inside dword), so float/double/long double/u16 guest accesses now use
    may_alias types (rt.h a16/af32/af64/af80; lift.py emits af32 & co.). u32 stays plain. -fno-strict-aliasing would
    cost ~6%; the unsafe build (no may_alias) was another ~25% faster but can reorder punned accesses.
  - fps: 190 -> ~275 (host gcc 15) / ~290 (AppImage, gcc 11). Per frame now ~22% waiting on GPU fences (2 flushes +
    readbacks), ~15% our D3D vertex path, the rest spread over hundreds of game functions.
- Physics unchanged: right trigger 50 mph at 4.0 s (48 at 3.9 s before); all three versions race.
- Further options if needed: pipeline the per-flush readback (lazy download / skip uploads of unchanged surfaces);
  on Linux, guest accesses through __seg_gs (a separate address space, so they can't alias host globals) would get
  the unsafe build's speed safely.
- Tried and dropped: deferring the per-batch readback so the mirror batch continues on the GPU from the race
  view's result (one wait per frame instead of two). No gain on the RX 7800 XT nor on the Steam Deck (GPU wait
  stayed ~22% of the frame at 8x MSAA): the race view's GPU time is what is waited for, and the mirror batch is
  too small to hide it.
- No readback for hi-res batches (gpu.c KEY / gpu_materialize): the batch's region of guest memory is filled with
  KEY (RGB565 0x07F8, bright cyan) and the 1x comparison texture (c) is cleared to KEY, instead of downloading the result and
  waiting for the GPU. The window composition already shows the hi-res image wherever guest memory equals c, so the
  game's 2D (HUD, pause menu) still shows on top. The real 1x result is kept in g->r and copied into guest memory
  (KEY pixels only, synchronous) when the game reads the surface as a source (Blt, BltFast, Texture::Load), before
  CPU drawing, when the renderer, the hi-res size or the display mode changes, and when a frame is not composed on
  the GPU. Only hi-res (Custom/fullscreen); 1x keeps the readback. GPU wait 21% -> 0%: desktop 1280x800 race
  ~266 -> ~328 fps; headless gamescope 1280x800@90 drawing 14% -> 8% of the frame. Checked: menus identical, Quick
  Race car previews, race at 1280x800 and 3440x1440 (HUD, mirror, moved tachometer, top strip), pause menu, End Race
  -> results. KEY was first 0x0841, which turned out to be the game's
  own dark grey (gear box, panels: 186e6 of 12e9 pixels): the gear box showed the 3D through it. A histogram of every
  frame (menus, races on 3 tracks, pause, results; 1.0, 1.1, community) found no pixel within +-12 levels of 0x07F8. `VIPER_GPU_READBACK=1`
  restores the readback.
  Only in frames with the race view (g->band: a full-width batch from the top strip down; the mirror batch follows
  it). A first version used camera_racing() (race camera ran in the last 0.2 s), but that camera code also runs
  for the menus' 3D previews once a race was played: Quick Race after a race was garbled. The menus redraw only what
  changes and keep the rest of the old picture: with KEY there (Quick Race car previews, the starting grid) they
  showed stale 3D while moving between screens (Steam Deck report; up to 2300 px off in fullscreen captures). Menu
  batches read back as before (KEY left over is first materialized); menus now match the readback path exactly.
  Steam Deck OLED: steady 90 at SYNC, up to ~150 fps at MAX (was 75-80).
- Widescreen side columns (comp.frag): the frame's edge pixel continues sideways only where the game's 2D covers
  both edges of that row (fades, full-screen overlays). The mouse cursor touching one edge in a composed menu
  (Quick Race, starting grid) drew a white bar from the cursor to the screen edge.
- Camera wobble at SYNC/MAX with per-frame physics (camera.c): the camera controller runs on its own 16 ms clock,
  but only inside game ticks, and at 90 Hz the game runs 3 ticks per shown frame, 0.1, 0.7 and 10 ms apart. The
  controller saw the car where the tick found it, so its smoothing got uneven car movement per 16 ms and the camera
  wobbled when the car turned quickly (steering reversals, crashes). Now the car's transform (car + 0x38) is
  interpolated to the controller's exact 16 ms instant between the ticks around it, written for the controller call
  and put back afterwards; the in-between blending is relative to that same car position. Measured on the shown
  frames (headless gamescope 1280x800@90, swinging left/right): camera yaw acceleration p95 3032 -> 318 deg/s2,
  lateral 183 -> 35.
- Rear-view mirror in 1.0 sized like 1.1 (runtime/mirror.c, tools/disasm.py): 1.0 draws it at a fixed 128x32 at
  y 64, centred, with a frame of fixed lines; 1.1 scales it to 128 * W / 640 by 32 * H / 480 (160x40 at 800x600,
  204x51 at 1024x768). 1.0's viewport call (0x4487a0 from 0x45beb0) and frame lines (0x44c260 from 0x45c090) are
  hooked and get 1.1's sizes. 1.0 also passes a raw 20.0 as the mirror's field of view in radians (0x460210, a
  much wider view); 1.1 reads it from the mirror_fov setting (default 98 degrees, range 25-160, 0x460930). The
  push is edited at translation time to 98 degrees in radians. Checked at all three resolutions: same viewport,
  same projection (2.30074) and the same picture as 1.1.
- Crash after about 7 races (at race start or End Race): nothing the game released was ever freed, about 30 MB of
  guest heap per race, and the heap started at 0x20000000 with the main thread's stack at 0x2ff00000-0x30000000
  inside it. Race 7 grew the heap into the stack, overwrote return addresses and the game jumped to 0 (headless:
  `[boot] returned ... RA=0x0`, every version, any renderer). Fixed:
  - the heap starts at 0x30000000, above the stack (shim.c);
  - released surfaces are collected at each new primary surface (screen change): pixel memory, GPU textures and
    targets, rasterizer caches, COM id, texture handle (shim_dx.c surf_gc, gpu.c gpu_surf_free, raster.c
    raster_surf_free). Kept: referenced surfaces, their attachments, the current render target; the previous primary's
    flip chain is freed even though the game never releases it (lost after a mode change, as in DirectDraw);
  - the COM id table grows (was 4096 entries, unchecked) and reuses collected ids; texture handles are reused;
  - the heap is best-fit with merged free blocks and gives back its top (the community build's 32 MB block per race
    was carved up by small allocations under first-fit);
  - CloseHandle frees events (one leaked per race, 63 at most).
  20 start/End Race cycles on each version: no crash, heap flat at 25-30 MB (community 57-89 MB).

## Ghost car and the race clock at SYNC/MAX (2026-12-10)

The ghost car (Time Trial, Ghost NORM/BEST) is not recorded separately: at the end of a lap 0x4274e0 copies the
player car's frames out of the replay ring (one frame every 6 steps, 0x426670 = counter / 6 mod frames) into the
ghost, 60 bytes a sample (.gcf: 460-byte header, sample count at 0x1c8, position at +6, velocity at +0x12). The
ghost car (vtable 0x4c7998) plays it back in 0x427c90 by the step counter [0x508774]: sample (counter - lap start) /
6, interpolated by (counter % 6) / 6 through the replay code 0x432420. So the ghost runs on the race clock.

With per-frame physics the race clock fell behind the cars: 0x422740 counts the 16 ms steps due by its own clock,
but returns at most 2 and resyncs (drops the rest) after a frame longer than ~32 ms, while the variable steps
simulate the whole frame (up to 64 ms). Every stutter put the physics ahead of the counter: in a headless run the
counter ran at 50 steps a second instead of 62.5, and the ghost fell 55 units behind where it is at 62. The counter
now advances by the physics time (camera.c, vs_acc), within one step of it; 0x422740's count is not used at
SYNC/MAX. Checked with a Hastings Time Trial ghost: the distance between ghost and car now follows the 62 run.
Recordings made at SYNC/MAX before the fix have their samples up to ~7% unevenly spaced in time (stored velocity vs
movement 0.955-1.067 instead of 1.000); they play back slightly unevenly but stay on their path.

The lap time in ticks had a second problem: the lap function (1.0 0x43d110) converts the lap's seconds (counter *
0.016) to ticks with the 62.5 at 0x4c84b0, which was in the per-frame physics' list of step constants and so was the
frame rate during the step in which the lap ended. Laps counted 1.4-3x too many ticks: 0x40e6e0 keeps a lap as the
ghost only if it has fewer ticks than the kept one (so only the first lap was kept) and cuts it from the replay at
counter - ticks (before the lap: the standing start or a previous race). That constant is only used there and is out
of the list now (also 1.1 0x4c94d8, 1.1c 0x4c9830). Ghost files saved at SYNC/MAX before this (one has 19167 ticks,
the 2400-sample maximum) hold the wrong stretch and are best deleted.

The ghost also stuttered at SYNC/MAX: its pose follows the counter, which moves in whole 16 ms steps, so it stood
still on most frames (81% in a headless run at ~600 fps) and jumped on the others. camera.c hooks the blend call
(1.0 0x427b10, 1.1 0x427d10, 1.1c 0x427db0: this = ghost, current sample, next sample, blend) and moves the blend to
the physics time at the end of the frame (counter + the part of a step not yet counted): now it moves every frame,
at the same average speed.

Recording at SYNC/MAX was also uneven: the replay (and the ghost cut from it) records the cars when the counter
reaches a multiple of 6, which in the original is the state after step 6j, at (6j + 1) * 16 ms. With one step per
frame that happened at the end of whichever frame crossed it, up to a frame late, so the stored samples were up to
~10% off their 96 ms spacing and the ghost surged and sagged. steps_post now splits a frame that contains such a time
into two steps there (a frame ending within 0.25 ms of it ends on it, the difference carried to the next frame), and
during a step the counter is the 16 ms step it finishes in (end / 16 ms - 1; the original's step k ends at (k + 1) *
16 ms). The step length is set per step (phys_post). Checked: every sample at exactly its time, at MAX and SYNC.

## Paint Kit Export and Import (2026-12-10)

Quick Race > Paint > Export writes the paint job to one fixed file, Config\paint\paint.tga (1.0 0x4b6800:
"%spaint\paint.tga", TGA writer 0x4b9c70), and Import reads it back (0x4b6920, reader 0x4b9e10). The original says
nothing when they work; only a failure shows a dialog (0x472f00: title, text), and a missing file is reported as
"Must be 24-bit Targa file". Export failed outright when Config\paint did not exist. runtime/paintkit.c hooks both
(1.1 0x4b6d40 / 0x4b6e60 / dialog 0x4734e0, 1.1c 0x4b7030 / 0x4b7150 / 0x473d60): during Export, CreateFileA
creating a file makes its missing folder (shim_create_dirs), and when neither showed a dialog, a dialog with the
file's path is shown.

## Draw distance and level of detail (2026-12-10)

0x45fbf0 (1.0; 1.1 0x45fac0, 1.1c 0x460650) reads options.cfg through the float reader 0x46ae70 (1.1 0x46b3d0,
1.1c 0x46bdf0): draw_distance v gives the far plane 300 + 1700 v ([0x53c9bc]; 0x4488b0 projection and far culling,
0x467af0), detail_level v the scenery LOD factor 2 - v ([0x53c9c4]; 0x467ae0 squares it, 0x467b10 compares distance^2
* factor^2 with each LOD node's range) and a quality level 0-3 ([0x53c9c8]: > 0.75 is 0, the best). Opponent cars pick
their model from a per-car distance table (car + 0x288) times [0x4d11d4] (1.0; 1.1 0x4d2174, 1.1c 0x4d3174), which only
a developer key changes (0x40d650). runtime/lod.c hooks the reader. Every slider step below full is left as in the original; at the full slider
(v >= 0.999, values above 1.0 count as full) the far plane is 4 x 2000 and both LOD factors are 1/4. The game's vertex
fog follows the far plane. 0x467b10 draws a scenery node when its range [B, A) holds (d^2 + c) * F^2, F the factor and c
a constant set by 0x467ad0 (c = 2^2 = 4, [0x4dd0cc]; 1.1 0x467590/[0x4ddfc8], 1.1c 0x468020/[0x4df6f0]). The nearest
pieces (the road under the car) have B = c, so with F = 1/4 they were never drawn: c is divided by F^2 as well, which
keeps the value at c near the camera. Only the setup's own reads are changed (return address inside 0x45fbf0): the
Options menu reads the same keys through the same reader (0x47bbf0, 0x47cbc0, 0x47d9d0) and saves what it shows, so a
first version that changed every read made detail_level creep towards 2 in options.cfg. runtime/rt.c had room for 16
hooks and silently dropped the rest: the two new ones pushed out the Custom resolution's set_mode and the Options save
hooks (the race ran at 512x384 in a corner of the window). It now holds 64 and stops with a message when full.
Trees, lampposts and other billboards (type-4 nodes, queued by 0x467b10 and drawn by 0x467790; 1.1 0x467250, 1.1c
0x467cd0) have their own range: distance^2 < 90000 (300 units, [0x4dd0d4]; 1.1 [0x4ddfd0], 1.1c [0x4df6f8]), set by
0x467af0 (1.1 0x4675b0, 1.1c 0x468040) and independent of both sliders. At the full Draw Distance slider it is 1200
units: on Dundas ~9-12 billboards per frame become ~120-140.
A car's model levels (car + 0x288, 12 bytes each: distance, wheels' detail 0/1/-1, reflective-pass flag; 8 levels at
10, 15, 20, 60, 80, 100, 200, 1000 for every car) are chosen by 0x463eb0 (1.1 0x464410, 1.1c 0x464f00, through the car's
vtable) from distance x [0x4d11d4]. The reflective pass (specular 2: 0x44f7d0 redraws the model's meshes flagged
reflective, +0x10, with the environment texture) only shows on the detailed models: forcing the flag on the farther
levels draws the pass but finds no reflective meshes (counted: same number of env meshes per frame). So at the full
Detail Level slider the cars' factor is 1/16 instead of 1/4: the detailed models, and the reflections, reach 320 units
(on Dundas at the start all 8 cars keep their reflective mesh while they spread out; ~+1100 triangles per frame).
Headless on Kenyon at 1280x800: ~2800 -> ~3800 triangles per frame, frame rate within noise.
Reflection flicker (fixed 2026-12-11): the car draw 0x463fe0 turns on the reflective pass ([0x4d9fe0] via 0x44f7c0)
when the level's flag (+8) is set, levels 0-2 only (the level 4 model has a reflective mesh but its flag is 0).
0x44f7d0 then redraws the reflective meshes with opacity 1 - 0.05 (d - [0x509ed0]) (constant 0x4c8a60; 1.1 0x4c9a88,
1.1c 0x4c9de0, one user each). 0x455a20 turns opacity x 255 into the vertex alpha byte through _ftol, so a negative
value wraps (-1 -> 255). At the original factor levels 0-2 end at 20 units, where the opacity reaches 0. With the
cars' factor 1/16 they reach 320 units and the alpha was a sawtooth: rising over 20 units as a car came closer, then
dropping to 0. runtime/lod.c sets the constant to -0.05/16 at the full slider (-0.05 otherwise).

## Options > Game tab, spoilers in Quick Race (2026-12-11)

The Options dialog (1.0 0x47b4e0; 1.1 0x47bac0, 1.1c 0x47bf00) is one array of 56-byte control records passed to the
dialog runner (1.0 0x472b30 / 0x473110 / 0x473990; its argument is {title, background "main_t.stp", -2, records, 0}).
The factory 0x472130 (jump table 0x472ac8 on type - 1) makes the controls. Tabs are built from two record kinds:
type 1 begins (+4 = 0) or ends (+4 = 1) a group. Begin writes the dialog's next group bit (1, 2, 4, ... in record
order, field +0x44c of the dialog) to *(+0x20), and every control made until the end carries that bit (+0x224). A tab
is a radio (type 0xc, ctor 0x476050) with +0x10 = -1, which makes its value (+0x1c) a pointer read when the radio is
made. Its value is the group's bit, its variable (+0x20) the dialog's tab variable, saved as options_menu. The radio's
update (0x4760f0) shows the group (0x472d20) whose bit the variable holds and hides it (0x472cf0) otherwise. The
original groups each hold one page control (type 0x17, +0x20 the page object); the Hacks tab's radio is itself in a
group (0x560bb4) that 0x4800f0 hides when hacks are off. Tab row: lower y 0x58 at x 0x21, 0xad, 0x139, 0x1c5; Hacks
on the upper row, y 0x46, x 0x17f (half a tab across).
runtime/gameopts.c hooks the runner (lift.py hooked; only the call that returns into the Options dialog) and copies
the array with a group of plain controls added (title, style 0xb like Driving Aids' at 0x28,0x82; label; OFF/ON
cycler at 0x104,0x98) plus a GAME tab at x 0xf3 on the upper row. Group and tab go before the first lower-row tab, so
the lower row is still drawn over the upper one, as with Hacks. Our group gets the next bit after the game's own.
The spoiler: the race car constructor (1.0 0x463920; 1.1 0x463e80, 1.1c 0x464970; also reached from the ghost's
0x466840) passes "load spoiler" as the third argument of the model loader (1.0 0x465e20; 1.1 0x466380, 1.1c
0x466e70), the only code that loads %ss.mod. It is set for 'RACA' (AI) when [WorldGameOptions + 0x20] >= 4, and for
'RACP' (player) when that is >= 3 and the setup's +0x188 is below -0.6. WorldGameOptions is 0x53b17c (1.1 0x53c544,
1.1c 0x53eb44, accessor 0x45c2c0); +0x10 is the race type (Sprint, Short, Long, Enduro = 0..3; Amateur, Club, Pro,
GT = 4..7 are the career's). Seen: Quick Race type 1 (level 2 in 1.0/1.1, 0 in 1.1c); career event and career
Testing type 4, level 3. The loader's argument becomes the setting when the type is below 4. VIPER_GAMEOPTS_DEBUG=1
logs each car's decision. Checked in all three versions: the tab, the save, Quick Race ON/OFF (screenshots), and a
career race in 1.0 and 1.1c (the 1.1 test folder has no career).
Default changed to ON (the user: more coherent with the tuned cars of Quick Race); until chosen in the menu nothing is written to recomp.cfg.

## New AI behaviour: the AI's lift before the finish line (2026-12-11)

Pacing (1.0 0x429240, 1.1 0x429440, 1.1c 0x429720; called from the AI update 0x42a200 every 16th step when
`([+0xf40] & 0xf) == 0`; same field offsets in all three): when faster than 22.22 m/s, [+0xf30] == 0 and lap
[+0xf34] != 0,
- A = lap clock (*[+0x1038]) - expected time at the position (path point times +0x38, interpolated by 0x428370) x
  [+0x1030] (target / the path's own lap time [+0x1044]); stored in [+0x1034];
- B = target lap time [+0x1024] - lap clock;
- s = clamp(5 (-A/B - (A - previous A)), 0, 1) in [+0x1020]; 0 when B < 0 or within 3 points of either end;
- throttle cap [+0x103c] = 1 - 0.4 s (0.6 when s > 1), applied in 0x428b40: throttle = min(cap, throttle x
  driver +0x1c). Labels in 0x42a200: s in [0.05, 0.5) "laptime slowdown", >= 0.5 "VerySlow".
A lead (A < 0) is divided by the time left to the target, so as B falls to 0 near the line the same lead caps the
throttle harder: the lift before the line. Lap target (0x429de0, on lap change): [+0x1040] = track data +0x10 on lap
0, then 0; plus a random +/- [+0x102c]; [+0x1024] = that + [+0x1028].

AI Skill: [0x4f0b30] picks one of 8 driver sets (0 Easy, 1 Normal, 2 Hard, 3-7 career); a car's driver is
[0x503d40 + 4 car] % 7, its record [0x4d4008] vtable[1](set, driver). Record: +0x98 + 24 x track index (track =
[0x53a430] + 8 x reversed) the target lap time ([+0x1028]; <= 0: the path's own), +0xa4 its variation, +0xa0 into
[+0xf50], +0x1c a throttle factor (2.4-2.5), +0x2c (> 100) and +0x30 (> 1) change the car setup in career sets only
(0x41a2a0: setup +8, and x setup +0x150/+0x154), +0x24 rises with the set (0.99 Easy - 1.27). Opponent liveries per
set: easy/medium/hard/career1-4.res. Track order in race.bin 0x4d05d0 (dundas, kenyon, uptown, nfield, hastings,
heaven, limbo, bemidji: Bemidji is track index 7); Quick Race's selector order from Dundas: +3 right = Bemidji.
Path points (0x44 bytes, base [[+0x1054]+0x14], count [+0x1058]): +4/+8/+0xc position, +0x18 speed (m/s), +0x20
segment length, +0x24 distance, +0x38 time.

runtime/ai.c hooks the pacing (lift.py hooked). ON: for the call the target is raised by a lap ([+0x1028]) and the
clock pointer is swapped for a copy minus the lead carried over the line; at each line crossing the time left to the
lap's target is added to the carried lead (never below 0). So the divisor is the time left plus a lap (no spike) and
the race keeps to the target lap times. The last lap is paced too: unpaced, Easy drove it at Hard's pace.
Measured (1.0, silent, 8 laps of Bemidji; laps 2-7 against the targets): Hard original -0.2..+0.7 s, cap < 0.9 in
~10 % of samples in the last 10 s of a lap and 0.5 % elsewhere; ON -1.4..+0.5 s, cap < 0.9 in <= 0.3 % everywhere.
Easy original +0.3..+2.2 s, ON -1.4..-0.3 s; on Easy the cap is ~0.92 all lap in both (that is how Easy is slow),
no spike at Bemidji's line. Without the carry-over ON was 2.5-3.6 s a lap faster on Easy. Dundas has a real corner
just before the line (the path's speed 60 -> 41 m/s); Bemidji does not. VIPER_AI_DEBUG=1 logs each call (and dumps
the driver records, 1.0), VIPER_AI_PATH=1 with it dumps the path's points.

## New AI behaviour: the dodge from a car alongside (2026-12-11)

Labels table 0x4d5268 (pointers, used by the AI's debug state 0x429020): laptime slowdown, meccaZERO, fouroff, begin,
bump, freeze, aftershock, hiatus, enter_hot, MPH, cold_apex, check_brake, water_cut, offground_cut, panic_brake,
VerySlow, CONTACT, lat would, latslam r, latslam l, squeezebrake, lonslam, edgebrake, CONTACT-FLIP.
Proximity (1.0 0x42adb0 / 1.1 0x42afc0 / 1.1c 0x42b290, identical) checks a nearby car (pair record, car ids at
+0/+2; 0x41b050 tells the human player) and through 0x42b320 / 0x42b530 / 0x42b800 records the threat: [+0xef4] = 1,
[+0xedc] lateral offset, [+0xee0] lateral closing speed, [+0xee4] longitudinal offset, [+0xee8], [+0xeec]; [+0xef5]
when it is on both sides ("squeeze"). The dodge, 1.0 0x42b570 / 1.1 0x42b780 / 1.1c 0x42ba50 (thiscall, float
*throttle, float *steer, ret 8; called from the steering 0x42b7b0): squeeze: throttle <= 0.8, bias x 0.96; near the
edge and moving out ([+0xf18] lateral position, [+0xf14] half width, within 1.62): "edgebrake", throttle 0.6, bias
x 0.97; threat beside and closing: "latslam", bias [+0xef0] += -/+0.0029 x k, k = 0.5 + 0.735 (|closing| - 0.95)
clamped 0.5..4, no limit; near but not closing: "lat would", the bias held; no threat: bias x 0.992. The bias is
added to the steering. Positive bias moves the car toward positive [+0xf18] (66 of 66 samples).
Measured (1.0, Easy, lap 1, AI against AI): bias above 0.1 in 39 % of the logged samples, up to 0.58-0.69; on Hard
at Bemidji no threat at all in 7000 frames (single file), in all three versions.
runtime/ai.c ON: growth x 0.35, held bias x 0.98 instead, |bias| <= 0.12, scaled down to 0 within 3 m of the edge
it moves toward; the steering corrected by the difference. Same race ON: max 0.12, above 0.1 in 13 %.
VIPER_AI_DODGE=1 logs the calls with a threat or a bias (=2 also every 256th call).

## Brighter Cars: the cars' lighting ramp (2026-12-11)

Shading (options.cfg `lighting`, checkbox at 0xfa,0x122 on the Graphics page; the game itself writes it back as
"ye"/"n") is render flag 1 ([0x509b30], set/clear 0x4513a0/0x451610, read 0x451890), which calls 0x455a60 -> [0x50d0a8]
and 0x455c80, which picks the vertex colour routines ([0x4db744]/[0x4db748]). Off: 0x455d90, every vertex 0xffffff.
On (plain sun: 0x456230; variants with specular 0x4563e0/0x4569c0/0x456d00/0x457090, point lights 0x455330):
colour = ramp[[0x50d0d4] + int(N . L')], L' the sun vector x 255 (0x454d00 -> 0x50d0dc..e4), [0x50d0d4] = 0x80.
Ramp 0x50c890 (512 entries) built by 0x455bd0(scale): grey(min(i, 255) x scale), scale always 1.0 (callers
0x454920, 0x455a90). So facing the sun 100 %, side-on 50 %, 120 degrees or more away 0 %. Same in 1.1 (builder
0x455f10, ramp 0x50dbd8) and 1.1c (0x456c60, 0x5101d8).
runtime/carlight.c hooks the builder (lift.py hooked) and with Brighter Cars on rewrites the ramp as
grey((0.35 x 255 + 0.65 x min(i, 255)) x scale); also at once when the setting changes. Checkbox type 0xb at
0x3c,0x136, style 7 (label in the record), saved as bright_cars on|off once chosen. Measured on the player's car
from behind (1.0, at the start of a race): mean brightness 71 original, 94 Brighter Cars, 114 Shading off.
Note: editing `lighting` in options.cfg did not turn Shading on in a test run; toggling the checkbox does.
VIPER_CARLIGHT_DEBUG=1 logs each ramp build.

## Multiplayer (2026-12-14)

Main menu code 1 -> 0x40a570 -> 0x40a230 loop; 0x49aea0 makes 8 events and calls TAPI lineInitialize, and returns
false (no Multiplayer screen at all) unless it succeeds: lineInitialize now succeeds with 0 line devices (as on a
PC without a modem). Winsock: runtime/net.c replaces the "no network" stubs (WSAStartup returned 10091). The game
(1.0 0x4a7320) makes socket(AF_INET, SOCK_DGRAM), binds INADDR_ANY:2001, SO_BROADCAST (0xffff/0x20), FIONBIO
(0x8004667e), and polls recvfrom (0x2733 = WSAEWOULDBLOCK) from the UI and race loops: nothing blocks. IPX
(0x4a78b0: socket(6, 2, 1000), getsockopt 0x3e8/0x4007) fails with WSAEAFNOSUPPORT. gethostname + gethostbyname give
the address shown at the top right in 1.1/1.1c (this machine's name resolves to its LAN address, not 127.x). A host
announces with 68-byte broadcasts to 255.255.255.255:2001 and sends to its own address (it is also a player). Find
(inet_addr, else WSAAsyncGetHostByName -> window message) sends 8 bytes to the host, which answers with its 68-byte
description; the dialog then says Request Succeeded and stays until closed, the game is listed under Local Games,
Connect joins. Then each player picks a car and clicks Race (host: Close Entry first). Tested with two copies on one
machine (VIPER_NET_BIND 127.0.0.1 / 127.0.0.2, VIPER_SCRIPT_MS timelines): lobby, car choice, a race on Silverdale
with both cars on both screens and the race clocks within 0.1 s; no disconnects. The DIRECT tab (serial) shows no
devices; MODEM stays unavailable (the other TAPI calls fail). Windows build links ws2_32.
Versions: a 1.0 host is listed as Older Version by 1.1 and 1.1c, and joining ends in Lost Connection / Version
Mismatch (the game's own check). A 1.1 host and a 1.1c player reach the lobby together (race not tried).
ViperRecomp version check (net.c): sendto appends a trailer (version text, its length byte, "VRN1"); recvfrom strips
it and drops a datagram without it or with another version, shows a two-line notice at the top of the screen for
10 s (sdl.c net_notice_draw, over menus and races) and answers the sender once a second with a trailer-only datagram
(never answered, so the other side shows the notice too). The game version value (1.0: 38 at 0x4cb2a4, sent as one
byte, and in the 0x1001 connect request) was not used for this: one byte, and it also feeds the packet codec table at
0x4e5410. The version comes from tools/version.sh (newest release in CHANGELOG.md, "-dev.<commit>" while Unreleased
has entries), make passes it to net.c only (build/version.stamp), tools/appimage.sh passes it into the container.
Tested: same version joins and races; 0.2.0 vs 0.2.1-dev: the host is not listed, Find says Host Did Not Respond,
both screens show the notice.
Frame rate: a multiplayer race is game mode 1 like a normal race, so SYNC/MAX ran variable steps there, and the
games disagreed: host at 62, client at MAX, the host saw the client's car crawl (0.2 m/s) while it drove 4.4 m/s on
its own screen, cars jumped by metres (user report: all cars bounce and slide). With fixed 16 ms steps
(VIPER_VARSTEP=0) both screens agree on every car's speed at 62/MAX and MAX/MAX. Now camera_varstep() is off while
the game has a socket open (net_active(): the Multiplayer screen opens it, Back closes it). Measured (VIPER_MP_DEBUG
positions, 50 ms resampling): 62/MAX and MAX/62 cars at the same speed on both screens, acceleration spikes as at
62/62 (the original's corrections: about 7 a second at 62/62, 15-20 cm). Single-player at MAX still one step per
frame. VIPER_CMD_FILE (sdl.c) took clicks for a live host while a player joined from another PC.
