# Known issues

What is known not to work, and why, so that it is not investigated twice.

## Mega Man (J) TAS desyncs at frame 23,348

- **Movie:** `mm-shinryuu,pirohiko,maru,finalfighter-megamanj.fm2`, 35,179 frames, recorded on
  FCEUX 2.2.0 with the old PPU. ROM: Rockman (J), mapper 2, md5 of the ROM data
  `8d5a61f42d92ee61d05083263a11fca1`.
- **What you see:** three stages play correctly. In the glitched start of Bomb Man's stage the
  run derails, and from about frame 24,000 the game sits there opening the weapon menu.
- **How far it is right:** up to frame 23,347 pnes matches FCEUX 2.6.6 on RAM at every frame, and
  on the CPU cycle and the interrupted instruction of every NMI.

### Why this movie is fragile

- The NMI handler updates the random number (`$46`) from `$0D`, a scratch variable of the main
  thread. The random numbers depend on which instruction each NMI interrupts, so the movie needs
  NMI timing that is exact to the cycle.
- In the glitched stage the game reads its level data through a pointer into the PPU registers
  (`LDA ($06),Y` at `$D932`, with `$06` = `$2012` or `$200E`). What `$2002`, `$2004` and `$2007`
  return becomes game state.

### Why it still fails

At frame 23,348 the game reads `$2007` while the picture is being drawn. FCEUX's old PPU returns
the byte at its rendering address at that pixel (`RefreshAddr`, which moves on tile by tile as
the line is drawn) and then advances that address the way the end of a line does. pnes draws a
frame once, at its end, and has no such address in the middle of a frame: the read gives `$10`
where FCEUX gives `$07`.

Fixing it means reproducing `RefreshLine`, `Fixit1`, `Fixit2` and `A2007` of FCEUX's `ppu.cpp`
for `$2007` access during rendering. The sprite 0 hit and sprite overflow bits of `$2002` are
read as data in the same stretch and were not compared, so more of the same kind may follow.

**Decision (2026-12-17): not fixed.** PPU state in the middle of a frame is what this design
gives up for its speed.

### What was fixed on the way

All of these were needed to get from frame 23,316 to frame 23,348, and are in the emulator now:

1. Every other frame is one PPU dot shorter, as in FCEUX, whether anything is drawn or not.
2. Sprite DMA takes 512 CPU cycles (FCEUX), not 513.
3. The NMI is taken where FCEUX takes it: 353 dots after the start of line 240.
4. The vblank flag can be read 12 dots before the NMI. The game leaves its boot loop on that.
5. Controller reads return `$40`/`$41`: the button, and what was on the bus.
6. Reading `$2002` or `$2007` leaves the value read on the PPU's bus, where reads of the
   write-only registers find it.
7. With FCEUX behaviour on (any FM2 movie turns it on), reading `$2004` returns that bus value
   and not the sprite memory, as FCEUX's old PPU does. Hardware gives the sprite memory, which
   stays the default.

### How it was found

Against FCEUX with Lua scripts, in three steps: RAM after every frame (finds the frame), the
CPU cycle and interrupted address at every NMI (finds a timing difference long before it shows),
and every instruction of the frames around a difference (names it). Guessing at timing did not
get anywhere; the traces did.
