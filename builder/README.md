# Building the disc

The script has been run start to finish from a fresh download of this repository, and the disc
it made boots and plays. It has only been run on our own PC so far, so if a step fails on yours,
please open an issue with the last lines it printed.

`Build-Disc.ps1` makes a Resident Evil: Dreamcast Edition disc image from your own copy of the
game. Nothing of Capcom's, and no one else's artwork, is in this repository: every step works on
your files, on your PC.

The game code is [Eduardo Cruells' decompilation](https://github.com/ecruells/resident-evil-pc-decomp),
and SHARP PICTURES comes from the [Resident Evil Seamless HD Project](https://www.reshdp.com)
and TeamX. This script only puts their work, and your game, on a Dreamcast disc.
[Full credits](../docs/DREAMCAST_EDITION.md#credits).

## What you need

**The game.** The GOG release of Resident Evil (the 1997 PC version), installed.

**Optional, each adds something:**

| If you also have | The disc gets |
|---|---|
| Your own PlayStation *Resident Evil: Director's Cut Dual Shock Ver.* (SLUS-00747), ripped to BIN/CUE | The Director's Cut content, the item for the Lost Brothers' note, and cleaner pictures in eleven of the movies |
| The Resident Evil Seamless HD Project pack (reshdp.com), downloaded and unzipped | SHARP PICTURES |

**On your PC (Windows 10 or 11):**

- [DreamSDK](https://dreamsdk.org), installed to its default folder `C:\DreamSDK`.
- Python 3 with three packages: `pip install numpy pillow scipy`
- ffmpeg, for the movies: `winget install Gyan.FFmpeg`
- About 6 GB free, and a way to use the result: a CD-R burner, or an optical drive emulator
  (GDEMU, MODE) in your Dreamcast.

## How to build

1. Make an empty folder, for example `C:\re1dc`, and clone this repository inside it. The build
   makes its working folders beside the repository, not in it.
2. Open PowerShell in the repository folder and run one of these:

```powershell
# The game with every Dreamcast feature (about ten minutes plus the movies)
powershell -ExecutionPolicy Bypass -File builder\Build-Disc.ps1 -Game "C:\GOG Games\Resident Evil"

# ... with the Director's Cut content
powershell -ExecutionPolicy Bypass -File builder\Build-Disc.ps1 -Game "C:\GOG Games\Resident Evil" `
    -Ps1Disc "D:\rips\SLUS_00747.cue"

# ... and SHARP PICTURES (adds about an hour)
powershell -ExecutionPolicy Bypass -File builder\Build-Disc.ps1 -Game "C:\GOG Games\Resident Evil" `
    -Ps1Disc "D:\rips\SLUS_00747.cue" -HdPack "D:\RE_SHDP_1.1"
```

3. When it finishes it prints where the image is: `disc_out\re1.cdi`, beside the repository.

Add `-NoMovies` for a quick first try. If a step fails, fix what it names and run the same
command with `-From <step>` (game, dc, extras, title, movies, sharp, compile, disc) to carry on
from there.

## What each step does

| Step | What happens | From |
|---|---|---|
| game | Copies the game's `USA` folder to a working folder | your GOG install |
| dc | Extracts the Director's Cut content | your PlayStation disc |
| extras | Cleans the clicks out of the footsteps, adds the ATMOSPHERE sounds and the Lost Brothers | this repository + your game |
| title | Sets "DREAMCAST EDITION" on the title picture | your game |
| movies | Converts the movies to the Dreamcast's format, 10 to 15 pictures a second | your game (and PlayStation disc) |
| sharp | Makes every room, character and menu picture at twice the size | your HD pack download |
| compile | Compiles the game | this repository |
| disc | Puts it all in a disc image, laid out so each room loads in one stretch | all of the above |

## Using the image

**CD-R.** Burn `re1.cdi` with a program that writes DiscJuggler images: ImgBurn with the padus
plug-in, DiscJuggler, or BootDreams. Burn slowly (4x to 16x) on good media. Any Dreamcast that
boots CD-Rs (most made before late 2000) will play it.

**Drive emulator.** Copy `re1.cdi` to the card as your device's instructions say.

**Emulator.** Flycast opens `re1.cdi` directly.

## Good to know

- **The rooms the HD pack has no picture for** (157 of 867) use the game's own picture unless
  you supply upscales with `-Upscales <folder>`: PNGs named `USA_<Stage>_<RCxxxx>.png` or
  `DC_<Stage>_<RCxxxx>.png` at four times the size (we used Real-ESRGAN x4plus).
- **Smoother movies.** If `tools\rife\rife-ncnn-vulkan-20221029-windows\rife-ncnn-vulkan.exe`
  exists beside the repository, the in-between pictures come from RIFE; without it, from ffmpeg,
  which is slower and ghosts a little on fast moves.
- **Another release of the game?** The Lost Brothers' files are rebuilt from the game's own
  files and check them first. If your copy differs, that step says which file and stops.
- **Saturn music and outfits** need files from a Sega Saturn disc and are not part of this
  script yet.

## If something goes wrong

Open an issue with the last lines the script printed and the step it was on. See
[the main page](../docs/DREAMCAST_EDITION.md) for reporting problems in the game itself.
