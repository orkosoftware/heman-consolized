# He-Man: The Most Powerful Game in the Universe - Consolized 0.9.4

Fixes a black screen on some Windows laptops, and adds a version for older 32-bit Android devices. Your saved games and
settings carry over.

**You need your own copy of the Android game, version 1.0.3** (its APK and its `main.103` OBB data file).
None of the downloads hold any of the game's files; on first start they are copied from your own copy.

## Fixed

- **Windows, black screen after the logos:** a player with a gaming laptop saw only the button prompts on a black screen.
  On laptops with two graphics chips the game now asks for the faster one, and it no longer relies on the graphics driver
  to clean up after the prompts are drawn. The player confirmed that this version of the game works for them.
- **Android 8 to 10, setup without a file chooser** (some TV boxes and projectors): setup can now look for the game's files
  itself, in the original game's folder and in the Download folder. It may ask for permission to read your files first.

## Changed

- **Windows:** the game now runs without creating any program code while it plays. One player's Windows Defender called the
  0.9.3 download a Trojan; we believe that was a false alarm, and this removes one thing antivirus programs tend to distrust.
  It ran at the same speed as before in our tests, and the program is half the size.

## New

- **32-bit Android version**, for older phones, TV boxes and projectors that can't install the normal one. A player has it running on a
  projector with a controller.
- `heman.log` now notes graphics problems, which makes a report much easier to solve. On Windows it is in
  `%APPDATA%\HeManPort\HeMan`.

Thanks to the players who reported these and tried the fixes.

## Downloads

- **Windows** 10 or 11, 64-bit: `HeMan-Consolized-Windows-x64-v0.9.4.zip`. To update, unpack it over your old folder and
  keep the `game` folder that is there.
- **Android** 8 or later, for most devices (arm64): `HeMan-Consolized-Android-v0.9.4.apk`.
- **Android** 8 or later, for 32-bit devices: `HeMan-Consolized-Android-32bit-v0.9.4.apk`. Use this one only if the normal one
  won't install.

To update on Android, install it over your old version; don't uninstall first, because that deletes your saved games.

A controller, built in or connected, is still the best way to play. The original's taps and swipes work on Android, but
there are no on-screen buttons, and the game's instructions show controller buttons.

**If your phone won't install it:** Android asks you to allow installs from your browser or file manager the first time.
Samsung phones also have a setting called Auto Blocker that stops every app from outside the app stores. If you see another
message, please send a screenshot and your phone model.

Questions, bug reports and news: https://discord.gg/2yk88JfcT9

## Notes

- 0.9 is still a test version. Please report anything that gets stuck, with a screenshot, on the Discord or in the Issues.
- We haven't been able to test a PC that has only Intel graphics. If you get a black screen there, please send `heman.log`.
- We have only tested the first levels by touch alone, not the later ones or the bosses.
