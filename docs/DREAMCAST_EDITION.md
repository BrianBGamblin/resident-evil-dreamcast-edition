# Resident Evil: Dreamcast Edition

The 1996 Resident Evil, running on a real Sega Dreamcast from a burned CD-R, with things no
other version of the game has. It is an unofficial fan port, free, and built from a copy of the
game you already own.

If you have a Dreamcast and you like Resident Evil, this is the version made for you.

**This port stands on other people's work.** The game code is
[Eduardo Cruells' PC decompilation](https://github.com/ecruells/resident-evil-pc-decomp), and
SHARP PICTURES is made from the artwork of the
[Resident Evil Seamless HD Project](https://www.reshdp.com) and TeamX. They did the hard part.
The [credits](#credits) say exactly what each of them gave.

## Why you would want this one

**It is the whole game, on the console it never came out on.** Every room, enemy, cutscene,
movie, menu and ending of the 1997 PC release, playing from the disc drive with saves on your
memory card.

**It uses the Dreamcast, it does not just run on it.**

- **ATMOSPHERE.** Four levels, off to ULTRA. Lamps glow and flicker, a gunshot lights the room,
  characters take their light from the picture behind them, mist hangs in the right places. On
  ULTRA each room has its own echo, made by the Dreamcast's sound chip, the old house creaks and
  groans around you, and a lightning storm rolls past the windows. A few busy rooms can run
  slower with it on; the option says so, and you can turn it down or off at any time.
- **SHARP PICTURES.** Every room, character and menu at twice the detail, switchable in the
  options.
- **VMU HEARTBEAT.** Your condition as a live trace on the memory card's own screen.
- **VIBRATION.** The pack kicks with a shot and a hit.
- **Sound that suits a TV.** Music fades between rooms where the PC cut it dead, separate
  volumes for music, effects and dialogue, and stereo or mono.
- **Made for real televisions.** VGA at 480p, or 480i and 240p on TV cables, a flicker filter,
  and picture position and size controls for sets that cut the edges off.
- **Faster through the mansion.** The next room loads while its door opens, and you can end a
  door animation early if you want to.
- **Controls your way.** Swap A and B, swap the triggers, and run by pushing the stick all the
  way forward.

**It carries more than one version of the game.**

- **Director's Cut** content from the PlayStation release, when you build with that disc.
- **From the Sega Saturn release:** the Ticks in the underground, the second Tyrant in the lab,
  and the whole **Battle Game** (15 rooms, a set loadout, Zombie Wesker and a golden Tyrant),
  which opens after any ending.

**And one thing that is only here: THE LOST BROTHERS.** An optional scenario, off by default,
that puts two brothers in the mansion with their own voices and their own story. Finish the game
to find out how it ends.

Everything above is in **Dreamcast Options**, on the title screen and on the status screen
(press X). Every option can be turned off, down to a plain copy of the original game.

## What is not in it (yet)

We would rather you know before you build it.

- **Saturn music** and the **Saturn outfits for Chris and Jill** are wired up but need files
  from a Sega Saturn disc. We do not own one, so that path is untested. The two options stay
  hidden unless your build has the files.
- **Tested on one console.** A North American Dreamcast, on a Sony PVM and over VGA. Other
  regions and setups should work and have not been tried.
- **Not yet finished start to finish on a console**, though it has been played a long way in.
  See "How far it has been tested" below.
- **One sound report is unexplained.** In testing, a short crackle was heard at the very first
  start of a session and never again in that session. The test console has since shown a sound
  fault of its own on a cold start, so this may not be the disc at all. If you hear it, the
  PERFORMANCE METER (Tools) has a sound line; a photo of it helps.
- **Subtitles are not included.** The game can show every spoken line at the foot of the
  picture, but the text is Capcom's script, so it is not ours to hand out. The option stays
  empty unless you make the file yourself (`dc/root_tools/subs_transcribe.py`).
- **Sharp pictures need a download** you make yourself (see below). Without it the game uses
  the original pictures.

## How far it has been tested

A lot of play and testing has gone into this, on the emulator and on a real Dreamcast.

**Done**

- Every one of the game's rooms has been loaded and run on the emulator in automated sweeps,
  with both characters, watching memory, loading and sound.
- The endings, the results screen, the save after the ending, the credits and the Battle Game
  have each been run through on the emulator.
- Thirty test discs have been burned and played on a real console over two months.
- Jill's game has been played by hand on a real console from the first room deep into the
  game: the mansion, the courtyard and the guardhouse, with its cutscenes, saving, dying and
  starting again. Chris's game has been started, saved and loaded on the console too.

**Not done**

- A full playthrough by a person, from the first room to the credits, on real hardware.
- The last areas, the underground and the laboratory, have run on the emulator only.

So a problem that only shows up late in the game, on a real disc drive, is the kind we could
have missed. It is out now for the community to enjoy, and more players will find in a week
what two of us would find in a year.

## Found a problem? Please tell us

Enjoy it, and feel free to comment: reports, ideas and questions are all welcome, and a
report of something that stops you finishing the game goes to the front of the line.
Open an issue on this repository with:

1. **Where you were:** character, room, and what you had just done.
2. **What happened:** a freeze, a crash screen, a door that will not open, a sound or picture
   fault.
3. **A photo if you can.** If the game stops, it shows a screen with a short code; that photo
   usually tells us the exact line. For slowdowns and sound, turn on PERFORMANCE METER
   (Dreamcast Options, Tools) and photograph the top of the picture.
4. **Your setup:** console region, cable (VGA, RGB, composite), and whether you play from a
   CD-R or a drive emulator.
5. **Your save**, if the problem happens every time you load it.

Fixes and patches will come out from time to time, as updated builds you make the same way as
the first. If you can fix it
yourself, pull requests are just as welcome.

## What you need to build it

You supply the game. This project ships no Capcom data and no artwork from anyone else.

| You have | You get |
|---|---|
| The GOG release of Resident Evil (1997 PC version) | The full game with every Dreamcast feature, the Saturn enemies, the Battle Game and the Lost Brothers |
| ...and your own PlayStation *Director's Cut Dual Shock Ver.* disc (SLUS-00747) | Director's Cut content, and cleaner pictures in eleven of the movies |
| ...and the Resident Evil Seamless HD Project pack (your own download) | SHARP PICTURES |
| ...and your own Sega Saturn disc | Saturn music and outfits (untested) |

On your PC: DreamSDK, Python, ffmpeg, and either a CD-R burner or an optical drive emulator such
as GDEMU.

One script does the whole build: **[builder/README.md](../builder/README.md)** has the steps.
The game alone takes about ten minutes plus the movies; with the Director's Cut content and
SHARP PICTURES it took an hour on our PC.

## Credits

This disc exists because of a lot of people's work. Thank you to all of them.

### The work this port is built on

- **Eduardo Cruells**, for the PC decompilation. He rebuilt the whole 1997 game as readable
  source code, function by function, then added the Director's Cut and Saturn content, the
  research that documents them, and the asset tools this build uses. Every room, enemy and
  cutscene on this disc runs on his code. Without his project there is no port.
  [github.com/ecruells/resident-evil-pc-decomp](https://github.com/ecruells/resident-evil-pc-decomp)
- **The Resident Evil Seamless HD Project team** and **TeamX** (Resident Evil HD mod), for the
  artwork SHARP PICTURES is made from: every background, mask, character and menu they redrew.
  Their pack is not in this repository; you download it from them.
  [reshdp.com](https://www.reshdp.com)

### The port and everything else

- **Brian Gamblin (Gamblin Games) and Claude**, the Dreamcast port.
- **Brian Gamblin and Kyle Gamblin**, the Lost Brothers.
- **Real-ESRGAN**, which filled in the rooms the HD pack does not cover.
- **KallistiOS** and **DreamSDK**, the tools every Dreamcast homebrew stands on, and
  **Flycast**, where every build ran before it ever touched a disc.
- **The freesound.org contributors** whose public-domain recordings became the storm and the
  house: TRP, billgrip, hifijohn, mikala_oidua, audible-edge, Borgory, Takkyi, nicotep, Kinoton,
  poots, kyles, peridactyloptrix, Funky_Audio, dudehg, Rudmer_Rotteveel, qubodup and craigsmith.
  The full list with every recording is in `docs/atmos_sounds_sources.txt`.
- **simplewebp**, **stb_vorbis** and **stb_truetype**, compiled in; see
  `THIRD_PARTY_NOTICES.txt`.
- **Capcom**, for the game. 1996.

*The Lost Brothers found each other and returned to Raccoon City to start a metal band called
Titans Eve.*

## The fine print

This is an unofficial fan project. It is not made by, endorsed by or affiliated with Capcom or
Sega. Resident Evil is a trademark of Capcom. The port's source code is released under the GNU
GPL v3, the licence of the project it is built on. You must own the game to build it. It is
free and must stay free.
