For 200D.101 using [stm32doom](https://github.com/floppes/stm32doom)

To compile:

```
cd platform/200D.101
make clean && make -j32
```
With WIFI updater([WIP](https://github.com/coon42/drysh_tools)):
```
make clean && make CFLAG_USER='-DSSID=\"turtius\" -DPASS=\"turtius@123\" -DIP=\"192.168.100.13\"' -j32
```
Attributions:

-[kitor](https://github.com/kitor) & names_are_hard: display code

-[coon](https://github.com/coon42): wifi updater

Canon EOS 200D notes (this fork)
--------------------------------

This fork adds save/load and some 200D-specific controls on top of the original.

### Requirements

- **Camera firmware must be exactly 1.0.1.** Other versions (including 1.1.0) won't work. Downgrade first if you need to.
- An SD card already made bootable for Magic Lantern, with `autoexec.bin` in its root.
- Your own `DOOM.WAD` in a `DOOM` folder on the card (`DOOM/DOOM.WAD`). Saves go in `DOOM/SAVEGAME`.

### Building

Tested on macOS (Apple silicon) with Homebrew's `gcc-arm-embedded`. Newer GCC versions need these extra flags:

```
cd platform/200D.101
make clean && make CFLAG_USER="-fcommon -Wno-error=implicit-int -Wno-error=implicit-function-declaration -Wno-error=int-conversion -Wno-error=incompatible-pointer-types"
```

Copy the resulting `platform/200D.101/autoexec.bin` to the root of the card.

### Controls

| Camera button     | Doom action          |
|-------------------|----------------------|
| D-pad             | Move / turn          |
| SET               | Fire                 |
| INFO              | Use (open doors etc.); Y in menus and prompts |
| Magnify           | Use (video mode only)|
| Main dial         | Next weapon          |
| DISP (hold)       | Strafe with left / right |
| Q/Av              | Run on / off         |
| Trash             | Map on / off         |
| MENU              | Esc (menu)           |
| Playback          | Enter                |

### Starting and quitting

- Doom launches automatically when the camera turns on.
- To skip Doom and use the camera normally, **tap** Trash repeatedly in the first few seconds. Holding it doesn't work.
- While playing, **hold DISP and tap Trash** to quit (in video mode, holding Magnify works too). The camera restarts into its normal screen, using a temporary `NODOOM.FLG` file on the card to skip Doom once.
- Doom's own menu option, Quit Game, doesn't exit.
- In normal camera mode, the same combo restarts the camera straight into Doom.

### Settings

Volume, run, messages, screen size and detail are kept in `DOOM/SETTINGS.CFG` on the card. They're saved 3 seconds after the last change, and when you quit with the button combo. Delete the file to go back to the defaults.

### Sound

- Sound effects come straight from the WAD and need no setup. Effects and music are mixed live, up to 8 effects at once, in mono.

- Works in photo mode with Live View off. In video mode the camera is already using audio, so Doom stays silent.
- Each song is a WAV named after its lump, such as `DOOM/MUSIC/D_E1M1.WAV` on the card: 48 kHz, 16-bit, stereo, uncompressed PCM. If a song's file is missing, `DCIM/MUSIC/MUSIC_01.WAV` is used, if there is one.
- [contrib/doom_music](contrib/doom_music) converts the music in your own WAD to WAVs like that (macOS and Linux).
- Volume follows Doom's Sound Volume menu. Remove the WAVs to turn music off.
- If the camera froze while music was starting, a `MUSIC.TRY` file stays on the card and the next start is silent. Delete it to try again. `MUSLOG.TXT` says why music was skipped.

### Known limitations

- Sound only works in photo mode with Live View off, and has only been tried on one camera.
- The half-press shutter still focuses. Set the lens to MF to avoid that.
- Don't press ISO while playing: it opens Canon's ISO setting behind Doom and can change the camera's ISO.
- In photo mode, don't press Magnify or the button next to it while playing: they reach Canon's own functions.
- Photo mode with Live View off measured about 14 fps, video mode about 8 fps (one short sample each).
- No pause/resume: Doom uses a fixed memory block that isn't reserved from Canon's firmware, so it has to quit fully when you leave it.
- If the camera freezes, take out the battery, then the card.


Magic Lantern
=============

Magic Lantern (ML) is a software enhancement that offers increased
functionality to the excellent Canon DSLR cameras.
  
It's an open framework, licensed under GPL, for developing extensions to the
official firmware.

Magic Lantern is not a *hack*, or a modified firmware, **it is an
independent program that runs alongside Canon's own software**. 
Each time you start your camera, Magic Lantern is loaded from your memory
card. Our only modification was to enable the ability to run software
from the memory card.

ML is being developed by photo and video enthusiasts, adding
functionality such as: HDR images and video, timelapse, motion
detection, focus assist tools, manual audio controls much more.

For more details on Magic Lantern please see [http://www.magiclantern.fm/](http://www.magiclantern.fm/)
