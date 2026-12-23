# Peggle Nights | PlayStation Vita Edition
A PlayStation Vita port of Peggle and Peggle Nights.  
Not affiliated with PopCap, EA or Sony.

<p align="center">
  <img width="1275" height="355" alt="Peggle-Logo" src="https://github.com/user-attachments/assets/462651ac-60ab-4f79-bebf-405941fd00ec" />
</p>

Credit to [aidrum](https://github.com/aidrum/peggle-enhanced) for the Peggle iOS decompilation ported to MonoGame. This build translates the source code of Peggle Enhanced to C++ to be natively playable on the PlayStation Vita and adds custom button mapping and how to play adaptations to match these changes. Note that some there are some font incompatibility issues with languages other than English for extended Latin characters. Credit to [rinnegatamante](https://github.com/rinnegatamante/vitagl) for vitaGL.

## Installation Prerequisites
- A Vita with HENkaku and [kubridge](https://github.com/bythos14/kubridge) installed, and `libshacccg.suprx`
  (needed by vitaGL's runtime shader compiler).

## Installation Instructions
- Download PeggleVita.vpk from the releases page.
- Install the VPK using VitaShell.
- Download the PeggleVita.zip folder to your PC/Mac.
  - Extracting the .zip folder gives a pre-formatted `peggle` folder.
  - Vita-specific modifications include added button prompt images.
- Copy the folder to your PS Vita using a FTP or USB transfer into `ux0:data/`
- Have fun! The game will play at 60 fps without overclocking.
- Note: switching languages is the longest loading time in the game.
  
  
## Controls & Features
| Button | Action |
|---|---|
| Touchscreen | Touchscreen controls explained in the in-game help section. |
| CROSS (X) | Shoot the pegs! Also selects buttons. |
| SQUARE | Activates fast forward. |
| TRIANGLE | Activates zoom-in. Also saves replay videos. |
| CIRCLE | Views replays. Also back for navigation. |
| START | Pauses the game. |
| SELECT | ??? |
| Left Stick | Aim the ball launcher. | 
| Right Stick | Slowly aim the ball launcher. |
| D-PAD | Another alternative option for aiming. Tap quickly for a nudge. |
| L/R BUTTONS | Also slowly aims the ball launcher. |

Current language options include English, French, Spanish, German, Italian, Swedish, or Portuguese.

[README IS WORK IN PROGRESS FROM THIS POINT FORWARD].

## <ins>Fun Extras for Advanced Users</ins>

### Troubleshooting
- If the game shows a message asking you to copy your assets, the assets folder is either missing or misplaced.
- If the game closes without a message, check that you have the correct plug-ins installed.
- `ux0:data/bookworm-classic/log.txt` is rewritten on every run. This can provide helpful data if the game isn't working on your system for whatever reason. Build with `BOOKWORM_DEBUG=ON` for more advanced GPU tracking and a memory/fps heartbeat.
- For a fresh restart, delete the `ux0:data/bookworm-classic/save` folder.

### Build Information
Requires Docker. From the Bookworm-Classic GitHub folder:

    sh vita/build.sh                    # release build -> build/BookwormVita.vpk
    BOOKWORM_DEBUG=ON sh vita/build.sh    # same, with verbose diagnostics in log.txt

`build.sh` rebuilds vitaGL from source (pinned commit, `NO_SPLASHSCREEN=1`) so the vitaGL logo does not appear.
The version number lives in one place, `BOOKWORM_VITA_VERSION` in `platform/bookworm_version.h`.
