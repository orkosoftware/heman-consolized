# He-Man: The Most Powerful Game in the Universe - Consolized 0.9.2

Bug fixes and an easier Android setup for the unofficial Windows and Android port. Your saved games and settings carry over.

**You need your own copy of the Android game, version 1.0.3** (its APK and its `main.103` OBB data file).
Neither download holds any of the game's files; on first start they are copied from your own copy.

## New

- **Easier setup on Android:** if the original game (version 1.0.3) is still installed on your device, setup finds it and uses
  its files, so there is nothing to look for. Some devices guard the data file; then you tap **Choose...** and pick the one
  file it shows. If it doesn't show, choose the files yourself as before.
  Once the game has started, you can uninstall the original.
- **Save files for Windows:** if the original game is installed, a new button in the Android setup saves its APK and data
  file to the device's Download folder, in `He-Man for Windows`. Copy that folder to your PC and choose the APK in the
  Windows setup. No USB debugging or commands needed.

## Fixed

- **Level 1-1, He-Man in chains:** some players couldn't break free. Pressing X did nothing while a direction was held or
  the stick wasn't quite centered, and tapping the screen didn't work at all. Four presses or taps now free him.
- **Sound on Android:** the game reopens its sound when you come back to it, for players who came back to silence. The
  problem came and went, so if it still happens to you, please say what you did just before.
- **Story text:** words in the intro comic could run together ("SKELETORHAS"). They are spaced properly again.
- **Touch on Android:** the game now follows more than one finger, and the Controls screen works by touch. Before, it
  couldn't be closed without a controller or keyboard. Android's Back closes it too.

## Downloads

- **Windows** 10 or 11, 64-bit: `HeMan-Consolized-Windows-x64-v0.9.2.zip`. To update, unpack it over your old folder and
  keep the `game` folder that is there.
- **Android** 8 or later, arm64: `HeMan-Consolized-Android-v0.9.2.apk`. To update, install it over your old version,
  including the 0.9.2 previews; don't uninstall first, because that deletes your saved games.

A controller, built in or connected, is still the best way to play. The original's taps and swipes work on Android, but
there are no on-screen buttons, and the game's instructions show controller buttons.

**If your phone won't install it:** Android asks you to allow installs from your browser or file manager the first time.
Samsung phones also have a setting called Auto Blocker that stops every app from outside the app stores. If you see another
message, please send a screenshot and your phone model.

Questions, bug reports and news: https://discord.gg/2yk88JfcT9

## Notes

- 0.9 is still a test version. Please report anything that gets stuck, with a screenshot, on the Discord or in the Issues.
- Playing by touch alone has only been tried in the first two levels.
