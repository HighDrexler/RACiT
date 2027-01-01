<h1 align="center">
  <img src="assets/readme/racit-wordmark.svg" alt="RACiT" width="420">
</h1>

<p align="center"><b>Four Ratchet &amp; Clank PS3 games, recompiled to run natively on Windows and Android.</b></p>

<h3 align="center">
  <a href="https://github.com/HighDrexler/RACiT/releases/latest">Windows</a> &nbsp;·&nbsp;
  <a href="https://github.com/HighDrexler/RACiT/releases/tag/android-v0.6.1">Android</a> &nbsp;·&nbsp;
  <a href="https://discord.gg/wP5GAqymNG">Discord</a> &nbsp;·&nbsp;
  <a href="https://github.com/HighDrexler/RACiT/issues">Report a problem</a>
</h3>

<p align="center">
  <img src="assets/readme/Racitim1.jpg" alt="Two armored characters inside a gold circular frame against a green and gold background." width="360">
</p>

## About

RACiT began as Recomped **A Crack in Time** (the greatest game ever made). One launcher now plays four games: **A Crack in Time**, **Into the Nexus**, **Tools of Destruction** and **Quest for Booty**. Static recompilation turns each game's original PS3 code into native C/C++, using [ps3recomp](https://github.com/sp00nznet/ps3recomp).

**No game files are included, and none ever will be.** You need your own legally dumped copy of each game you want to play.

RACiT is an unofficial project and is not affiliated with Sony, Insomniac Games, or the games' rights holders.

## Status

**All four games can be played from start to finish on Windows and Android.** RACiT is still a work in progress, so expect some problems. As of Windows 1.6.1 and Android 0.6.1:

| Game | Copy you need | Windows | Android |
| --- | --- | --- | --- |
| **A Crack in Time** | USA disc `BCUS98124`<br>Europe disc `BCES00511` (Windows only) | ✅&nbsp;Playable | ✅&nbsp;Playable, slow in heavy scenes |
| **Into the Nexus** | USA disc `BCUS99245` | ✅&nbsp;Playable | ✅&nbsp;Playable, the slowest of the four |
| **Tools of Destruction** | USA disc `BCUS98127` | ✅&nbsp;Playable | ✅&nbsp;Playable, but the first import can fail ([workaround](#known-problems)) |
| **Quest for Booty** | USA PlayStation Store `NPUA80145`<br>Europe disc `BCES00301` (Windows only) | ✅&nbsp;Playable | ✅&nbsp;Playable, but the first import can fail ([workaround](#known-problems)) |

- **macOS** (Apple Silicon): A Crack in Time only, and not updated recently. The newest Mac version is in [release 1.2](https://github.com/HighDrexler/RACiT/releases/tag/v1.2) from November 2026, for macOS 27 or newer. It plays the USA disc, with or without update 1.20. The source here has newer Mac work, for speed and faster loading screens, that hasn't been released yet.
- **Linux and Steam Deck:** there is no Linux release yet. Some players run the Windows version through Proton, which we don't test. One of them reports sound problems on a Steam Deck ([#186](https://github.com/HighDrexler/RACiT/issues/186)).

### Known problems

**Android, all games**
- RACiT has only been tested on an AYN Thor. On phones with a Mali graphics chip, players report crashes ([#81](https://github.com/HighDrexler/RACiT/issues/81), [#209](https://github.com/HighDrexler/RACiT/issues/209)) or low frame rates ([#225](https://github.com/HighDrexler/RACiT/issues/225)).
- Speed on the AYN Thor, measured with 0.5: Tools of Destruction about 56 fps in Metropolis, Quest for Booty about 44 in its first level, A Crack in Time about 32 in its heaviest city view.

**A Crack in Time**
- Windows: the heaviest fights can still drop below 60 fps.
- Ratchet's and Clank's shadows disappear while they jump ([#223](https://github.com/HighDrexler/RACiT/issues/223)).
- The European version has hardly been tested.

**Into the Nexus**
- Windows, newer AMD graphics: bright green and pink lighting. Players fixed it by adding the line `RSX_VK_INF_NAN=1` to `nexus\data\settings.txt` ([#224](https://github.com/HighDrexler/RACiT/issues/224)).

**Tools of Destruction**
- Windows: some players' `EBOOT.elf` is refused as another version's ([#218](https://github.com/HighDrexler/RACiT/issues/218)). RACiT was made from version 02.00 of the USA disc. Version 01.00 is meant to work too, but that isn't confirmed yet. The disc's `PARAM.SFO` says which one you have.
- Windows: the frame rate dips in one stretch of Metropolis on four-core processors.
- Android: the first import stops with "Not enough free space", however much there is ([#228](https://github.com/HighDrexler/RACiT/issues/228)). Until that is fixed, try **Use where it is** with an unpacked game folder.
- Android: one player reports a black screen when Clank slows down time on Fastoon, and weapon upgrade bars that stay empty in the shop ([#227](https://github.com/HighDrexler/RACiT/issues/227)).

**Quest for Booty**
- Windows: freezes of 2 to 3 seconds on some four-core setups, and some objects still pop in and out in later levels.
- Windows: on the European version, only the start of the game has been checked.
- Android: **Copy into the app** fails the first time, for the same reason as in Tools of Destruction. Try **Use where it is**.

## What you need

- **Your own copy of the game**, as a disc image (`.iso`) or a dumped folder. An encrypted Redump `.iso` also needs its `.dkey` file. The USA version of Quest for Booty was never on disc: use its game folder, the one with `PARAM.SFO` and `USRDIR`.
- **`EBOOT.elf`**, the game's main program, decrypted. Make it with [RPCS3](https://rpcs3.net): **Utilities > Decrypt PS3 Binaries**, then pick the `EBOOT.BIN` in the game's `USRDIR` folder. Use the game's own one, not one from a game update.

| | Windows | Android |
| --- | --- | --- |
| **System** | Windows 10 or 11, 64-bit | Android 10 or newer, 64-bit ARM |
| **Graphics** | Vulkan for A Crack in Time and Into the Nexus, Direct3D 12 for the other two | Vulkan |
| **Processor** | One with AVX2: Intel from 2013 on, or AMD Ryzen. Only A Crack in Time also runs on older ones. | |
| **Free space** | About 27 GB for A Crack in Time, 25 GB for Tools of Destruction, 9 GB for Into the Nexus, 2.5 GB for Quest for Booty (USA) | About 25 GB each for A Crack in Time and Tools of Destruction, and the same as on Windows for the other two |

## Install on Windows

1. Download `RACiT_Windows_Launcher_….zip` from the [latest release](https://github.com/HighDrexler/RACiT/releases/latest) and unpack it anywhere.
2. Open `RaCACiT Launcher.exe`. Windows may warn about an unknown app: **More info > Run anyway**.
3. Pick a game in the bar on the left and choose **Set up the game**. Import your `.iso`, or pick your game folder to play it from where it is. Keep a `.dkey` beside its `.iso`, with the same name.
4. Add your `EBOOT.elf`.
5. If the launcher offers **Prepare shaders**, run it once. Then press **Play**.

**Updating:** the launcher looks for a new release when it opens, and asks before it installs anything. One update covers all four games. It backs up your saves first, and leaves your saves, settings, games and mods as they are. Coming from 1.4 or older, it offers the update a second time to add the newer games: accept that too.

## Install on Android

1. Download the `.apk` from the [Android release](https://github.com/HighDrexler/RACiT/releases/tag/android-v0.6.1) and open it on your device. Android asks you to allow the install.
2. Copy your game folder or `.iso` to the device.
3. Open RACiT, pick a game, and import it under **Game files**. Then use **Add EBOOT.elf**.
4. Pick a graphics preset (start with **Low** on an unknown device). Run **Shaders > Prepare shaders** once if the game has it, and play.

**Updating:** from 0.5 on, the app offers new versions itself. From an older version, install the new `.apk` over it. **Don't uninstall the old app first: that deletes your saves.**

**Moving saves from Windows:** export them in the Windows launcher (**Saves > Export saves**), copy the `.zip` to your device, and use **Import saves** in the app. Saves don't sync by themselves.

## Features

- **Graphics:** higher internal resolution, sharper upscaling, texture filtering and more, in the launcher or in the game (**F1**)
- **Controllers:** Xbox, PlayStation, Switch and most others, with matching button pictures
- **DualSense Plus** (a mod in the launcher): adaptive triggers, haptics, light bar, motion, and sounds from the controller's speaker
- **Keyboard and mouse,** with keys you can change
- **[Photo mode](#photo-mode)** in all four games on Windows, and in A Crack in Time on Android: free camera, lens effects, filters and frames
- **Mods**, including [LunaSDK mods](#lunasdk-mods) for A Crack in Time
- **Cheat menu** in A Crack in Time and Into the Nexus
- **Skip** movies and cutscenes with START in A Crack in Time, Tools of Destruction and Quest for Booty
- **Save backups** before each start, and updates from inside the launcher
- **On Android:** touch controls, a map and weapon picker on the second screen of dual-screen devices, and your own graphics driver (such as Turnip)

### LunaSDK mods

A Crack in Time (USA disc, Windows) runs mods made with [LunaSDK](https://github.com/VELD-Dev/LunaSDK) for RPCS3 from their original `.sprx` files. In the launcher, open **More > Mods**, install the mod's folder or `.zip`, and turn it on. The mods it needs are turned on with it.

This is a first version, and only a small test mod has been run in the game so far. These do not work yet: changes to the game's menus, mods with fixed addresses of another game version, and most of LunaSDK's named game variables. A mod that fails is stopped, and `data\log.txt` says why.

## Report a problem

Open an [issue](https://github.com/HighDrexler/RACiT/issues) or ask on [Discord](https://discord.gg/wP5GAqymNG). Please include:

- the game, the RACiT version, and Windows or Android
- your graphics card and processor, or your device's model
- what happened and where in the game
- the log. Windows: **More > Logs** in the launcher. Android: **Diagnostics > Last game log**.

## Settings

Most settings are in the launcher's **Settings** screen and in the menu inside the game. To open that menu, press **F1** (or **Esc** when keyboard and mouse play is off), or **L3 + R3** on a controller. On Android you can also use the menu button between Select and Start on the touch controls.

The tables below are for A Crack in Time. Into the Nexus shares most of them. Quest for Booty and Tools of Destruction have their own lists in the launcher; Tools of Destruction keeps its settings in `tod\data\tod.ini`.

<details>
<summary><b>All settings, with their names in settings.txt</b></summary>

<br>

Changes made in the launcher or in the game are saved to the same `settings.txt`. Each setting is a `NAME=value` line in that file, if you'd rather edit it by hand.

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
| Anti-aliasing (MSAA) | `RACACIT_MSAA` | On | Smooths jagged edges the way the PS3 does: the game draws its scene with two samples a pixel and averages them. `on` or `off`. Costs GPU time (the scene is drawn at twice the width). Changes right away from the F1 menu. A Crack in Time only; Quest for Booty has its own anti-aliasing choices. |
| Texture quality | `RACACIT_TEX_QUALITY` | High (original) | Medium and low use smaller textures, for GPUs low on memory. Takes effect after a restart. |
| Anisotropic filtering | `RACACIT_ANISO` | Off | 2x to 16x, sharper textures at an angle. |
| Trilinear filtering | `RACACIT_TRILINEAR` | Off | Smoother blending between texture sizes. |

### Performance

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Frame pacing | `RACACIT_PRESENT_PACE` | On on Windows, off elsewhere | Holds each finished frame for a moment so frames reach the screen evenly at 60 Hz, which helps when the frame rate is steady but motion looks jumpy. On Windows it's on by default: without it, frames at a steady 60 fps arrive unevenly and motion judders, and it costs no measurable frame rate there. On macOS, Linux and Android it's off by default, because it can cost frame rate when the GPU side is busy (update 1.20 on some Macs drops from about 60 to about 34 with it on); if motion stutters at a steady frame rate there, try turning it on. A notice points at it once if the frame rate stays uneven with it off. `0` is off, `1` is on. |
| Frame rate | `RACACIT_FPS_CAP` | 60 fps | The game's frame limiter. 60 is the normal game. `30` is a steady 30 fps for PCs that can't hold 60 (both discs and update 1.20), with game speed and sound unchanged. `120` is for displays of 120 Hz or more: it needs about twice the power, and game speed stays right. If it stays between 60 and 100, turn Frame pacing off. Quest for Booty has the same setting (60 or 120). |
| CPU usage | `RACACIT_CPU_MODE` | Efficient | Maximum keeps worker threads spinning on every core instead of sleeping. Can help on some CPUs, uses more power and heat. |
| Game build | `RACACIT_GAME_BUILD` | Automatic | Windows only. Which program Play starts: the standard one (AVX2 processors) or the one for older processors. Automatic picks by your CPU. |
| Frame rate (Into the Nexus) | `NEXUS_FPS` | 60 fps | Into the Nexus only. `30` is the game's own 30 fps mode, as on the PS3. `120` as above; it is the heaviest of the four games on the processor. |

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
| Language | `RACACIT_LANGUAGE` | English | The disc's own translations: `fr`, `es`, `de`, `it`, `nl`. Into the Nexus also has `pt`, `ru`, `pl`, `sv`, `no`, `da` and `fi`. |
| Language (Quest for Booty) | `PS3_LANG` | English | Quest for Booty only. The voices and texts your copy has: `french` and `spanish`; the European disc also has `german`, `italian`, `dutch`, `portuguese`, `swedish`, `norwegian`, `danish` and `finnish`. |
| Language (Tools of Destruction) | `PS3_LANG` in tod.ini | English | Tools of Destruction only. The languages on the disc, also in its F1 menu. |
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

### Advanced (settings.txt only)

These aren't in the menus and are still experimental.

| Name | What it does |
| --- | --- |
| `RACACIT_FPS_CAP` above 60 | Lets the game run past 60 fps with game speed kept at real time, for example `RACACIT_FPS_CAP=120` (Frame rate in the launcher, which sets `RACACIT_VBLANK_HZ` too). Some things may still be tied to 60. |
| `RACACIT_VBLANK_HZ` | The console's refresh rate the game sees, 60 by default. Set it to match a frame cap above 60. |
| `RACACIT_FAST_LOAD` | On by default for both discs and update 1.20. While a level loads, the loading screen draws as fast as it can (up to 500 times a second) instead of at the frame cap, which made the Zolar Forest load on update 1.20 about 4 s shorter on a Mac. `0` turns it off. |
| `RACACIT_ASYNC_PIPELINES` | How draws wait for a graphics pipeline that is still being built. By default a draw waits for it (up to `RACACIT_PIPE_WAIT_MS`, 250 ms by default); past that, new pipelines skip their draws for half a second. `skip` skips every draw until its pipeline is ready (as in 1.3; things can flash), `wait` always waits. |
| `RACACIT_PIPE_BUILDERS` | How many threads build new graphics pipelines at once, 1 to 8 (default 3). |
| `RACACIT_PIPE_AHEAD` | On by default. While a new graphics pipeline is being built, the game looks through the drawing queued behind it and has the pipelines it will need built side by side, instead of finding them one after another. `0` turns it off. |
| `RACACIT_PRESENT_DIRECT` | On by default. Shows the finished picture straight from the game's own image, one full-screen copy a frame less. The picture is the same. `0` turns it off. |
| `RACACIT_BENCHMARK` | `1` runs a benchmark instead of playing: the game goes straight to the main menu, continues your latest save, strafes left and right for two minutes once the level is up, then quits. The result (average FPS, 1% and 0.1% lows) is in `benchmark.txt` next to `settings.txt` (`RACACIT_BENCHMARK_RESULT` names another file, which the launcher does for each run). It plays from a copy of your saves, so they don't change, and controllers and touch controls do nothing while it runs. The launcher's Benchmark button sets it for one run. |
| `RACACIT_UI_FONT` | A font file (.ttf, .otf or .ttc) for the in-game menu and the FPS counter, for example `RACACIT_UI_FONT=/usr/share/fonts/TTF/Inter.ttf`. Without it the menu uses the system font: Segoe UI on Windows, the system font on macOS, your desktop's sans-serif on Linux, Roboto on Android. Not used on Windows or Android. |

</details>

## Photo mode

<details>
<summary><b>How to turn it on, and its controls</b></summary>

<br>

Turn on the **Photo Mode** mod on the launcher's Mods page, then open it in play with **F2**, **Select + R3** on a controller, or **Photo mode** in the F1 menu. The world pauses and a panel with five pages opens (Tab or L1/R1 changes page, the arrows or the d-pad change a row, the mouse works too):

- **Camera**: fly freely (WASD or the left stick, Q/E or the triggers for down/up, the mouse with the right button held or the right stick to look; Shift or L3 faster, Ctrl slower), field of view (also the mouse wheel), roll, camera speed and a framing grid. The camera stays within 40 units of where it started.
- **Lens**: exposure, focus blur (tilt-shift or round, with focus distance and width), vignette, chromatic aberration, film grain and sharpening.
- **Filters**: 14 looks (Vivid, Warm, Cool, Cinematic, Vintage, Sepia, Black & white, Noir, Dreamy, Retro, Comic, Infrared, Neon) with strength, contrast, saturation, temperature and tint.
- **Frame**: crop (2.39, 1.85, 4:3, 1:1, 4:5, 9:16), border (thin white, Polaroid, black, film strip, gallery) and a RACiT / date stamp in a corner of your choice.
- **Scene**: pause, slow or run the world, and hide Ratchet.

**P** or **F12** (Square / X on a controller) takes the picture, **H** (Triangle / Y) hides the panel, **R** (R3) puts the camera back, and Esc or F2 (Circle / B) closes photo mode; the game carries on where it was. Pictures are PNG files at the window's resolution, cropped to the frame, without the panel, in a `photos` folder beside the game's `data` folder, named `RACiT_<date>_<time>.png`. The game's HUD is hidden while photo mode is open, and Scene > Ratchet hides the weapon in his hand along with him.

| Setting | Name in settings.txt | Default | What it does |
| --- | --- | --- | --- |
| Photo mode | `RACACIT_PHOTO_MODE` | Off | `1` turns photo mode on. The launcher's Photo Mode mod sets it while the mod is on. |
| Photo folder | `RACACIT_PHOTO_DIR` | `photos` beside `data` | Another folder for the pictures. settings.txt only. |

</details>

## Build from source

This branch holds source only: the build makes the game's C code from your own copy of the game.

| Game | Source |
| --- | --- |
| A Crack in Time, the launcher, macOS parts | this branch |
| Into the Nexus | [`main-nexus`](https://github.com/HighDrexler/RACiT/tree/main-nexus) |
| Quest for Booty | [`main-qfb`](https://github.com/HighDrexler/RACiT/tree/main-qfb) |
| Tools of Destruction | [`racit-us-0.1` of the ratchet-tod-recomp fork](https://github.com/HighDrexler/ratchet-tod-recomp/tree/racit-us-0.1) |
| Android, all four games | [`main-android`](https://github.com/HighDrexler/RACiT/tree/main-android) |

<details>
<summary><b>Building A Crack in Time and the launcher on Windows</b></summary>

<br>

You need Git Bash, git, Python 3.12, [Rust](https://rustup.rs) and about 32 GB of memory (use a lower `-j` with less). Put these two files, from your own console and disc, in `input/`:

- `EBOOT.ELF`: the decrypted program of the USA disc (`BCUS98124`)
- `libsre.prx`: decrypted from the PS3 firmware's `dev_flash/sys/external/libsre.sprx`, for example with RPCS3

Then run this from the repository's folder in Git Bash:

```bash
# 1. The tools and libraries, at the versions the releases use
bash scripts/setup_windows.sh

# 2. Make the game's C code
PY="$PWD/tools/venv/Scripts/python -I" SKIP_DESKTOP=1 bash scripts/pipeline.sh

# 3. Compile the game
export PATH="$PWD/tools/venv/Scripts:$PATH"
cmake -S windows -B game/build-win -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/windows/toolchain/zig-windows.cmake" \
  -DSDL2_DIR="$PWD/tools/sdl2-win/lib/cmake/SDL2" \
  -DPython3_EXECUTABLE="$PWD/tools/venv/Scripts/python.exe"
cmake --build game/build-win -j6

# 4. Compile the launcher
bash launcher/build.sh
```

This makes `game/build-win/game/RaCACiT.exe` and `launcher/build/RaCACiT Launcher.exe`. To play your build, put the game's `.exe` in the launcher's `builds\v<number>\` folder, next to a `version.txt` holding that number. The launcher starts the highest number.

- **Processors without AVX2:** add `-DRACACIT_CPU_COMPAT=ON` in step 3, with another build folder.
- **European disc:** put its two files in `input/BCES00511/` and run `bash scripts/build_version.sh BCES00511` after step 1.
- **macOS:** the scripts are in `mac/`.

</details>

## Credits

- **[HighDrexler](https://github.com/HighDrexler)**: RACiT
- **[petralithic](https://github.com/petralithic)**: the macOS version, and bug fixes for Windows
- **[Everyone who has contributed code](https://github.com/HighDrexler/RACiT/graphs/contributors)**, and the players who send logs and reports
- **[ps3recomp](https://github.com/sp00nznet/ps3recomp)** by sp00nznet: the recompiler and runtime RACiT is built on
- **[Tools of Destruction Recompiled](https://github.com/Re-TeRo17/ratchet-tod-recomp)** by TeRo17 and contributors: RACiT's Tools of Destruction is a fork of it for the USA disc, and Quest for Booty uses code from it
- **[LunaSDK](https://github.com/VELD-Dev/LunaSDK)** by VELD-Dev: the mod interface used for LunaSDK mods
- **[Input Prompts](https://kenney.nl/assets/input-prompts)** by Kenney: controller button pictures

Ratchet & Clank and everything in the games belongs to Sony Interactive Entertainment and Insomniac Games.

## License

RACiT is [MIT licensed](LICENSE). The changes to ps3recomp are under ps3recomp's own MIT license, which is in the same file. Tools of Destruction and Quest for Booty also contain an LGPL-2.1-or-later audio decoder; their third-party notices come with their builds.
