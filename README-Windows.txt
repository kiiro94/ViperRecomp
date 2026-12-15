Viper Racing - recompiled (Windows 64-bit)
==========================================

This is a native 64-bit rebuild of Viper Racing (1998). It does not need DirectX, compatibility modes or wrappers:
graphics, sound and input go through SDL3 (SDL3.dll, included).

The original game files are NOT included. You need your own copy of Viper Racing, version 1.0 (the original
1998 release), 1.1 (Sierra's official patch, viper11.exe) or the community-patched 1.1 (distributed by Classic Gaming
Network; Options shows "v1.2.5 2016"). The program recognises which one you have; other versions are refused
with a message.


Setup
-----

1. Unzip this folder anywhere, for example C:\Games\ViperRecomp

2. Copy your Viper Racing game folder into it and name it exactly "Viper Racing". The result must look like this:

     ViperRecomp-win64\
       viper.exe
       SDL3.dll
       README.txt
       Viper Racing\
         Data\race.bin
         Config\
         viper.reg
         ...

   The game folder is the installed game directory (the one containing "Data" and "Config"), as installed from the
   original CD.

3. Double-click viper.exe.

   If the game folder is somewhere else, run it from a command prompt with the path:

     viper.exe "D:\Games\Viper Racing"


Playing
-------

- The game opens in a window sized by Options > Graphics > Screen Resolution. Menus use the mouse; default driving keys are the arrow keys, Space resets the car.
- Anti-aliasing: Options > Graphics > Anti-aliasing (OFF / 2X / 4X / 8X). Higher settings smooth edges more. Until
  you pick a value it is 4X with the GPU renderer and OFF with the CPU renderer. With the GPU renderer any setting is
  fine; with the CPU renderer they need more CPU, and 8X is meant for CPUs with 8 or more cores.
- Renderer: Options > Graphics > Renderer, GPU (default) or CPU. GPU uses Vulkan (any graphics card from about
  2016 on, with current drivers). Without Vulkan the game falls back to CPU automatically.
- Custom resolution: Options > Graphics > Screen Resolution > Custom, then type the size in the box next to it
  (click at the end of the text, Backspace, then e.g. 2560x1440, or just 1440 for 4:3). The game runs at 1024 x 768
  and, with the GPU renderer, draws the 3D scenes at your size; menus and the HUD stay as they are. Widescreen sizes
  (up to 32:9) show more of the track at the sides, with the HUD kept in the centre and black bars beside the menus.
  It starts as your screen's size.
- Window size: the window follows Screen Resolution (640 x 480 gives a 640x480 window, Custom the custom size), at
  start and as soon as you change it (a typed Custom size applies on Enter or after a second); shrunk to fit your
  screen if needed. The window cannot be resized by hand.
- With Custom or fullscreen the race view also fills the black bar behind the top HUD.
- Frame rate (Options > Graphics): 62 is the original; SYNC (the default) follows your monitor's refresh rate (vsync); MAX has
  no limit. The game runs at the same speed either way; at SYNC and MAX cars move smoothly at your monitor's rate.
- FPS counter (Options > Graphics): ON shows the frames per second at the top right during races.
- Brighter Cars (Options > Graphics, under Bilinear Filtering): with Shading on, the original draws most of a car at
  half brightness or less. ON (the default) lifts the dark side; OFF is the original.
- Fullscreen: Options > Graphics > Fullscreen, or Alt+Enter at any time. Borderless (the whole monitor at the
  desktop's resolution). In fullscreen the game always renders at your monitor's resolution; Screen Resolution and
  the Custom size only apply in a window.
- Spoilers in Quick Race (Options > Game, the tab next to Hacks): ON (the default) puts the rear spoiler on every car in a
  Quick Race, OFF (as in the original) on none. In a career a car has it only once the upgrade is bought.
- New AI behaviour (Options > Game): ON (the default) stops the AI cars lifting off before the finish line at the end
  of each lap, while they keep the lap times of their AI Skill, and no longer swerve into the wall or the grass when
  you pull alongside them. OFF is the original.
- Multiplayer (TCP/IP on a LAN) works as in the original: Multiplayer > LAN > TCP/IP. The host clicks Create; the
  others see the game under Local Games, or click Find and type the host's address (close the dialog once it says
  Request Succeeded), then select the game and Connect. Allow viper.exe through the Windows firewall when asked
  (UDP port 2001). 1.0 only plays with 1.0; 1.1 and the community 1.1 can join each other. Everyone also needs the same
  ViperRecomp version (the top of the screen says so when another version answers). Frame rate settings
  may differ: multiplayer races always use the original 16 ms physics steps. IPX and modem play are not available.
- Gamepads (Xbox, PlayStation and most others): plug in before starting, then Options > Controls > joystick icon.
  Throttle and brake can be bound to the two triggers (click the field, press the trigger); they work independently,
  so you can brake and accelerate at the same time. The right stick can only be bound in the 1.1 community build
  (1.0 and 1.1 read the left stick and the triggers only).
  Tick "Force Feedback" there for rumble.
- Settings, saves and replays are stored in "Viper Racing\Config", as in the original game.


Options
-------

Options are environment variables. Set them in a command prompt before starting, for example:

    set VIPER_SCALE=1
    viper.exe

  VIPER_SCALE=k         window size, k times the game's mode, instead of following Screen Resolution
  VIPER_NOSOUND=1       no sound
  VIPER_FILTER=0        original blocky textures (no smoothing)
  VIPER_MSAA=4          anti-aliasing for this run only (1, 2, 4 or 8), overriding the Options setting
  VIPER_RENDERER=gpu    renderer for this run only (cpu or gpu), overriding the Options setting
  VIPER_FULLSCREEN=1    fullscreen for this run (0 or 1)
  VIPER_FPS=uncapped    frame rate for this run (62, vsync or uncapped)
  VIPER_VARSTEP=0       at SYNC/MAX, keep the original fixed 16 ms physics steps
  VIPER_RESOLUTION=2560x1440  Custom size for this run only (when Custom is selected)
  VIPER_PROF=1          print the frame rate


Problems
--------

- When started by double-click, messages are written to viper_log.txt (in the folder you started from).
  Started from a command prompt, they are printed there instead.
- The game's own logs are "Viper Racing\log.log" and "Viper Racing\except.log".
- "Game folder not found": the "Viper Racing" folder is missing or misnamed, see Setup step 2.
- Windows SmartScreen may warn because the program is not signed: choose "More info" > "Run anyway".
