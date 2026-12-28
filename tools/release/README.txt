He-Man: The Most Powerful Game in the Universe - Consolized (unofficial PC port), version @VERSION@
=============================================================================================

You need your own copy of the Android game, version 1.0.3: its APK and its data file, whose name
starts with main.103 and ends with .obb. Both editions work (com.chillingo.heman.android.ajagplay and
...rowgplay). None of the game's files come with this download.

Not affiliated with or endorsed by the game's developers, publishers or rights holders.
Written with AI assistance (Claude).

Questions, bug reports and news: https://discord.gg/2yk88JfcT9
Source and instructions: https://github.com/orkosoftware/heman-consolized


INSTALL

1. Keep your APK and OBB in one folder.
2. Run heman-consolized.exe. If Windows warns about an unrecognised app, choose More info, then Run anyway.
3. Choose your APK and your OBB. (If the OBB is in the same folder as the APK, setup fills it in for you.)
4. If you like, also choose a song of your own for the title screen.
5. Choose "Install and play". The game's files are copied into a "game" folder beside
   heman-consolized.exe and the game starts. Afterwards you can delete the APK and OBB from the PC.

Getting the files from an Android device that still has the game (USB debugging on; if yours is
the other edition, write rowgplay instead of ajagplay):
  adb shell pm path com.chillingo.heman.android.ajagplay
  adb pull <the path it printed, ending in base.apk> heman.apk
  adb pull /sdcard/Android/obb/com.chillingo.heman.android.ajagplay/main.103.com.chillingo.heman.android.ajagplay.obb


CONTROLS (Xbox names; PlayStation and Switch controllers work too, see below)

  Left stick / d-pad    Move; in menus, move the highlight and scroll lists
  A                     Jump (again in the air: double jump); in menus, select
  X                     Attack (tap for the sword combo, hold for Power Slice);
                        on the title screen, Options; on the map, Challenges
  B                     Thunder Punch; in menus, back (on the title screen, quit)
  LT                    Axe Throw
  RT                    Tornado Spin; while falling, Aerial Smash
  LB                    Summon Man-at-Arms; in the Store, previous tab
  RB                    I Have The Power; in the Store, next tab
  Right-stick flick     The same moves by direction (forward, back, down)
  Start                 Pause, skip story pages
  Back                  Back

Keyboard: arrows or WASD move, Space/Enter/K jump, J attack, I Thunder Punch, L Axe Throw,
U Tornado Spin / Aerial Smash, E summon Man-at-Arms, Q I Have The Power, P or Tab pause, Esc back.

Special moves only work once you have bought them in the Store, as in the original.

Title music: Options > TITLE MUSIC switches the title screen between the game's own theme and a
song of your own, such as the cartoon theme. Add it during setup, or put it next to heman-consolized.exe as
alt_title_theme.mp3 (.m4a, .wav, .wma and .flac work too). No song comes with this download.

Move list: Options > HELP (or CONTROLS) shows every move for each hero, with He-Man and
She-Ra tabs (LB / RB to switch).

Changing the buttons: on the title screen open Options (the gear), then CONTROLS. Pick a move,
press A, then press the button you want; X restores the defaults, B saves and closes. If the
button already had a move, the two swap. The HUD badges and the button pictures in the Store
and tutorials change at once. Menus always use A and B.

PlayStation and Switch controllers: the game notices which controller you are using and shows its
own buttons. Moves stay in the same place on the pad. Menus use Cross and Circle on PlayStation, and
A (right) and B (bottom) on Switch. If it guesses wrong, set CONTROLLER TYPE at the bottom of the
CONTROLS page.

F11 or Alt+Enter: fullscreen.
The controller vibrates when you are hit, and harder when you die.


SAVES AND SETTINGS

Saved games and settings.ini are in %APPDATA%\HeManPort\HeMan
(window size, fullscreen, render scale, texture smoothing, V-Sync, volume).
If something goes wrong, heman.log in the same folder says more; please send it with your report.

Black screen on a laptop with two graphics chips? The game asks for the faster one by itself. If it is
still black, choose the fast chip for heman-consolized.exe in the NVIDIA or AMD control panel.

The original's in-app purchases, ads, Facebook and leaderboards don't exist in this port.
The two extras that only real money bought are earned instead: finish the game with He-Man
to unlock the Lore Finder, and with She-Ra to unlock the Gem Doubler. With the Lore Finder, a
"!" appears over your hero and the controller buzzes when a lore piece you don't have is close.

Third-party licences are in the licenses folder.
