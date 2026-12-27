# He-Man: The Most Powerful Game in the Universe - Consolized, on iOS (test)

The same port as on Windows and Android, with the parts iOS needs: a setup screen (`setup_ios.mm`) and our own ARM
processor (`src/arm_core.h`) in place of dynarmic, because iOS does not let an app make code while it runs.

It is built by `.github/workflows/ios.yml` on a Mac at GitHub. The result is not signed. A sideloading tool such as
SideStore or AltStore signs it with the player's own Apple account. It holds none of the game's files: on first start
the player chooses their own APK (version 1.0.3) and OBB.

`--self-test` checks the graphics and the ARM processor without the game's files. The log is `heman.log` in the app's
folder in the Files app.

Not affiliated with or endorsed by the game's developers, publishers or rights holders.
Questions and reports: https://discord.gg/2yk88JfcT9
