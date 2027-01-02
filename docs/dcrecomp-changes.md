# Changes to dcrecomp

`dcrecomp/` is [sp00nznet/dcrecomp](https://github.com/sp00nznet/dcrecomp) at commit
`3c60e6f` (2026-10-20) plus the changes below, all made to get this game running.
They are general fixes and could go upstream. Eight files differ from upstream
(about 520 added lines).

## Recompiler (`tools/static_recompile.py`)

- **Functions that begin in a delay slot.** When a detected function start is the
  delay slot of the previous function's last instruction, the two are merged and
  the address becomes a mid-function entry. Before this, a `jsr`/`bsr` at the end
  of a chunk set `pc`/`pr` and then fell through without making the call (312
  cases in this game; one of them left the opaque display list switched off).
- Delay-slot instructions that are also branch targets get their own entry.
- A function prologue (callee-saved register pushes) is always code. Stray
  references from float data could mark the first instructions of a function
  that follows a literal pool as literals, dropping them (a missing register
  push in one enemy routine froze the game's scheduler a few minutes into
  chapter 2).
- Literal-pool detection, including literals that sit in an `rts` delay slot
  position, so data is not decoded as code.
- Instructions that control flow reaches from a function prologue are never
  literals. A float that decodes as `mov.l @(disp,PC)` could point at the code
  right behind a real pool and drop it (in the headless knight fights, the test
  for whether the knight was just hit: he attacked although the sentence was
  typed).
- `braf` jump tables are emitted as an inline `switch`.
- `mov.l @Rn+,Rn` keeps the loaded value, `mov.l Rn,@-Rn` stores the value from
  before the decrement, `shad`/`shld` use the low five bits of a negative count,
  `ftrc` saturates, `fsrra` of zero is infinity - all as `src/sh4_verify.c` has it.
- `fmac` rounds once; `fsca` gives exactly 0 and 1 on the axes.
- `stc`/`ldc` and their memory forms also handle SSR, SPC and the banked registers.

## Runtime (`src/recompiler/sh4_cpu.c`, `include/recompiler/sh4_cpu.h`)

- Interrupt delivery saves and restores the pending jump target (`cpu->pc`, the
  latch between `jsr @rN` and the dispatch after its delay slot), the store
  queues and `QACR`. An interrupt landing in a delay slot used to redirect the
  interrupted jump.
- Hooks: store-queue bursts, crash callback, memory watch.
- Outside Windows: the crash callback, a signal handler that prints the SH-4
  state and a `backtrace()` of the recompiled call chain, and
  `sh4_dump_native_stack` (all three existed for Windows only, so the core did
  not link anywhere else).
- Diagnostics behind environment variables (`DCRECOMP_SQHIST`, `DCRECOMP_SQCHK`,
  `DCRECOMP_WATCH`, with `DCRECOMP_WATCH_AFTER_MS` to skip the start of a run,
  and `DCRECOMP_SQDEST` for store-queue bursts into one texture).

## Hardware layer (`src/hal/`)

- The ROM font call (vector `0x8C0000B4`) takes its function number in r1; it
  was read from r7, so the font address request was never recognised. With
  `dcrecomp_romfont_hook` the front end answers it, and `dcrecomp_rom_data` /
  `_phys` / `_len` (in `sh4_cpu.c`) let it back a piece of the boot ROM area
  with bytes of its own. The game draws the name on the name entry screen from
  that font; the front end supplies a stand-in (Sega's font is not shipped).
- `dcrecomp_maple_kb_hook`, called before each keyboard read is answered, so the
  front end can present key presses in typed order, one per read.
- Maple replies carry the addresses the right way round: recipient (the host),
  then sender (the device, with a bit for each sub-device plugged into it). They
  were swapped, which a game only notices when it looks for a memory card.
- Maple command lists are walked by instruction: only a transfer has a frame
  after its header, a NOP is one word. Requests placed after NOPs were skipped.
- Memory card (`dc_maple_attach_vmu`): a VMU as a sub-device, 128 KB in a file,
  with media info, block read, phased block write and write-complete. The screen
  and clock functions answer but do nothing.
- The controller's device description uses the real layout (function data,
  area code, name, licence, currents).
- Maple keyboard device (`DCRECOMP_KBLAT` logs when a key first reaches the game's bus read).
- GD-ROM: raw track files mounted by frame address; read hook.
- AICA: register read/write hooks so an external mixer can follow channel state.
- PVR2 tile accelerator: packet hook for an external renderer; CH2-DMA logging.
- `CMakeLists.txt`: `DCRECOMP_EXTERNAL_BACKEND` to build the core without the
  SDL2 platform layer. With gcc or clang: `-fno-strict-aliasing -fwrapv` in
  place of `-ffast-math`.
