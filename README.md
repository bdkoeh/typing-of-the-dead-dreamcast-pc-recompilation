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

Version 1.0. The whole game plays, from the title screen to the staff credits.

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
| `es` | Spanish | `ñ` shows as `n`; opening `¿` and `¡` are left out |
| `de` | German | `ä ö ü ß` show and are typed as `ae oe ue ss` |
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

Limits, for now: accented letters are typed and shown as the plain letter
(`École` appears as `Ecole`), because the game's font has no accented glyphs
and it derives the keys from the letters it shows. Menus, the tutorial, voices
and the very first few two-letter warm-up words stay in English. The format,
including how to replace the quiz and boss lines (`@number` sections, optional
`script.txt`), is described at the top of `src/wordpack.c`.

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

## How it works

- **[dcrecomp](https://github.com/sp00nznet/dcrecomp)** (in `dcrecomp/`, patched —
  see [docs/dcrecomp-changes.md](docs/dcrecomp-changes.md)) translates SH-4 code
  to C functions ahead of time and supplies the Dreamcast hardware layer,
  including an ARM7 core that runs the game's real sound driver.
- The game is several programs: `1ST_READ.BIN`, two that load over part of it
  (`PRG.AFS`: the game proper and a test menu) and six per-chapter boss programs
  (`BOSS.AFS`). Each is recompiled separately (`tools/build_overlay.py`) and the
  right set is switched in when the game loads it from disc.
- `src/gfx_win32.c` — window, keyboard, and an OpenGL renderer for the PowerVR2
  display lists (no SDL or other libraries: Win32, WGL and winmm only).
- `src/main.c` — boot, the game's two interrupt dispatchers, and host-side
  support for the game's `setjmp`/`longjmp` use: its task scheduler unwinds with
  them, and its memory card library switches between cooperative threads with
  them, which get a Windows fiber each.
- `src/audio_win32.c` — 64-channel AICA mixer (PCM, ADPCM, looping, envelopes).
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

## Legal

This project is not affiliated with or endorsed by SEGA. *The Typing of the Dead*
is a trademark of SEGA. No copyrighted game material is distributed here: the
recompiled source, the disc files and the executable are produced on your
computer from your own copy and are excluded from version control — please do
not share them.

The code in this repository is licensed under the **GNU General Public License,
version 2** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)), the licence of
dcrecomp, which it builds on.
