Game Boy on the Canon EOS 200D
==============================

Plays original Game Boy games on a Canon EOS 200D, on the camera's own screen and buttons.
It runs the [Peanut-GB](https://github.com/deltabeard/Peanut-GB) emulator through Magic Lantern,
and is built on the [Doom port for the 200D](https://github.com/LVCHLANN/magiclantern_doom)
(itself from [turtiustrek's magiclantern_doom](https://github.com/turtiustrek/magiclantern_doom)).

**Early and experimental.** So far it has only been tested on a real camera with a small homemade
test cartridge (`contrib/gb_test`), not with real games. There is no sound yet.

### Requirements

- **Camera firmware must be exactly 1.0.1.** Other versions (including 1.1.0) won't work.
- An SD card already made bootable for Magic Lantern.
- Your own Game Boy games (`.GB` files) in a `GB` folder on the card. No games come with this.
  - Original Game Boy games work. Games made for both the Game Boy and Game Boy Color run in
    black and white. Colour-only games are refused.
  - Cartridge types: none, MBC1, MBC2, MBC3 and MBC5 (most games).

### Installing

1. Build it (below), or use a ready-made `autoexec.bin` if one is offered.
2. Copy `autoexec.bin` to the root of the card, and your games to `GB/` on the card.
3. Put the card in the camera and turn it on. The list of games appears.

If the camera ever freezes, take out the battery, then the card.

### Controls

| Camera button        | Game Boy   |
|----------------------|------------|
| D-pad                | D-pad      |
| DISP                 | A          |
| Touch the screen     | B          |
| INFO                 | Start      |
| MENU                 | Select     |

In the list of games: up/down to choose, SET (or DISP) to play.

The camera only tells when INFO and MENU are pressed, not how long they're held, so each press
holds Start or Select for a moment (6 frames). Half-press and the * button can't be used: Canon
turns the screen off for them.

### Starting and quitting

- The Game Boy starts when the camera turns on.
- To skip it and use the camera normally, **tap** Trash repeatedly in the first few seconds.
- **Hold DISP and tap Trash** to quit to the normal camera (the camera restarts, using a
  temporary `NODOOM.FLG` file on the card to skip the Game Boy once).
- In the normal camera, **hold DISP and tap Trash** to restart into the Game Boy.

### Saves

Games with a battery save write it next to the game as `.SAV` (e.g. `GB/TETRIS.SAV`),
3 seconds after the game changes it, and again when you quit. The files are the usual
size, so they should work in other emulators too.

Games with a clock (like Pokémon Gold and Silver) start their clock at 1 January 2026 for now:
reading the camera's clock froze the camera, so it's turned off until that's understood.

### If something goes wrong

`GBLOG.TXT` in the root of the card records each step of loading a game, and how fast it ran.

### Speed

On the camera, the test cartridge runs at the full 60 frames a second, with every frame shown:
about 7 ms of emulation and 5.7 ms of drawing per frame, out of 16.7 ms. If a game is too slow,
it automatically shows every other frame instead (the game itself keeps full speed).

### Building

Tested on macOS (Apple silicon) with Homebrew's `gcc-arm-embedded`:

```
cd platform/200D.101
make clean && make CFLAG_USER="-fcommon -Wno-error=implicit-int -Wno-error=implicit-function-declaration -Wno-error=int-conversion -Wno-error=incompatible-pointer-types"
```

The result is `platform/200D.101/autoexec.bin`. Add `GAME=doom` to `make` to build Doom from
this repo instead (do a `make clean` when switching between the two).

### Testing on a computer

`contrib/gb_test` has a homemade test cartridge and a way to run the Game Boy part on a Mac or
Linux computer, with scripted button presses and screenshots:

```
cd contrib/gb_test
mkdir -p card/GB out
python3 make_test_rom.py card/GB/CAMTEST.GB
cc -O2 -DGB_HOST_TEST -I ../../src/gb gb_mac.c -o gb_mac
./gb_mac card out
```

The test cartridge shows a square for each button (filled while held), a count of A presses
(kept in its save) and a frame counter.

### How it fits together

- `src/gb/gb_front.c`: the game list, emulation loop, picture, buttons and saves. No camera code.
- `src/gb/gb_camera.c`: the camera side (buttons, screen, card, quitting), see `src/gb/gb_plat.h`.
- `src/gb/peanut_gb.h`: Peanut-GB, unchanged.
- `src/minimal-d678.c`: starts the Game Boy instead of Doom when built with `GAME=gb`.

### Credits and licences

- [Peanut-GB](https://github.com/deltabeard/Peanut-GB) by Mahyar Koshkouei (MIT licence, in `src/gb/peanut_gb.h`).
- [font8x8](https://github.com/dhepper/font8x8) by Daniel Hepper (public domain).
- [turtiustrek](https://github.com/turtiustrek/magiclantern_doom): the 200D Doom port this builds on.
- [kitor](https://github.com/kitor) and names_are_hard: display code.
- [Magic Lantern](https://www.magiclantern.fm/) (GPL, see `COPYING`).

Game Boy is a trademark of Nintendo. This project isn't connected with Nintendo or Canon.
