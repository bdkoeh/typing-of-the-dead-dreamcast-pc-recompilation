# The Typing of the Dead — Dreamcast to PC static recompilation

A **native Windows build of *The Typing of the Dead*** (Sega Dreamcast, US release),
made by statically recompiling the game's SH-4 machine code to C. It is **not an
emulator**: the game's own code runs directly on your PC's processor, with a small
OpenGL renderer, your PC keyboard standing in for the Dreamcast keyboard, and a
software mixer for the Dreamcast sound chip.

**You must bring your own disc image.** This repository contains no game code, no
game data and no executable. A setup script translates *your* copy of the game on
your machine.

![Chapter 1 gameplay](docs/screenshots/gameplay-1.png)
![Chapter 1 gameplay](docs/screenshots/gameplay-2.png)

## Status

Version 1.1. The whole game plays, from the title screen to the staff credits.

| | |
| --- | --- |
| Boot, title, menus, chapter select | Working |
| Chapters 1–6, all bosses, the ending and the credits | Played through by an automatic typist in unattended runs: chapters 1 to 5 in one sitting at full speed, chapter 6 and the ending at half game speed (the automatic typist is too slow for the last chapter at full speed) |
| Graphics | 60 fps at window resolution, fullscreen, depth-sorted translucency, back-face culling, distance fog. The game sends no shadow volumes, so none are drawn |
| Keyboard | Working (PC keyboard is presented as the Dreamcast keyboard). Measured 48–65 ms from key down to the letter on screen, of which 48 ms (3 frames) is inside the game's own code |
| Sound | Music, voices and effects through a software AICA mixer. Missing: DSP effects (reverb). Still being checked |
| Saving | Working. The game saves to a virtual memory card (a VMU in the controller in port C, where the game asks for it), kept in `save\memcard.bin` |

Tested only with the **US release, product MK-51144, version V1.004**, as a GDI
dump. Other regions and versions will most likely not work without changes.

## What you need

- Windows 10 or 11, 64-bit, with a graphics driver that supports OpenGL 3.3
- Your own GDI dump of the game (a `.gdi` file and its track files)
- [Visual Studio Build Tools 2022 or newer](https://visualstudio.microsoft.com/downloads/)
  with the *Desktop development with C++* workload (this includes CMake and Ninja)
- [Python 3.9+](https://www.python.org/)
- About 3 GB of free disk space

## Build

```
git clone https://github.com/bdkoeh/typing-of-the-dead-dreamcast-pc-recompilation
cd typing-of-the-dead-dreamcast-pc-recompilation
python tools\setup.py "D:\path\to\folder with the .gdi"
```

Setup takes roughly 20–30 minutes and does three things, all locally:

1. **disc** — copies the dump's data tracks to `disc\gdi` and extracts the three
   program files the recompiler reads.
2. **recompile** — translates the game's SH-4 code to C (about 300 MB of generated
   source in `src\game`).
3. **build** — compiles everything into `bin\totd.exe`.

Each step can be repeated alone with `--only disc`, `--only recompile` or
`--only build`.

## Play

Double-click `play.cmd`. A log is written to `build\play.log`.

| Key | Action |
| --- | --- |
| Enter | Start, confirm, skip cutscene |
| Letters, digits, punctuation | Type |
| Arrow keys | Menus |
| F1 | Settings menu (pauses the game) |
| F11 or Alt+Enter | Fullscreen |
| F9 | Pause / resume (the game also pauses by itself when another window is in front) |
| F10 | Mute |
| Ctrl+Up / Ctrl+Down | Volume |
| F12 | Screenshot to `screenshots\` |
| Alt+F4 | Quit |

### Saves and settings

The game saves the way it does on a Dreamcast: at start-up it looks for a memory
card, offers to create its save file (22 blocks), and loads it on later runs.
The card is the file `save\memcard.bin` (a 128 KB VMU image); copy it to back up
your progress. `TOTD_MEMCARD=path`
uses another file and `TOTD_MEMCARD=none` plays without a card.

`save\settings.ini` keeps fullscreen, volume, mute, window size and whether to
pause when the window loses focus. The game writes it; edit it while the game is
closed.

## Settings menu

Press F1 in the game. The game pauses and a panel opens with five pages:

| Page | What is on it |
|---|---|
| Game | Words to type (word pack), accented letters, chapter 6 unlocked, game speed, two keyboards, typing log, player profile |
| Display | Window mode, window size (640 x 480 and its multiples), aspect ratio, anti-aliasing, texture sharpness (anisotropic filtering), vertical sync, frame rate in the title bar |
| Sound | Volume, sound on or muted |
| System | Pause in the background, open the save / word pack / screenshots folder, restore default settings, quit |
| Keys | The keys listed above, to look up |

Up and Down choose a line, Left and Right change it, Enter presses a button,
Q and E (or Tab) turn the page, Esc or F1 goes back to the game. The line under
the list says what the highlighted option does, and whether it only takes
effect the next time the game starts. Everything else applies at once.
Everything in the menu is also a line in `save\settings.ini`.

## Chapter 6 from the start

The chapter select screen normally shows chapter 6 as "can't play" until the
game has been finished once. `all_chapters = 1` in `save\settings.ini` lets you
pick it straight away. Off by default; it changes nothing in your save.

## Widescreen (experimental)

`widescreen = 1` (or the line in the F1 menu) fills a wide window or screen
instead of leaving black bars at the sides. Off by default.

The game's own camera is told the picture is wider, so you see more of the
scene to the left and right, at the right proportions: nothing is stretched or
cropped in 3D. Word boxes, the HUD and subtitles keep their shape. Full-screen
pictures (menu backdrops, the title, fades) are stretched to cover the wider
picture. Any shape from 4:3 to 21:9 works; it follows the window.

Known rough edges: some 2D pieces may sit a little off where the game meant
them, and scenes were built for 4:3, so now and then something pops in at the
sides. Subtitles are spaced out more than they should be, and a very long
line can run off both edges. Tested unattended through the first five minutes
of chapters 1 to 5 at 16:9.

## Picture, speed and profiles

Three more lines in `save\settings.ini`:

- `antialiasing = 2` (the default) draws the game at twice the window's size
  and scales it down, which smooths the jagged edges of models and text.
  `antialiasing = 1` turns it off, for a slow graphics card.
- `game_speed = 100` is the game's own pace. Lower it (down to 50) to slow the
  zombies for practice; up to 150 makes it harder. The game is slowed by
  showing fewer frames a second, so low values look less smooth, and music and
  voices keep their own pace.
- `profile = name` gives a player their own save and typing log
  (`save\memcard-name.bin`, `save\typing-log-name.csv`). Leave it empty for the
  plain files.

## Typing log

The game keeps a record of your typing in two files you can open in a
spreadsheet:

- `save\typing-log.csv`: one line per finished word, with the time it took you
  to start it (`reaction_ms`), the time from its first letter to its last
  (`typing_ms`) and the speed in words per minute.
- `save\typing-sessions.csv`: one line per session, written when you close the
  game: minutes spent typing, words, letters, keys pressed, accuracy, overall
  words per minute, and the word that took longest.

Speed counts five letters as a word, over the time there was something on
screen to type. Accuracy is letters the game accepted out of keys pressed in
that time. Only player 1 is recorded. Set `typing_log = 0` in
`save\settings.ini` to turn it off.

## Other languages (word packs)

The words you type can be swapped for another language without touching the
disc image. A word pack is a folder under `lang\`; choose one in
`save\settings.ini`:

    language = fr

Six packs come with the port:

| `language =` | Language | Notes |
|---|---|---|
| `fr` | French | |
| `es` | Spanish | opening `¿` and `¡` are left out |
| `de` | German | `ä ö ü` are typed as `a o u`; `ß` shows and is typed as `ss` |
| `it` | Italian | |
| `pt` | Portuguese | |
| `ja` | Japanese | romaji, typed on a Latin keyboard (`Arigatou`); the disc's font has no kana |

Each pack has two files. `lang\fr\words.txt` holds about 4,700 words and
phrases; each line is one entry, and the game sorts them into its dictionaries
by difficulty when it starts, so you can add your own lines freely.
`lang\fr\script.txt` holds the quiz and boss lines, in the game's own order.
Set `language = en` (or delete the line) to go back to the disc's words.

The packs were written for this port and have not been proofread by native
speakers; corrections are welcome.

Accented letters are shown with their accent and typed as the plain letter:
`École` is typed `Ecole`, `mañana` is typed `manana`. The game's font has no
accented letters, so the port draws them itself from the game's own letters
(acute, grave, circumflex, diaeresis, tilde, cedilla and ring, on capitals
too). `accents = 0` in `save\settings.ini` shows the plain letters instead, as
versions up to 1.1 did; German then writes `ae oe ue`.

Limits, for now: menus, the tutorial, voices
and the very first few two-letter warm-up words stay in English. The format,
including how to replace the quiz and boss lines (`@number` sections, optional
`script.txt`), is described at the top of `src/wordpack.c`.

### Monkeytype lists and lists of your own

`tools\monkeytype_pack.py` makes a pack from any [Monkeytype](https://github.com/monkeytypegame/monkeytype)
word list, or from a text file of your own with one word on each line:

    python tools\monkeytype_pack.py --list english
    python tools\monkeytype_pack.py english_1k
    python tools\monkeytype_pack.py my_words.txt

The first shows the list names that contain "english", the others write
`lang\mt_english_1k\` and `lang\mt_my_words\`. Pick the pack with F1 in the game
or with `language = mt_english_1k`; it loads the next time the game starts.

A word list only reaches the game's easier dictionaries, so the harder ones are
filled the way a Monkeytype test is, with runs of words from the list
(`point school move general`). `--seed 2` gives different runs, `--capital`
starts each entry with a capital letter, `--per-band 300` makes a bigger pack.
Lists in other alphabets cannot be used: the game's font has Latin letters,
digits and a little punctuation, and entries with anything else (the `_` and
brackets of the code lists, for example) are left out. The quiz and boss lines,
and the game's themed word sets, stay in English.

Monkeytype's lists are downloaded to your machine when you run the tool. They
belong to Monkeytype (GPL-3.0) and are not part of this repository; `lang\mt_*`
is ignored by git.

## Two players

Plug in a second keyboard and set this in `save\settings.ini`:

    two_keyboards = 1

The first keyboard a key is pressed on becomes player 1's, the second one
player 2's, until the game is closed. Player 2 joins the way the Dreamcast game
has it: press Enter on the second keyboard while the game shows
"PRESS ENTER KEY" on player 2's side. F9 to F12 and the other window keys work
from either keyboard. Leave the setting at 0 with one keyboard: some keyboards
show up to Windows as more than one device, and would split themselves between
the two players.

## Linux (experimental)

The port started on Windows and that is the only system it has been played
on. The code is now split so that everything outside one platform file is
the same everywhere, and there are two Linux builds. What is known today:

| | |
| --- | --- |
| Game code on Linux (64-bit x86) | **Works, headless.** Built with gcc 13 on Ubuntu 24.04 (under WSL). The unattended run boots, reaches chapter 1, and the automatic typist plays it at 60 frames a second; the game creates its save on the memory card and the typing log is written |
| Window, picture, keyboard, sound (SDL2) | **Written, never compiled or run.** `src/plat_sdl2.c` was written without SDL2 installed. Expect it to need fixes |
| Steam Deck | Not tried. It needs the SDL2 build, and a keyboard |
| Two keyboards | Not on Linux yet |
| ARM and other processors | Not tried |
| `tools/setup.py` on Linux | The disc and recompile steps are plain Python and should work, but have not been run on Linux; the check above used game code generated on Windows |

To build, install a compiler, CMake and (for a window and sound) SDL2:

```
sudo apt install build-essential cmake ninja-build libsdl2-dev libgl1 python3
```

then, with your dump set up as in [Build](#build) (`python3 tools/setup.py "/path/to/folder with the .gdi"`
does all three steps, or copy `disc/`, `src/game/` and `include/game/` from a
Windows setup of the same version of this port):

```
./build.sh
bin/totd disc
```

`build.sh` uses SDL2 if CMake finds it and says which it picked
(`Platform layer: SDL2` or `headless`). `./build.sh -DTOTD_HEADLESS=ON` forces
the headless build, which has no window, draws nothing and opens no sound
device: it is for checking the game's code, with the test switches below, for
example

```
TOTD_MUTE=1 TOTD_AUTOPLAY=1 TOTD_QUIT_MS=120000 bin/totd disc
```

Run the game from the repository's folder: `save/`, `lang/` and `screenshots/`
are looked up there. The keys, the F1 menu, `save/settings.ini` and the
memory card file are the same as on Windows.
The F1 menu is drawn with a small built-in font.
The game needs a large stack and makes its own (512 MB of address space, of
which little is used; `TOTD_STACK_MB=256` changes it), so `ulimit -s` does not
matter.

## How it works

- **[dcrecomp](https://github.com/sp00nznet/dcrecomp)** (in `dcrecomp/`, patched —
  see [docs/dcrecomp-changes.md](docs/dcrecomp-changes.md)) translates SH-4 code
  to C functions ahead of time and supplies the Dreamcast hardware layer,
  including an ARM7 core that runs the game's real sound driver.
- The game is several programs: `1ST_READ.BIN`, two that load over part of it
  (`PRG.AFS`: the game proper and a test menu) and six per-chapter boss programs
  (`BOSS.AFS`). Each is recompiled separately (`tools/build_overlay.py`) and the
  right set is switched in when the game loads it from disc.
- `src/gfx.c` — keyboard queue, settings, and an OpenGL renderer for the PowerVR2
  display lists.
- `src/plat.h` — what the port asks of the operating system: a window with an
  OpenGL context, key events, a clock, threads, an audio device. On Windows that
  is `src/plat_win32.c` and `src/audio_win32.c` (no SDL or other libraries:
  Win32, WGL and winmm only); on Linux `src/plat_posix.c` with `src/plat_sdl2.c`
  or `src/plat_headless.c`.
- `src/main.c` — boot, the game's two interrupt dispatchers, and host-side
  support for the game's `setjmp`/`longjmp` use: its task scheduler unwinds with
  them, and its memory card library switches between cooperative threads with
  them, which get a Windows fiber each (a `ucontext` on Linux).
- `src/audio.c` — 64-channel AICA mixer (PCM, ADPCM, looping, envelopes).
- `src/sh4_verify.c` — a differential checker that runs recompiled functions
  against a reference interpreter, used to find recompiler bugs.
- `entries.txt` — addresses of functions that are only reached through pointers,
  which the recompiler cannot discover by itself.

## Debugging switches

Set as environment variables before starting `bin\totd.exe disc`:

| Variable | Effect |
| --- | --- |
| `TOTD_AUTOPLAY=1` | Auto-typist: reads the words the game asks for and types them (for unattended testing) |
| `TOTD_HIDDEN=1` | No window; render off-screen |
| `TOTD_AUTOPLAY_IDLE=28,04,52` | Keys (HID codes, hex) the auto-typist cycles through when there is nothing to type |
| `TOTD_AUTOPLAY_BURST=1` | Auto-typist sends each word at once through the real key queue (tests fast typing) |
| `TOTD_LATENCY=1` | Print, for each key, the time from key down to the game accepting the letter and to the frame being presented |
| `TOTD_SHOT_MS=30000,60000` | Save screenshots (PPM) to `build\shots` at these times; `tools\shots.py` converts them to PNG |
| `TOTD_KEYS=9000:28,12000:0B` | Scripted key presses: `time_ms:HID code in hex` |
| `TOTD_MUTE=1`, `TOTD_WAV=file`, `TOTD_AUDIOLOG=1` | Sound off, record the mix, log channel activity |
| `TOTD_PERF=1` | Per-frame timing |
| `TOTD_VERIFY=leaf` | Differential verification of leaf functions (`all`, `abi` also exist; slow) |
| `TOTD_MEMCARD=file` | Memory card image to use (`none` for no card); `DCRECOMP_VMULOG=1` logs every card command |
| `TOTD_CULL=0` | Draw back faces too (culling off) |
| `TOTD_NOSORT=1` | Draw translucent polygons in submission order |
| `TOTD_NOFOG=1`, `TOTD_OLDDEPTH=1` | Fog off; depth test as each polygon asks instead of the chip's fixed rule for sorted polygons |
| `TOTD_RULES=1` | Every 30 seconds, count the depth tests, fog modes and shadow settings the game used |
| `TOTD_AUTOPLAY_PRE=4F,4F,28` | Keys the auto-typist cycles through before the first word (to pick a chapter) |
| `TOTD_SPEED_AFTER=40000:50` | Change the game speed (percent) at this time in ms |
| `TOTD_POKE=5000:8C2C08E0:5:4:40000` | Write a value into game memory every frame: `from_ms:address:value[:bytes[:until_ms]]`, hex |
| `TOTD_RAMDUMP=1` | Save the 16 MB of game memory with every screenshot |
| `TOTD_WIDE=1.3333` | Widescreen in a hidden test run: how much wider than 4:3 the picture is |
| `TOTD_TEXDUMP=1` | Save every texture the game uses to `build\tex` |
| `TOTD_TASTACK_TCW=tcw:ms:n` | After `ms`, print the game's call chain for the first `n` sprites or polygons drawn with texture word `tcw` (hex): finds the code that draws one thing on screen |
| `TOTD_FONTLOG=1`, `TOTD_WIDELOG=40` | Log every 16x32 letter texture the first two frames it is drawn; log the flat 2D groups of every 40th frame (widescreen work) |
| `TOTD_MENU_TEST=40,39`, `TOTD_MENU_AT=60000` | Settings menu tests: press these keys and save `build\menu.bmp`; open the menu at this time and save the window to `build\menu_window.ppm` |

## Regression runs

`tools\regress.py` plays the game unattended (hidden, muted, auto-typist) and tells you whether a new build still behaves like one you trust.
It needs only Python; everything it writes goes to `build\regress`, which git ignores.

- `python tools\regress.py record --card finished.bin` plays every scenario twice with the current `bin\totd.exe` and stores a baseline: small grey thumbnails of the screenshots plus counts (about 11 minutes).
- `python tools\regress.py check --card finished.bin` plays them once more, prints a table and exits with 0 (pass) or 1 (fail); on a failure it writes `differences.png`, baseline left and this run right (about 6 minutes).
- Scenarios: `boot` (fresh memory card, the first 60 seconds: notices, logos, title, start of chapter 1) and five minutes each of chapters 1, 3 and 5 picked in Original mode (`--chapters`, `--minutes`).
- Chapters above 1 need a memory card image on which they are unlocked. Bring your own finished save (`--card`; the tool only ever uses a copy); without one those chapters are skipped with a message.
- Pictures are compared only up to the first word of a scenario, and only where the two recordings agreed. Play itself differs from run to run, so it is judged by words typed, frame rate (at least 55), blank frames, new error lines in the log and the time of the first word; its pictures only get a similarity figure.
- Scripted keys go by the clock, so a busy PC (a build, other games) can make a run miss a menu. A failed scenario is played a second time before it counts (`pass*` in the table); use a quiet machine for `record`.
- What it catches: hangs, crashes, slowdowns, a broken menu or start-up flow, words no longer appearing, and a boss taking sentences away before they can be typed (the chapter 1 run reaches the knight). What it does not: subtle changes to the 3D picture during play (turning fog, culling or sorting off all still pass).
- `--env NAME=VALUE` passes a debugging switch to the game, `--exe` tests another build, `--verbose` lists every screenshot.

## Legal

This project is not affiliated with or endorsed by SEGA. *The Typing of the Dead*
is a trademark of SEGA. No copyrighted game material is distributed here: the
recompiled source, the disc files and the executable are produced on your
computer from your own copy and are excluded from version control — please do
not share them.

The code in this repository is licensed under the **GNU General Public License,
version 2** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)), the licence of
dcrecomp, which it builds on.
