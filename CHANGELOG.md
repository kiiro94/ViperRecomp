# Changelog

All notable changes to ViperRecomp. Versions follow `MAJOR.MINOR.PATCH`: a minor version adds features or noticeable
changes and a patch version only fixes bugs. 1.0.0 is the first version on par with the original game.

## [Unreleased]

## [1.0.0] - 2026-12-15

Every feature of the original game now works, multiplayer included.

### Multiplayer
- Multiplayer over TCP/IP works, as in the original: host with *Create*, join from Local Games or with *Find* and the
  host's address. The Multiplayer button did nothing before: the game needs the Windows telephony service (for modem
  play) to start even for TCP/IP, and the network calls were stubs. The game's UDP sockets (port 2001) now run on the
  system's, on Linux and Windows, in all three versions. IPX and modem play remain unavailable.
- All players need the same ViperRecomp version: another version's game is not listed or found, and the top of the
  screen names the version the other player runs.
- Players with different Frame rate settings stay in step: multiplayer races use the original 16 ms physics steps at
  SYNC and MAX too. With one step per frame the games disagreed (cars bounced, slid and jumped on the other screens).

## [0.2.1] - 2026-12-14

### Graphics
- New *Brighter Cars* checkbox in Options > Graphics, under Bilinear Filtering (ON by default; OFF is the original).
  With *Shading* on the game lights the cars by their angle to the sun and draws the side away from it black, so
  the cars looked much darker than with Shading off. With ON the darkest panels stay at 35 % brightness and the side
  facing the sun is unchanged. All three versions.

### Fixed
- Other cars' reflections no longer flicker in and out as they come closer (at the full Detail Level slider). The
  game fades a car's reflection out over 20 units, the end of its detailed models in the original; since 0.1.1
  those models reach 320 units, and past 20 units the fade wrapped around, so the reflection faded in and vanished
  every 20 units. The fade now stretches with the models. All three versions.

## [0.2.0] - 2026-12-11

### Options
- New *Game* tab in Options, on the upper row next to Hacks, with *Spoilers in Quick Race* (ON by default; OFF is
  the original). With ON every car in a Quick Race, the ghost included, has the rear spoiler, in all three versions;
  with OFF none has. Career races and testing still show it only once the upgrade is bought. Saved in
  `Config/recomp.cfg`.

### AI
- *New AI behaviour* in Options > Game (ON by default; OFF is the original): the AI cars no longer lift off before
  the finish line at the end of each lap. They are still paced to the same lap times for each AI Skill, so the
  difficulty is unchanged. All three versions, Quick Race and career.
- *New AI behaviour* also tames the AI's swerve away from a car alongside, which in the original grew for as long as
  the other car was there and sent the AI into the wall or the grass. It is now a small move (at most a fifth of the
  original's largest), and never toward the edge of the road.

## [0.1.1] - 2026-12-11

### Graphics
- The full Detail Level and Draw Distance sliders now go beyond the original's maximum, so much less pops in:
  - scenery is drawn, and switches to simpler models, 4 times farther away;
  - trees and lampposts appear at 1200 units instead of 300;
  - opponent cars keep their detailed model, and with it their reflective paint, up to 320 units instead of 20.

  Every lower slider step is unchanged. It costs about a third more triangles.

### Paint Kit
- Export and Import now confirm with a message showing the file: `Config\paint\paint.tga`. The original game gave
  no feedback when they worked, so they looked like they did nothing.
- Export creates the `Config\paint` folder if it's missing, instead of failing with "Error exporting file".

### Fixes
- Ghost car at SYNC/MAX frame rates: the race clock fell behind the cars after every stutter, so the ghost (and the
  lap timer and replays) ran slower than your car. The race clock now advances by exactly the time the physics ran.
  Lap times set at SYNC/MAX in earlier versions could be too short.
- Ghost car at SYNC/MAX: after the first lap, faster laps were no longer kept as the ghost, and the ghost could be
  cut from the wrong part of the replay (the car jumping or flying). The lap time was converted to the game's 16 ms
  ticks with the frame rate instead of 62.5.
- Ghost car at SYNC/MAX: it no longer stutters. It moved only in the game's 16 ms steps, while the cars move every
  frame.
- Ghost car and replays at SYNC/MAX: no more gentle surging back and forth. Their positions were recorded up to a
  frame early or late; now they are recorded at exactly the same moments as at 62. Ghosts recorded before this keep
  the unevenness until you beat them.

## [0.1.0] - 2026-12-10

### Fixes
- Fixed the crash to desktop after about 6–7 races (at race start or End Race).
- Gamepad triggers on separate axes: you can brake and accelerate at the same time; Steam Input on the Steam Deck now
  sees every axis.
- Camera: no more wobble when reversing the steering at high frame rates.
- Widescreen: no white bar when the mouse cursor touches the edge of a menu.
- Version 1.0: the rear-view mirror now has 1.1's size and field of view.

### Performance
- About 50% faster game code.
- GPU renderer at Custom resolutions and fullscreen: the CPU no longer waits for the GPU every frame (Tested on a Steam
  Deck OLED: a stable 90 fps).

## [0.0.1] - 2026-12-09

First version.

- Static recompilation of Viper Racing for Linux (x86-64) and Windows, with an AppImage for Linux.
- Supports the game's version 1.0, Sierra's official 1.1 patch and the community-patched 1.1 (v1.2.5); the version is
  detected at startup.
- Vulkan GPU renderer (default) with 2x/4x/8x MSAA, and a CPU renderer.
- Custom resolutions, including widescreen (hor+), and borderless fullscreen (Alt+Enter); the race view extends
  behind the top HUD strip.
- Frame rate setting (62 / SYNC / MAX) with per-frame physics above 62 fps, and an FPS counter.
- Gamepad support with rumble, and throttle and brake usable together on the triggers; rear-view mirror in every
  camera view; tachometer in the corner of widescreen views.
- Fixes for money and date formatting (career funds and prices).

[Unreleased]: https://github.com/kiiro94/ViperRecomp/compare/v1.0.0...HEAD
[1.0.0]: https://github.com/kiiro94/ViperRecomp/compare/v0.2.1...v1.0.0
[0.2.1]: https://github.com/kiiro94/ViperRecomp/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/kiiro94/ViperRecomp/compare/v0.1.1...v0.2.0
[0.1.1]: https://github.com/kiiro94/ViperRecomp/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/kiiro94/ViperRecomp/compare/v0.0.1...v0.1.0
[0.0.1]: https://github.com/kiiro94/ViperRecomp/releases/tag/v0.0.1
