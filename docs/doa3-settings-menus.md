# DOA3 menus that open PC Settings

`recomp-runtime/menu_settings.c` adds a row to three of the game's menus and
gives the page (`pc_settings_menu.cpp`) the game's plates, backdrop and
sounds. Every address was read from disassembly of the three XBEs side by
side (Japan 3.1 from USA 3.0 by structure, Europe 3.2 from Japan 3.1 by
aligned code) and then checked in the running game. The file's enum has the
full list, data included.

## Wrapped functions

Each is wrapped whole: the hook runs the game's own body, or answers a press
on the runner's row in its place.

| Function | USA 3.0 | Japan 3.1 | Europe 3.2 |
|---|---|---|---|
| Options: draw the top list | `0x000bf180` | `0x000c9e40` | `0x000c9ec0` |
| Options: a frame's input and help line | `0x000bbc80` | `0x000c0570` | `0x000c07e0` |
| Pause: open | `0x000814b0` | `0x00089d80` | `0x00089ec0` |
| Pause: a frame's input | `0x00081530` | `0x00089e00` | `0x00089f40` |
| Pause: draw | `0x00054fb0` | `0x000574e0` | `0x00057400` |
| Sparring menu: a frame's input | `0x00162a90` | `0x00189750` | `0x0018a0b0` |
| Sparring menu: draw | `0x00161ca0` | `0x00185790` | `0x001860f0` |
| Help line | `0x000568a0` | `0x0005ac50` | `0x0005a960` |

USA passes arguments on the stack. Japan and Europe come from a later
compiler and pass most of them in registers; each call in the file names the
ones its function reads.

## Options

The top page's rows come from a table of counts, one byte a page
(`OPTIONS_COUNTS`), which the runner raises by one. The list draws the disc's
rows, eight in USA and Japan and seven in Europe, from a table of sprite ids.
PC SETTINGS borrows the last one's sprite records for that call and Exit is
drawn again on the row below, with the backdrop's band and line carried on to
it. The game takes any row past its cases as Exit, so Exit needs no code; its
help line is set by hand.

## The fight's pause menu

The menu walks one of two lists of four ids ended by `0xff`
(`PAUSE_LIST`, `PAUSE_COUNT`). The runner copies the chosen list into its own
memory with id `0x0e`, which the menu's switch ignores, before QUIT. The game
labels rows by position, so QUICK SETTINGS takes QUIT's label for the call
and QUIT is drawn again below. In USA the labels are pictures and the yes or
no after QUIT finds it by position, so the row reads 3 for that one call; in
Japan and Europe the labels are text and the list decides.

## Sparring's menu

Its nine rows are fixed in the code, so QUICK SETTINGS is a tenth, below
QUIT. The game's row variable stays on QUIT while the runner remembers that
the tenth is chosen; a step past either end of the list stops on it.

## Labels

The menus' words are pictures. `cut_pc` and `cut_quick` copy letters out of
other words on the disc into one 256 by 64 A8 texture in the runner's memory
the first time a menu draws, and a sprite record points at it only for the
length of one draw call. No art is in the source or the repository, only the
columns each letter starts at. A word whose sprite is not the measured size,
as on a modified disc, leaves that menu as the disc has it.

USA has no K among those words, so one is drawn, and its G is a C with a bar.
Japan and Europe have every letter. Their glow behind the chosen row is a
palette picture, so the runner blurs its word into the same palette.

## The page

It draws at the start of the frame's 2D pass
([game lettering](doa3-hud-text.md)): it empties the list the game queued,
which drops the menu or the HUD under it, and queues its own. A frame without
a 2D pass (a movie, a loading screen) has the runner's overlay instead, with
the same layout. Online the page is always the overlay, because the game's
memory must match the peer's.

## What a session sees

The rows are only there offline. Online, in a replay, in an input log and in
SyncTest the menus are the disc's. The runner takes the same guest memory in
every mode, so both sides of a session boot with one heap layout.
