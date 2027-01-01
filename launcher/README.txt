RACiT Launcher 1.0.2 -- Ratchet & Clank Future: A Crack in Time (PC), Windows
================================================================================

Everything the game needs comes in this folder: the launcher, the game build
(builds\vNN) and its shader caches. The only thing you add is your own copy of
A Crack in Time (USA BCUS98124, or Europe BCES00511):
  1. the game: its disc image (.iso), the dumped game's folder (USRDIR), or a
     disc drive with the mounted .iso (the launcher copies the game from it)
  2. EBOOT.elf, the game's main program, unlocked with RPCS3

NEW IN 1.0.2
A Crack in Time fixes. Into the Nexus is unchanged (0.1.1).
- Menus, the HUD and quick select show your keys instead of PS3 buttons when
  you play with a keyboard, and switch back when you pick up a controller.
- The mouse turns every camera directly (follow, strafe, first person,
  turrets and the ships), and moves maps and puzzles like the right stick.
- The comma key can be bound.
- Update 1.20: when the release has a 1.20 build (builds\vNN-u120), the
  launcher plays it as well as disc 1.00. Set up step 3 adds the installed
  update (RPCS3's dev_hdd0\game\BCUS98124 with a decrypted EBOOT.elf in it);
  saves are shared between the two, and Your game switches back to 1.00.
- Fixes for Play failing when the game folder was given as a relative path, and
  for launcher updates that were only partly copied.
- macOS: the 1.0.0 and 1.0.1 Mac launchers cannot update themselves to 1.0.2.
  Download RACiT-1.0.2-macos.zip once and copy what is in its RACiT-1.0.2-macos
  folder into your RACiT folder: replace RaCACiT Launcher.app and README.txt,
  and copy the vNN folders inside its builds folder into your builds folder.
  Leave your mods folder as it is (the bundled mods have not changed). Your
  saves, settings and game are not in the zip. Updates from 1.0.2 on work from
  the launcher.

NEW IN 1.0.1
Into the Nexus test build 0.1.1 (nexus\builds\v97): fixes for freezes of about
a second (sometimes several) when the game reached a new area, for levels
drawn in flat bright colours with the sky and ground missing on some
graphics cards (seen on Intel Arc), two graphics errors that stricter drivers
(AMD, Intel) could trip over, and a shorter stutter when a level starts.
Details: nexus\builds\v97\README.txt.
A Crack in Time is unchanged (build v124).
Updating from 1.0.0 inside the launcher takes two steps: the 1.0.0 launcher
puts in the new launcher and starts it again; the new launcher then offers
1.0.1 once more ("Finish the update") to put in Into the Nexus's new build.
Accept that one too. Or copy what is in this zip's RACiT_1.0.1 folder over your
RACiT_1.0.0 folder (your saves, settings and game are not in the zip).

TWO GAMES: A CRACK IN TIME AND INTO THE NEXUS (TEST)
The bar down the left edge switches games: click a tile, press Tab, or L1 / R1
(LB / RB) on a controller. A Crack in Time is unchanged. Into the Nexus (USA
BCUS99245) is set up the same way, with its own .iso or USRDIR and its own
EBOOT.elf, and keeps everything in the nexus\ folder (its own builds, saves,
settings, logs and backups). Into the Nexus is a test build.
Very deep folders still hit Windows' own 260-character path limit (the game's
files sit about 75 characters below the launcher folder), so avoid nesting it
more than about 180 characters deep.

SET UP
1. Extract the zip anywhere (with about 27 GB free on that drive for the
   game) and open "RaCACiT Launcher.exe". Windows may warn about an unknown
   app (it is not signed): More info > Run anyway.
2. The game, either way:
   - "1. Import the game: a .iso": pick your .iso. The launcher unpacks the
     game into its game\ folder. The .iso is not changed; you can delete it
     after. A Redump .iso is encrypted: keep the .dkey file that comes with
     it beside the .iso, with the same name (Game.iso + Game.dkey), and the
     launcher unlocks it while importing. A decrypted .iso needs no key.
   - "or pick the game's folder (USRDIR)": a dumped game folder, played
     where it is. Pick its PS3_GAME\USRDIR folder (PS3_GAME, or the folder
     holding it, works too). If a decrypted EBOOT.elf is already in USRDIR,
     the launcher finds it and set up is done.
3. "2. Add EBOOT.elf": pick your EBOOT.elf.
   You must provide your own legally dumped copy of Ratchet & Clank Future:
   A Crack in Time, and the EBOOT.elf file from your dump. If your EBOOT.elf
   reads as encrypted, RPCS3 has a decryption tool available. RACiT does
   not and will not assist with acquiring the .iso dump of the game.
   Decrypting with RPCS3 (rpcs3.net):
     a. Install RPCS3 and set it up with the PS3 system software (its
        quickstart guide shows how).
     b. In RPCS3: Utilities > Decrypt PS3 Binaries.
     c. Pick EBOOT.BIN from the game's PS3_GAME\USRDIR folder. No EBOOT.BIN
        to hand? Do step 2 first; then "Show EBOOT.BIN" in the launcher opens
        the folder it is in.
     d. RPCS3 writes EBOOT.elf next to it: pick that one.
   Steps 2 and 3 work in either order.
4. Play. Settings (display, graphics, controller) can be changed any time
   from the main menu, or in the game: F1, the touchpad on a DualSense, or
   hold Select (View) for a moment on any other controller.
SHADERS (Windows)
The game builds each graphics pipeline the first time it needs it; one that is
not ready yet can show for a moment in the wrong colours. Shaders on the main
menu builds every recorded one on all processor cores before you play
(seconds to a few minutes). The launcher offers it once by itself after a new
build or a graphics driver update.
ON A MAC (Apple Silicon, macOS)
The same launcher and the same steps, in the Mac release (RACiT-<version>-macos):
  1. Unzip it anywhere (about 27 GB free on that drive) and open "RaCACiT Launcher.app".
     macOS stops an app from the internet that is not notarized: open it, close the
     warning, then System Settings > Privacy & Security > "Open Anyway" (once).
  2. and 3. as above: the .iso (with its .dkey beside it) or the dumped game's USRDIR,
     then EBOOT.elf. RPCS3 has a Mac version (rpcs3.net, Apple Silicon); its Utilities >
     Decrypt PS3 Binaries makes EBOOT.elf the same way.
  4. Play. The launcher starts builds/vNN/RaCACiT, which brings its own Vulkan (MoltenVK)
     and SDL; nothing else to install. Needs macOS 14 or later on an M1 or later.
  Update 1.20 (optional; the Mac release has a build of it, builds/vNN-u120):
     a. Install the update's .pkg in RPCS3 (File > Install Packages). The launcher
        ships no PlayStation keys, so it does not open .pkg files itself.
     b. "3. Optional: add update 1.20": pick the folder RPCS3 made,
        dev_hdd0/game/BCUS98124 (it holds PARAM.SFO and USRDIR).
     c. Decrypt that folder's USRDIR/EBOOT.BIN with RPCS3 and add the EBOOT.elf it makes
        in step 2 ("Show the update's EBOOT.BIN" opens the folder). The launcher tells the
        1.00 and 1.20 EBOOT.elf apart by their SHA-256 and keeps both.
     Play then runs 1.20 ("Play version" on the Your game screen switches back to 1.00).
     It still reads the disc's data; saves are shared by both versions, and 1.20 keeps
     its own copy of the installed game data in data/dev_hdd0_u120.
The folders below sit beside the .app as they sit beside the .exe on Windows (paths
use / there: data/settings.txt). The launcher goes to the Dock while the game runs.

Coming from RACiT Launcher 0.8? Set up offers to bring it over (or lets you pick
its folder): its saves, settings, save backups and shader caches are copied, and
its game is played from where it is, so keep that folder or import the .iso again.
The 0.8 folder itself is not changed.

SHORTCUTS (WINDOWS)

Add shortcut, on each game's page, makes a shortcut that starts that game
directly: on the desktop, in the Start menu, or in a folder you choose.

- It starts the game the way Play does, with the settings, mods and saves you
  have in the launcher. Change them in the launcher at any time; the shortcut
  uses the new ones at its next start.
- To pin it, add it to the Start menu, find it there, and right-click it.
- In Steam: Add a Non-Steam Game, choose "RaCACiT Launcher.exe", then set the
  launch options to --play tod, --play qfb, --play racit (A Crack in Time) or
  --play nexus.
- If you move or rename this folder, delete the shortcut and add it again.
- If the game cannot start, the launcher opens and says why.
  data\shortcut_starts.txt lists what each shortcut start did.

UPDATES
The launcher looks for a new release on GitHub when it opens (at most every 6
hours; More > Check for updates looks now, and can turn this off). If there is
one, the main menu says so. You see what is new, download it, and confirm:
the launcher backs up your saves, puts in the new game build and launcher, and
starts again. Your saves, settings, shader caches, game and any mods you added
stay as they are. A failed or cancelled download changes nothing.

Each Play backs up your saves first, then starts the game; the launcher
minimises and comes back when the game ends.

Needs: Windows 10 or 11 (64-bit) and a graphics card with Vulkan support (any
recent driver). Nothing else to install.

SCREENS
  Play              backs up your saves, then starts the game
  Settings          display, graphics, performance, controller, keyboard and mouse
  Saves             back up, export to .zip, import, restore, bring over a 0.8
                    launcher or an older release
  Add shortcut      on the desktop, in the Start menu or in a folder (Windows)
  More              your game, mods, logs (for bug reports), updates, help
Controls: mouse; keyboard (arrows, Enter, Esc); or a controller (D-pad/stick,
Cross/A select, Circle/B back, START plays). The controller is released while
the game runs.

FOLDERS
  builds\           the game build Play starts (the newest one here); an update
                    keeps the one before it too
  game\             your game, unpacked from the .iso
  data\             settings.txt, dev_hdd0 (the PS3 hard drive with your
                    saves), cache (shaders), log.txt and logs
  backups\          save backups
  mods\             mods; DualSense Plus comes with the launcher (off)

KEYBOARD AND MOUSE
  Move W A S D (Left Alt held: walk)    Camera  the mouse (click in the game
  Jump Space / Enter                            window first), or I J K L
  Fire left click                       Strafe  right click
  Melee F                               Quick select  Q
  Circle E / Backspace                  L1 Left Ctrl     R2 Left Shift
  L3 V                                  R3 middle click / B
  Pause Esc / P                         Map Tab / M
  D-pad arrow keys, or 1 2 3 4 (up, right, down, left)
  In quick select (Q held): 1 to 8 pick a slot (1 at the top, then
  clockwise), Z / X the previous / next slot, R / T the previous / next ring;
  the mouse points at a slot, left / right click or the wheel change rings.
  Let go of Q to equip.
  In the game, F1 opens the settings (on a controller: the touchpad, or hold
  Select).
  Settings > Key bindings changes any of them: pick a button, then press the
  key or mouse button for it. Its "By key" view puts one key on several
  buttons at once (say H for D-pad right and R2). Mouse speed and invert are
  in Settings too. Keyboard and mouse work alongside a controller.

CONTROLLERS
  Any controller works as it is: Xbox, PlayStation, Switch Pro, Steam Input's
  virtual pad and most others, with the PS3's own layout and button prompts.
  DualSense Plus (Settings > Controller, or More > Mods) adds a PS5
  DualSense's extras: game sounds on its speaker, haptic feedback, adaptive
  triggers, the light bar, motion, and fire on R2 (Rift Apart layout) with
  prompts to match. Turning it off keeps your DualSense choices for later.
