# Doom music converter

Turns the music in **your own** Doom WAD into WAV files that Doom on the Canon 200D can play.

You need Python 3.8 or newer. Nothing else has to be installed.

- **macOS:** Python comes with Apple's command line tools. If `python3 --version` doesn't work, run `xcode-select --install`.
- **Linux:** most distributions include Python. If not, install the `python3` package.

## Use it

Open a terminal in this folder. Check it works:

```
python3 doom_music.py --self-test
```

See what's in your WAD:

```
python3 doom_music.py /path/to/DOOM.WAD --list
```

Convert everything into a folder called `doom_music_wav` (about 800 MB for Doom, under ten minutes on a recent computer):

```
python3 doom_music.py /path/to/DOOM.WAD
```

Convert everything and put it on the camera's card, in `DOOM/MUSIC`:

```
python3 doom_music.py /path/to/DOOM.WAD --install --card /path/to/card
```

The card is usually `/Volumes/EOS_DIGITAL` on macOS, and somewhere under `/media` or `/run/media` on Linux.
Add `--force` to replace music already on the card. Eject the card properly afterwards.

Doom picks the right song by itself. Add `--tracks E1M1,E1M2` to convert or install only some.

## Good to know

- The sound is shaped for the camera's tiny speaker: deep bass is removed and replaced with higher harmonics of the same notes, the very top is cut, and the volume is evened out within and between songs. It will sound thin on good speakers. `--sound flat` leaves the tone alone.
- `--gain 1.5` makes it louder, `--gain 0.7` quieter. Use it with `--force` to convert again.
- The music is played by a small built-in synthesiser with the WAD's own AdLib instruments. It's an approximation, and mono, because the camera has one speaker.
- Songs are cut exactly at the end of the score so they can loop.
- WADs with MIDI music or without `GENMIDI` instruments aren't supported.
- Tested on macOS with Python 3.9, 3.14 and 3.15. Written for Linux too, but not tested there yet. Windows isn't supported yet.

**Doom's music is copyrighted. Use the WAVs yourself; don't share or upload them.**
