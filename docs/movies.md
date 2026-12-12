# Input movies (replays)

SameBoy Qt can record and replay an input movie: a start state plus player 1's
joypad state for every frame. Movies come from the app (File > Record Movie…)
or from scripts that drive the same SameBoy core without a window
(`tools/movie`).

## Playing a movie

Open the ROM the movie was made for, then **File > Play Movie…** and choose the
`.sbmovie` file. From the command line (macOS):

```sh
sameboy-qt.app/Contents/MacOS/sameboy-qt pokegreen.gb --movie pokegreen.sbmovie
```

- The movie checks the ROM's SHA-256 and refuses another ROM.
- The window switches to the movie's hardware model if it differs (for that
  window only; Preferences are unchanged) and loads the movie's start state.
- During playback, keyboard, controller and script input are ignored. Pause,
  turbo and slow motion still work; rewind does not.
- **File > Stop Movie**, Reset, loading a state or hot swapping stops playback;
  the game then continues under live input. It also continues that way when
  the movie ends (the status bar says so).
- From the moment a movie starts, the window never writes the cartridge's
  battery save, so a movie cannot overwrite your `.sav`. Open the ROM again to
  return to normal saving.
- A movie made with another SameBoy core (see `core` below), or with none
  recorded, asks before it plays: it may go out of sync.
- While a movie plays or records, a cartridge clock (MBC3, HuC3, TPP1) counts
  emulated time instead of following the computer's clock, so clock games
  replay the same; Preferences > Real Time Clock applies again afterwards.

## Recording a movie

- **File > Record Movie…** records from the current moment;
  **File > Record Movie from Power On…** resets the game first and starts once
  the boot ROM has handed over to the cartridge (a state never holds the boot
  ROM itself). **File > Finish Movie Recording** saves the file.
- What is recorded is the joypad player 1's game actually receives each frame,
  autofire and stick directions included. Players 2–4 are not recorded.
- Pause, turbo and slow motion are fine while recording; they change only how
  fast real time passes.
- Anything a replay could not repeat ends the recording and saves what came
  before it: Reset, loading a state, hot swapping, opening another ROM or
  closing the window, and also rewind, connecting a link cable, turning cheats
  on, forcing the CPU frequency, or the debugger stopping in the middle of a
  frame. The status bar says why it ended.
- Recording refuses to start while a movie plays, with cheats on, with a link
  cable connected or with a forced CPU frequency. Memory edits (memory viewer,
  the debug interface) are not tracked; avoid them while recording.

## Writing a movie

`tools/movie/sbmovie.py` wraps `libsameboy-movie` (built with the app, in the
build folder). A frame there is exactly one frame of the app's emulation loop:
set the joypad, run the core to the next vblank. The core starts from a fixed
power-on (seeded RAM), runs the boot ROM of the model SameBoy Qt picks for the
ROM, and the movie starts from that point as a state.

```python
from sbmovie import Core
core = Core("game.gb")       # model and boot ROM as SameBoy Qt's "Automatic"
core.run(120)                # 120 frames, no buttons
core.press("start")          # 2 frames held, 2 released
core.run(16, "up")           # buttons can be combined: "a+b", or several names
print(core[0xd2dd])          # read memory (no side effects)
mark = core.checkpoint(); ...; core.restore(mark)   # try something, rewind
core.write("game.sbmovie")
```

Restoring a checkpoint also drops the input recorded after it, so a script can
search (for a wait that avoids an encounter, say) and keep only what worked.
Replay the finished movie in a fresh core (`sbmovie.replay`) to check it, as
`pokegreen_select_bug.py` does.

`Core(rom, state=…)` starts from a SameBoy state instead, such as one SameBoy Qt
saved (`game.s1`); the state's model is used. `Core(rom, battery=…)` powers on
with a `.sav`. A movie from such a core starts at that point.

## Debugging from scripts

The same library is a windowless debugger, for testing translations, patches and
glitches without opening the app. Everything below works on any core:

```python
core = Core("game.gb", state="game.s1")
core.regs()                          # af bc de hl sp pc, a..l, rom_bank, wram_bank, sram_bank
core.watch("exec", 0x5776, bank=5, stop=True)       # a breakpoint in ROM bank 5
core.run(600)                        # returns early at the breakpoint (core.stopped)
core.hits()                          # each hit: frame, address, bank, value, pc, registers, stack
core.watch("read+write", 0xa000, 0xbfff, bank=0)    # cartridge RAM bank 0 accesses
core.until_pc(0x0150)                # run until an address executes (None if it never does)
core.trace_enable(); core.run(1); core.trace(64)    # the last executed bank:address pairs
core.profile(60)                     # busiest 16-byte ROM blocks over 60 frames
core.call(0x3a4c, a=5, hl=0xc000)    # call a routine; registers come back when it returns
core.call(0x0008, a=0x0f, hl=0x733f) # a far call through a game's own FarCall routine
core.poke(0xd109, 0x10)              # write memory (MBC registers included)
core.set_regs(pc=0x150)
core.connect_printer(); core.printout("paper.png")
core.save_battery("game.sav"); core.screenshot("now.png"); core.stuck()
link = Link(Core("red.gb", battery="red.sav"), Core("blue.gb", battery="blue.sav"))
link.set_keys("a"); link.run(60)     # two consoles on a link cable, in lockstep
```

- Watches never change the game. A stop watch ends the frame right after the
  instruction (or access) that hit; the next `frame()` with the same keys
  finishes it, and the movie stays valid.
- Writes, register changes, calls, a link, a state loaded after input, and
  changing keys in the middle of a frame do change the game: the core is then
  *altered* and `write()` refuses to make a movie of it, since its inputs alone
  could not replay it. Use a separate core (or a checkpoint) for experiments.
- An execute hit's `pc` is the instruction; for reads and writes it is the CPU's
  PC during the access. At most 65536 hits queue between `hits()` calls
  (`watch_count()` keeps counting).
- Game-specific helpers (a game's FarCall, its RAM layout, its menus) belong in
  the scripts of that game's project, on top of this library: point
  `SAMEBOY_MOVIE_LIB` at the built library.

### Example: Pocket Monsters Green, select glitch

```sh
python3 tools/movie/pokegreen_select_bug.py pokegreen.gb pokegreen.sbmovie
```

It plays the CHS build of Green (pokegreen.gb) from a new game to the Hall of Fame with
the Japanese Red/Green select glitch ("Dokokashira door glitch", Method #3 on
Glitch City), using no debug-build feature:

1. Potion from the bedroom PC, a starter, the rival battle (fought normally),
   Oak's Parcel from the Viridian Mart.
2. Bag: SELECT on item 2, then B, B. The swap index stays 2.
3. A wild battle on the last row of Route 1: POKéMON, A on the first Pokémon
   (it swaps with the missing second one), B, FIGHT, B, RUN.
4. Into Oak's Lab. Every fourth step the glitched party's poison lowers the
   destination of the right exit mat from $FF; after 548 steps there (137
   ticks) it is the Hall of Fame. Dismiss the "fainted" messages on the way.
5. Step onto the right mat and press down: Hall of Fame, credits, THE END.

The movie is about 43,000 frames (12 minutes).

## File format

UTF-8 text, version 1:

```
SameBoyQtMovie 1
sameboy-qt 0.2.0
core <SameBoy core commit>
rom-sha256 <hex>
model sgb2
frames <count>
description <optional, one line>
state <base64 of a SameBoy save state>
input
<count> <keys as two hex digits>
...
```

Input lines are runs: `<count>` frames with the same keys. Keys are the core's
mask: right 01, left 02, up 04, down 08, A 10, B 20, select 40, start 80.
Unknown header lines are ignored.

`sameboy-qt` is the app version that wrote the movie and `core` the commit of the
SameBoy core it ran on (the pinned submodule; both the app and
`libsameboy-movie` write their own). Movies follow the core exactly, so they
stay valid only with the same core and the same ROM.
