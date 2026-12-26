<h1 align="center">
  <img src="assets/readme/racit-wordmark.svg" alt="RACiT" width="420">
</h1>

<h3 align="center"><a href="https://discord.gg/FPPTdnsBR">Join the discord for updates!</a></h3>

<p align="center">
  <img src="assets/readme/Racitim1.jpg" alt="Two armored characters inside a gold circular frame against a green and gold background." width="360">
</p>

## About

RACiT is Recomped A Crack in Time.

RACiT is a project to bring **Ratchet & Clank: A Crack in Time** (the greatest game ever made) to Windows and Android through static recompilation. It takes the original PS3 code and converts it to native C/C++, using ps3recomp.

The Windows launcher plays four games, each from your own copy:

| Game | Discs and releases | Build in 1.6.1 |
| --- | --- | --- |
| A Crack in Time | USA `BCUS98124`, Europe `BCES00511` | v139 |
| Into the Nexus | USA `BCUS99245` | v112 |
| Tools of Destruction | USA `BCUS98127` | 9 |
| Quest for Booty | USA PlayStation Store `NPUA80145`, Europe `BCES00301` | 4 |

The Android target is ARM64. There is also a Linux build for debugging (Linux build not yet public)

## Features

- Vulkan-based RSX renderer
- DualSense (PS5 controller) speaker and trigger mod integrated
- General controller support for most windows compatible controllers.
- Mouse and keyboard controls (bindable in the launcher)
- Added toggles for enhanced internal resolution and graphics settings
- Photo mode (a mod in the launcher): free camera, lens, filters, frames and PNG pictures, in all four games
- Mods made with [LunaSDK](https://github.com/VELD-Dev/LunaSDK) for RPCS3, in A Crack in Time (first version, see [LunaSDK mods](#lunasdk-mods))
- Updates for all four games from inside the launcher

## New in 1.6.1

- **A Crack in Time** (Windows): fixed a freeze where the frame rate dropped to about 4 fps and stayed there. Less processor work per frame, and fewer stutters when something new appears on screen. The other three games are the same as in 1.6.
- **Android 0.6.1**: a speed update for A Crack in Time, mostly for large fights. From 0.5 on, the app offers new versions itself.

## New in 1.6

- **A Crack in Time**: runs LunaSDK mods from their original files. Fixed a rare freeze of a few seconds, levels that froze while loading because a copied game file was damaged, and GrummelNet's missing weapon level-up voice in space sectors.
- **Into the Nexus**: faster on slower processors, a freeze of about 6 seconds fixed, and the launcher's cheat menu works.
- **Tools of Destruction**: fixed a freeze on 3-core PCs, holes in the sound below 60 fps and a hang when full screen lost focus. Button pictures follow your controller, keyboard and mouse work as in A Crack in Time, and the frame rate limit goes up to 120.
- **Quest for Booty**: faster heavy fights on four cores, far fewer objects popping in and out, new graphics options, and keyboard and mouse.
- **Launcher**: Discord status shows the game and the place you are in, and updates bring every game's newest build.

The full list is on the [releases page](https://github.com/HighDrexler/RACiT/releases).

## Updating

The launcher looks for a new release when it opens and asks before it downloads and installs anything. One update brings the new builds of all four games. Your saves are backed up first, and your saves, settings, games and mods stay as they are. Coming from 1.4 or older, the launcher offers the update a second time to put in the games the old launcher did not know: accept that too.

## LunaSDK mods

A Crack in Time (USA disc, Windows) runs mods made with [LunaSDK](https://github.com/VELD-Dev/LunaSDK) for RPCS3 from their original `.sprx` files. In the launcher, open **More > Mods**, install the mod's folder or `.zip`, and turn it on. The mods it needs are turned on with it.

This is a first version, and only a small test mod has been run in the game so far. These do not work yet: changes to the game's menus, mods with fixed addresses of another game version, and most of LunaSDK's named game variables. A mod that fails is stopped, and `data\log.txt` says why. The European disc does not run them.

## What you'll need

Game data isn't included. You'll need your own decrypted dump of each game you want to play (the table above lists the versions). For A Crack in Time that is the **North American disc version (`BCUS98124`)** or the European one (`BCES00511`), including:
 !!A LEGALLY DUMPED VERSION OF RATCHET AND CLANK FUTURE: A CRACK IN TIME (NO ASSESTS ARE OR WILL EVER BE INCLUDED WITH THIS PROJECT)!!

- `EBOOT.ELF`
- `USRDIR`

-  After downloading the launcher, extract and run the .exe, which will take you through the setup process, which is importing your .iso directly or directing the launcher to your PS3GAME folder.
 The game will also check for a decrypted EBOOT.elf, if your dumps .elf is showing as encrypted, the easier way to fix is with RPSC3.

## Current status

This is a work in progress.

RACiT is an unofficial project and is not affiliated with Sony, Insomniac Games, or the game's rights holders.
Saves are currently not transferable between windows and android. Feature will be added in the future to sync saves between devices

As of 11/18 Android and MacOS versions are available, along with a windows build for Into The Nexus.

As of 12/12, ToD is also available as a forked version of TeRo17's recompilation project.

As of 12/17, Quest for Booty is available on Windows too: RACiT's own port, using code from TeRo17's Tools of Destruction Recompiled.

As of 12/23, the Android app plays all four games (0.5 and later). Its source is on the `main-android` branch.

## Settings

The launcher's Settings screen and the in-game menu have the same settings, except Game build (the launcher picks the program before the game starts) the graphics preset (a shortcut in the menu for settings that are in both) and the two Into the Nexus settings. To open the in-game menu, press **F1** (or **Esc** when keyboard and mouse play is off), or **L3+R3** on a controller. On Android, hold Select. Changes made in either place are saved to the same `settings.txt`, so the other one sees them too. Each setting is a `NAME=value` line in that file if you'd rather edit it by hand. The names are in the tables below.

### Display

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Display mode | `RACACIT_DISPLAY_MODE` | Windowed | Windowed, borderless fullscreen or exclusive fullscreen. On 144 or 165 Hz monitors exclusive fullscreen switches the display to 120 Hz so every frame shows for the same time. F11 or Alt+Enter toggles fullscreen. |
| Window size | `RACACIT_WINDOW_SIZE` | Default | Starting window size, from 1280x720 to 3840x2160. |
| VSync | `RACACIT_PRESENT_MODE` | Off (no tearing) | Off without tearing (`mailbox`), on (`fifo`), or off with tearing allowed (`immediate`, lowest latency). |
| Aspect ratio | `RACACIT_ASPECT` | 16:9 | Keep 16:9 with black bars, or stretch to fill the window. |
| Field of view | `RACACIT_FOV` | 100% | 75% to 150% of the game's own field of view. |
| Camera distance | `RACACIT_CAM_DIST` | 100% | 50% to 200% of the game's camera distance. |

### Graphics

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Graphics preset | (sets the ones below) | | In the in-game menu, sets resolution, filtering and texture quality together. Changing any of them shows Custom. |
| Internal resolution | `RACACIT_RES_SCALE` | 1x (960x704, as on the PS3) | 0.5x to 4x. Higher is sharper and costs GPU time. |
| Upscaling | `RACACIT_UPSCALE` | Bilinear | How the image is scaled to the window: bilinear, sharp (bicubic plus sharpening) or nearest (pixelated). |
| Sharpness | `RACACIT_SHARPNESS` | 50% | Sharpening strength, 0 to 10 (0% to 100%). |
| Brightness | `RACACIT_BRIGHTNESS` | Default (0) | -5 to +5. |
| Bloom | `RACACIT_BLOOM` | On | The glow around bright things, `on` or `off`. Changes right away from the F1 menu. |
| Anti-aliasing (MSAA) | `RACACIT_MSAA` | On | Smooths jagged edges the way the PS3 does: the game draws its scene with two samples a pixel and averages them. `on` or `off`. Costs GPU time (the scene is drawn at twice the width). Changes right away from the F1 menu. A Crack in Time only for now. |
| Texture quality | `RACACIT_TEX_QUALITY` | High (original) | Medium and low use smaller textures, for GPUs low on memory. Takes effect after a restart. |
| Anisotropic filtering | `RACACIT_ANISO` | Off | 2x to 16x, sharper textures at an angle. |
| Trilinear filtering | `RACACIT_TRILINEAR` | Off | Smoother blending between texture sizes. |

### Performance

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Frame pacing | `RACACIT_PRESENT_PACE` | On on Windows, off elsewhere | Holds each finished frame for a moment so frames reach the screen evenly at 60 Hz, which helps when the frame rate is steady but motion looks jumpy. On Windows it's on by default: without it, frames at a steady 60 fps arrive unevenly and motion judders, and it costs no measurable frame rate there. On macOS, Linux and Android it's off by default, because it can cost frame rate when the GPU side is busy (update 1.20 on some Macs drops from about 60 to about 34 with it on); if motion stutters at a steady frame rate there, try turning it on. A notice points at it once if the frame rate stays uneven with it off. `0` is off, `1` is on. |
| Frame rate | `RACACIT_FPS_CAP` | 60 fps | The game's frame limiter. 60 is the normal game. `30` is a steady 30 fps for PCs that can't hold 60 (USA disc and update 1.20), with game speed and sound unchanged. See Advanced below for going above 60. |
| CPU usage | `RACACIT_CPU_MODE` | Efficient | Maximum keeps worker threads spinning on every core instead of sleeping. Can help on some CPUs, uses more power and heat. |
| Game build | `RACACIT_GAME_BUILD` | Automatic | Windows only. Which program Play starts: the standard one (AVX2 processors) or the one for older processors. Automatic picks by your CPU. |
| Frame rate (Into the Nexus) | `NEXUS_FPS` | 60 fps | Into the Nexus only. `30` is the game's own 30 fps mode, as on the PS3. |

### Controller

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Bumpers and triggers | `RACACIT_SWAP_SHOULDERS` | As on the PS3 | Swaps L1/R1 with L2/R2. |
| Fire button | `RACACIT_DS_SWAP` | R2 / RT | Fire with R2 (R1 and R2 swapped), or `0` for R1 as on the PS3. |
| Rumble | `RACACIT_DS_RUMBLE` | 100% | Rumble strength, 0 (off) to 100. |
| Adaptive triggers | `RACACIT_DS_TRIGGERS` | On | DualSense trigger resistance. |
| Trigger strength | `RACACIT_DS_TRIG_STR` | 100% | 10% to 100%. |

Buttons can be remapped in the launcher (`RACACIT_PAD_<BUTTON>` lines).

### DualSense controller

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Controller speaker | `RACACIT_DS_SPEAKER` | On | Routes the game's controller audio to the DualSense speaker. |
| Speaker volume | `RACACIT_DS_SPK_VOL` | 49% | 0 to 100. |
| Haptic feedback | `RACACIT_DS_HAPTICS` | On | DualSense haptics. Off uses the plain rumble motors. |
| Haptic strength | `RACACIT_DS_HAPTIC_VOL` | 50% | 0 to 100. |
| Light bar | `RACACIT_DS_LIGHT` | On | Off turns the DualSense light bar off. |
| Motion sensors | `RACACIT_DS_MOTION` | On | Sends the DualSense motion sensors to the game as the PS3 controller's tilt. Off reads as a controller at rest. |

### Keyboard and mouse

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Play with keyboard and mouse | `RACACIT_KBM` | On | Keyboard and mouse controls. Keys are bindable in the launcher (`RACACIT_BIND_<BUTTON>` lines). |
| Mouse sensitivity | `RACACIT_MOUSE_SENS` | 100% | 25% to 400%. |
| Invert mouse Y | `RACACIT_MOUSE_INVERT_Y` | Off | |

### Game

These are on the in-game menu's Game page too. The game reads most of them when it starts, so a change made in the menu says "after restart" until the next start. The save list screen changes at once.

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Language | `RACACIT_LANGUAGE` | English | The disc's own translations: `fr`, `es`, `de`, `it`, `nl`. |
| Logos and notices at boot | `RACACIT_SKIP_INTRO` | Show | Skips the startup logos and notices. |
| PRESS START screen | `RACACIT_SKIP_PRESS_START` | Show | Skips the title screen (with logos skipped). |
| Continue at start | `RACACIT_AUTO_CONTINUE` | Off | Goes straight from launch into your latest save, past the logos and menus. Touch any control before it loads to stay on the main menu. With no save yet it stops at the main menu. |
| START skips movies | `RACACIT_START_SKIPS_MOVIES` | Yes | START skips a movie. |
| Every cutscene skippable | `RACACIT_ALL_CUTSCENES_SKIPPABLE` | Yes | Lets you skip cutscenes the game normally doesn't let you skip. |
| Land anywhere in space | `RACACIT_SPACE_FREE_LANDING` | Yes | Every moon and planet in space can be landed on without waiting for the story to unlock it. Off keeps the original story lock. |
| Tools of Destruction discount | `RACACIT_TOD_DISCOUNT` | On | The game's discount for Tools of Destruction owners: five weapons cheaper at the vendor. |
| Power pack (pre-order bonus) | `RACACIT_POWER_PACK` | On | More health, the CryoMine Glove and an outfit variant. Off takes the health and outfit back from a save as it loads (the glove stays). |
| Cheat menu | `RACACIT_CHEATS` | Off | A Cheats page in the in-game menu (bolts, weapon levels, god mode, travel) in place of Trophies. No skill points or trophies while it's on, and never again in a save a cheat was used in. |
| Save list screen | `RACACIT_SAVE_UI` | On | The port's own list of saves when loading and saving. Off skips the list and the save is picked without asking. |
| Save slot (Into the Nexus) | `NEXUS_SAVE_SLOT` | Slot 1 | Into the Nexus only. Slots 2 to 8 each keep a save of their own. An empty slot starts a New Game. |
| FPS counter | `RACACIT_FPS` | Off | Frame rate, frame time and the 1% and 0.1% lows over the last 10 seconds at the top left, with a graph of them over the last minute. |
| Discord status | `RACACIT_DISCORD` | On | Shows what you're playing in Discord. |
| Clank levels (testing) | `RACACIT_SKIP_CLANK` | Play | Skips the Clank levels. For testing. |

### Photo mode

A photo mode, in all games. Turn on the **Photo Mode** mod on the launcher's Mods page, then open it in play with **F2**, **Select + R3** on a controller, or **Photo mode** in the F1 menu. The world pauses and a panel with five pages opens (Tab or L1/R1 changes page, the arrows or the d-pad change a row, the mouse works too):

- **Camera**: fly freely (WASD or the left stick, Q/E or the triggers for down/up, the mouse with the right button held or the right stick to look; Shift or L3 faster, Ctrl slower), field of view (also the mouse wheel), roll, camera speed and a framing grid. The camera stays within 40 units of where it started.
- **Lens**: exposure, focus blur (tilt-shift or round, with focus distance and width), vignette, chromatic aberration, film grain and sharpening.
- **Filters**: 14 looks (Vivid, Warm, Cool, Cinematic, Vintage, Sepia, Black & white, Noir, Dreamy, Retro, Comic, Infrared, Neon) with strength, contrast, saturation, temperature and tint.
- **Frame**: crop (2.39, 1.85, 4:3, 1:1, 4:5, 9:16), border (thin white, Polaroid, black, film strip, gallery) and a RACiT / date stamp in a corner of your choice.
- **Scene**: pause, slow or run the world, and hide Ratchet.

**P** or **F12** (Square / X on a controller) takes the picture, **H** (Triangle / Y) hides the panel, **R** (R3) puts the camera back, and Esc or F2 (Circle / B) closes photo mode; the game carries on where it was. Pictures are PNG files at the window's resolution, cropped to the frame, without the panel, in a `photos` folder beside the game's `data` folder, named `RACiT_<date>_<time>.png`. Both games hide their own HUD while photo mode is open, and Scene > Ratchet hides the weapon in his hand along with him.

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Photo mode | `RACACIT_PHOTO_MODE` | Off | `1` turns photo mode on. The launcher's Photo Mode mod sets it while the mod is on. |
| Photo folder | `RACACIT_PHOTO_DIR` | `photos` beside `data` | Another folder for the pictures. settings.txt only. |

### Advanced (settings.txt only)

These aren't in the menus and are still experimental.

| Name | What it does |
| --- | --- |
| `RACACIT_FPS_CAP` above 60 | Lets the game run past 60 fps with game speed kept at real time, for example `RACACIT_FPS_CAP=120`. Use it with `RACACIT_VBLANK_HZ` and frame pacing off. Some things may still be tied to 60. |
| `RACACIT_VBLANK_HZ` | The console's refresh rate the game sees, 60 by default. Set it to match a frame cap above 60. |
| `RACACIT_FAST_LOAD` | On by default for the North American disc 1.00 and update 1.20. While a level loads, the loading screen draws as fast as it can (up to 500 times a second) instead of at the frame cap, which made the Zolar Forest load on update 1.20 about 4 s shorter on a Mac. `0` turns it off. |
| `RACACIT_ASYNC_PIPELINES` | How draws wait for a graphics pipeline that is still being built. By default a draw waits for it (up to `RACACIT_PIPE_WAIT_MS`, 250 ms by default); past that, new pipelines skip their draws for half a second. `skip` skips every draw until its pipeline is ready (as in 1.3; things can flash), `wait` always waits. |
| `RACACIT_PIPE_BUILDERS` | How many threads build new graphics pipelines at once, 1 to 8 (default 3). |
| `RACACIT_PIPE_AHEAD` | On by default. While a new graphics pipeline is being built, the game looks through the drawing queued behind it and has the pipelines it will need built side by side, instead of finding them one after another. `0` turns it off. |
| `RACACIT_PRESENT_DIRECT` | On by default. Shows the finished picture straight from the game's own image, one full-screen copy a frame less. The picture is the same. `0` turns it off. |
| `RACACIT_BENCHMARK` | `1` runs a benchmark instead of playing: the game goes straight to the main menu, continues your latest save, strafes left and right for two minutes once the level is up, then quits. The result (average FPS, 1% and 0.1% lows) is in `benchmark.txt` next to `settings.txt` (`RACACIT_BENCHMARK_RESULT` names another file, which the launcher does for each run). It plays from a copy of your saves, so they don't change, and controllers and touch controls do nothing while it runs. The launcher's Benchmark button sets it for one run. |
| `RACACIT_UI_FONT` | A font file (.ttf, .otf or .ttc) for the in-game menu and the FPS counter, for example `RACACIT_UI_FONT=/usr/share/fonts/TTF/Inter.ttf`. Without it the menu uses the system font: Segoe UI on Windows, the system font on macOS, your desktop's sans-serif on Linux, Roboto on Android. Not used on Windows or Android. |
