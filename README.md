# He-Man: The Most Powerful Game in the Universe - Consolized

An unofficial Windows and Android version of **He-Man: The Most Powerful Game in the Universe**, the Android game from 2013
that was taken off sale and no longer runs on newer Android versions. The game's own program runs in a small
runtime written for it, which stands in for the parts of Android the game used, and it is played with a
controller: every button is wired into the game's own code, and the menus, the store and the map are driven
with the d-pad.

**You need your own copy of the game.** The download holds the port's program and none of the game's files.
On first start it copies them from your own copy of the Android game. This repository holds the runtime and
its tools, and no part of the game.

This project isn't affiliated with or endorsed by the game's developers, publishers or rights holders.
It was written with AI assistance (Claude).

**Questions, bug reports and news:** join the Discord at https://discord.gg/2yk88JfcT9

## What you need

- One of these:
  - **Windows** 10 or 11, 64-bit, with OpenGL 2.1 or later (any graphics driver from the last ten years)
  - **Android** 8 or later on an ARM device: the normal version for 64-bit (arm64) devices, which is most of them, or the 32-bit one
    for older phones, TV boxes and projectors. Built-in controls or a connected controller are recommended:
    the original's taps and swipes work, but there are no on-screen buttons and the instructions show controller buttons.
- Your own copy of the Android game, **version 1.0.3**, as two files:
  - the game's APK
  - its data file, whose name starts with `main.103` and ends with `.obb`

  Both editions the game was sold as work: `com.chillingo.heman.android.ajagplay` and `com.chillingo.heman.android.rowgplay`.
- About 300 MB of free space once installed (on Android, about twice that during setup)
- On Windows, an Xbox, PlayStation or Switch controller is recommended; the keyboard works too

### Getting the two files from an Android device

If the game is still installed on a phone or handheld (Android 8 or later, arm64), the easy way is this project's own Android
app. Install it there, open it, and tap **Save files for Windows** once both files are ticked. That puts them in
`Download/He-Man for Windows`. Copy the folder to your PC (with a USB cable, set the device to **File transfer**), then
choose the APK in the Windows setup, which finds the data beside it.

Or connect the device with USB debugging on and use `adb`
(if yours is the other edition, write `rowgplay` instead of `ajagplay`):

```
adb shell pm path com.chillingo.heman.android.ajagplay
adb pull <the path it printed, ending in base.apk> heman.apk
adb pull /sdcard/Android/obb/com.chillingo.heman.android.ajagplay/main.103.com.chillingo.heman.android.ajagplay.obb
```

For Windows, keep both files in one folder on the PC. For Android, if the original game is still installed on the device you
will play on, you may not need them at all: setup looks there first. Otherwise copy both to the device you will play on, for
example into its Download folder.

## Install on Windows

1. Download the Windows zip from the [Releases](../../releases/latest) page and unpack it into a folder of its own,
   somewhere you can write to (not Program Files).
2. Run `heman-consolized.exe`. Windows may warn about an unrecognised app: choose **More info**, then **Run anyway**.
3. The first time, a setup window opens. Choose your APK and your OBB (if the OBB is in the same
   folder as the APK, setup fills it in for you). Setup checks both files and says what's wrong if one can't be used. You can also choose a song of your own for the title screen.
4. Choose **Install and play**. The game's files are copied into a `game` folder beside `heman-consolized.exe` and the
   game starts.

After that, `heman-consolized.exe` starts the game straight away, and you can delete your APK and OBB from the PC.

## Install on Android

1. Download the `.apk` from the [Releases](../../releases/latest) page on the device and open it. Take the one without `32bit` in
   its name first; if the device won't install it, try the `32bit` one. Android asks you to
   allow installing from your browser or file manager the first time.
   Samsung's Auto Blocker setting, if it is on, stops every app from outside the app stores.
2. Open **He-Man Consolized**. The first time, a setup screen opens. If the original game (version 1.0.3) is installed on the
   device, setup uses its files; if it asks for the game data, tap **Choose...** and pick the `main.103` file it shows.
   Otherwise choose your game APK (don't install that one, just
   pick it) and your game data (the `.obb`). Setup checks both and says what's wrong if one can't be used. You can also
   choose a song of your own for the title screen.
3. Choose **Install and play**. The game's files are copied into the app and the game starts. After that you can delete
   your copies of the APK and OBB from the device, or uninstall the original game.

To open the setup screen again, for example to change the song, hold your finger on the app's icon and choose **Game files**.
**Save files for Windows** is there too, as long as the original game is installed.

The app doesn't replace the original game if you still have that installed; the two sit side by side. New versions install
over the old one and keep your progress. **Uninstalling the app deletes your saved games.**

## Playing

| Controller | In a level | In menus |
|---|---|---|
| Left stick / d-pad | Move | Move the highlight; scroll lists (the stick scrolls faster the further you push it) |
| A | Jump (again in the air: double jump) | Select |
| X | Attack (tap for the sword combo, hold for Power Slice) | Title screen: Options; map: Challenges |
| B | Thunder Punch | Back (title screen: quit) |
| LT | Axe Throw | |
| RT | Tornado Spin; while falling, Aerial Smash | |
| LB | Summon Man-at-Arms | Store: previous tab |
| RB | I Have The Power | Store: next tab |
| Right-stick flick | The same moves by direction (forward, back, down) | |
| Start | Pause, skip story pages | |
| Back | Back | Back |

Keyboard: arrows or WASD move, Space/Enter/K jump, J attack, I Thunder Punch, L Axe Throw, U Tornado Spin /
Aerial Smash, E summon Man-at-Arms, Q I Have The Power, P or Tab pause, Esc back.

Special moves only work once you have bought them in the Store, as in the original.

**Title music:** Options → TITLE MUSIC switches the title screen between the game's own theme (the default) and a
song of your own, such as the cartoon theme. Add it during setup, or on Windows put it next to `heman-consolized.exe` as `alt_title_theme.mp3`
(`.m4a`, `.wav`, `.wma` and `.flac` work too). No song is included.

**Move list:** Options → HELP (or CONTROLS) shows every move for each hero, with He-Man and She-Ra tabs
(LB / RB to switch).

**Changing the buttons:** on the title screen open Options (the gear), then CONTROLS. Pick a move with the
d-pad, press A, then press the button you want; X puts the defaults back and B saves and closes. If the button
already had a move, the two swap. The HUD badges and the button pictures in the Store and tutorials change at once.
Menus always use A and B. On Android the page also works by touch. (On Windows the same table is in `settings.ini` as `bind_` lines.) On Windows, F11 or Alt+Enter switches fullscreen.

- Button prompts show the buttons of the controller you are using (Xbox, PlayStation or Switch) and change when you
  pick up another one. The moves above use Xbox names and stay in the same place on every pad. Menus use Cross and
  Circle on PlayStation, and A (right) and B (bottom) on Switch. If the guess is wrong, set CONTROLLER TYPE at the
  bottom of the CONTROLS page.
- The touch-only parts are reworked for buttons:
  Man-at-Arms is aimed with the stick, and Orko's Game of Chance is cast with A.
- The original's in-app purchase store, ads, Facebook and leaderboard features don't exist in this port. The two
  extras that only real money bought are earned instead: finish the game with He-Man to unlock the Lore Finder,
  and with She-Ra to unlock the Gem Doubler.
- On Windows, saved games, `settings.ini` and `heman.log` (send that one with a bug report) are in `%APPDATA%\HeManPort\HeMan`. Settings: window size, fullscreen,
  render scale, texture smoothing, V-Sync and volume.

## Building from source

You need Git for Windows, LLVM-MinGW, CMake and Ninja. In Git Bash:

```
sh tools/build.sh
```

That fetches dynarmic, SDL 3, zlib, the Boost headers and stb at the versions the releases use, builds what the Windows
version needs (dynarmic and Boost are for the Android app), and builds `build/heman-consolized.exe`. Run it with `--root <folder>` pointing at an installed `game` folder, or let it set one
up on first start.

`tools/make_text_art.sh` remakes the lettering drawn on Orko's sign; `tools/release/make_release.py` builds a
release kit.

### The Android app

`python -I android/build_apk.py` builds the app without Gradle, on Windows. Run `tools/build.sh` first, since it fetches the
libraries. You need a JDK (17 or later) and an Android SDK with platform 34, build-tools 34.0.0 and NDK 27.2.12479018; set
`ANDROID_JDK` and `ANDROID_SDK` to their folders. Add `--arm32` for the 32-bit version. The icon and logo in the released app are drawn from the game's art, so
they aren't in this repository: a build from source gets plain ones.

Third-party licences are in the `licenses` folder of the Windows zip, and in `assets/licenses` inside the `.apk`.
