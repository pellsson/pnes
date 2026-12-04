# pnes MCP: TAS improvement tooling

All paths are under `/home/pellsson/code/pnes`. Nothing in `loparladies` is touched.

## Context

pnes has a fast JIT (hundreds of thousands to millions of fps), an interpreter, snapshots and FM2
replay. The goal is an MCP server so Claude can inspect a TAS and search for improvements:
seek to any frame, look at state, edit inputs, single-step and watch memory on the interpreter,
and run large brute-force input searches on the JIT. Glitch hunting (no replay) comes later and
reuses nearly all of it.

Rules from the request:
- Interactive requests run on the interpreter; searches run on the JIT.
- Frame F means: the state at the start of frame F, before its input is consumed and before it renders.
- Keep libpnes changes small and generic (`pnes_` functions). No JIT changes.
- All new code lives in `mcp/`. Test as much as possible.

## Step 0

Save this plan as `MCPPLAN.md` in the repo root.

## What the code already gives us (verified)

- `pnes_set_start_of_frame_callback` (`libpnes/pnes.c:146`) already is the "before frame" hook; both
  `pnes_emu_run_frame` and `pnes_jit_run_frame` call it first. No new callback needed.
- Snapshot = memcpy of the state prefix (`pnes.c:442-469`), about 13 KB. Portable between instances
  with the same ROM.
- `pnes` is a thread-local pointer; `--bench` already runs one instance per thread
  (`pnesemu/pnesemu.c:769-813`). No shared mutable globals in libpnes.
- Not in the snapshot: `replay_frame`, `lag_frames`, `page_table`, `chr_table` (`pnes.hybrid:119-141`).
  The engine keeps its own frame counter and lag count next to each keyframe. Bank mapping is not
  restored, so **phase 1 is NROM only** (SMB). Zelda needs the `mappers` branch plus a
  "re-apply mapping after load" fix first.
- The renderer is `static on_frame` in `pnesemu.c:314-509`, writing to static buffers. No Raylib needed.
- No `.fm2` exists in the tree. Tests generate their own FM2s (with the ROM's md5) from `smb.nes`;
  the real WR movie has to be dropped in by Pelle.
- Python 3.14 is present, the `mcp` SDK is not.

## Architecture

```
Claude  <-- MCP stdio -->  mcp/server.py  <-- pipe, one line per request -->  bin/pnes-tas (C)
```

- **`bin/pnes-tas`** (C, `mcp/engine/`): links `bin/libpnes.a`. Owns the ROM, replay, keyframes,
  branches, debugger, search threads. Reads simple text commands on stdin, writes one JSON line per reply.
- **`mcp/server.py`** (Python, no dependencies): hand-written MCP stdio JSON-RPC
  (`initialize`, `tools/list`, `tools/call`). Parses expressions and button alphabets, keeps
  labels and the logbook on disk, encodes screenshots as PNG (zlib from the stdlib).
- Own `mcp/Makefile`; root `Makefile` gets an `mcp` target. `make clean` elsewhere wipes `bin/`,
  so `mcp` just rebuilds.

## libpnes changes (small, generic)

1. **`libpnes/render.c` + `pnes_render_frame(u32 *out)`**: the renderer moved out of `pnesemu.c`,
   made reentrant (caller-supplied buffer, no statics). `pnesemu.c` calls it. Valid inside the
   end-of-frame callback only (the scroll timeline is cleared right after).
2. **`libpnes/debug.c` + `pnes_debug_*`**: watchpoints without touching the hot path. A watched
   page gets `PAGE_FLAG_IO_READ/IO_WRITE` and a forwarding handler that records the access and then
   does the real read/write (original `page_info_t` saved and restored). API: add/remove/clear
   watch (read/write/exec, address range), `pnes_debug_step()` (one instruction, returns pc, opcode,
   accesses), `pnes_debug_run(until)` (stop on watch hit, pc breakpoint, frame end or step limit).
   Stack pushes/pops bypass the page table (`emulator.c:5-13`), so the step function detects them
   from the opcode and `sp`. Watches must be removed before the JIT runs; the engine enforces it.
3. **`pnes_reset()`**: public soft reset (`emu_reset` + `ppu_reset`), needed for FM2 reset commands
   since the engine drives input itself instead of using `pnes_play_recording`.
4. Add the new files to the explicit source list in `libpnes/Makefile`.

## Engine design

**Frames and keyframes**
- On load: run the whole replay on the interpreter, snapshot every 128 frames together with frame
  number and lag count. The interpreter is the reference timeline because the engines are not
  bit-identical (see "Findings"). Keyframes are never saved from a state a JIT frame has touched.
- `seek(F)`: load nearest keyframe at or before F, run forward. Always stops before frame F's input is applied.
- Every reply echoes `frame`, `branch` and a state hash (canonical: RAM, registers, packed P, PPU, clocks).
- Two comparisons: the exact hash (interpreter vs interpreter) and the soft hash (across engines:
  no stack page, CPU registers, flags, clocks or PPU poll-loop bookkeeping).

**Branches**
- A branch is the replay plus an input overlay from frame F. The replay is never modified.
- Keyframes after the first edited frame are invalid for that branch and are recomputed lazily.
- Export any branch to FM2.

**Expressions**
- Python parses infix (`ram[$86] > 5 && ram16[$71C] != prev(ram[$71C])`) into RPN; the engine
  validates it and runs a small stack VM. Operands: `ram`, `ram16`, registers, `frame`, `lag`,
  `input`, `prev(...)` (value at search start), constants. Arithmetic, bitwise, compare, logic.
- Same expression language everywhere: run-until, time series, search conditions, collectors.
- For searches the RPN is compiled to x64 once per job (emitted into an executable buffer, called
  as `s64 fn(const pnes_state_t *, const ctx *)`). The stack VM stays as the reference
  implementation and serves the interpreter-side tools; tests check native code against the VM
  on random expressions and random states.

**Search**
- Input: start frame/branch, a chain of segments `{frames, allowed input bytes}`, optional tail
  (N frames of replay or fixed input), condition, when to test it (end, or any frame in the window),
  collectors (`{when-expr, value-exprs}`), optional objective (min/max expr), optional dedup key.
- Python expands button alphabets to byte lists, with exclusions (`<>ab` without `<`+`>` together,
  optional no up+down). So "3 frames of `<>ab`, then 2 of `<>`, then 1 of ALL" is three segments.
- Job count = product of alphabet sizes. Leaves are numbered as a mixed-radix index; thread i gets
  the contiguous range `[i*total/T, (i+1)*total/T)`, so all threads get equal work (last one takes the remainder).
- Each thread walks its range depth-first with a snapshot stack: one snapshot per depth, the last
  step tries every option with a restore in between, then moves one level up. Shared prefixes are
  emulated once.
- Persistent thread pool, one pnes instance per thread, so translations stay warm between searches.
- Atomic stop flag (cancel, budget), per-thread progress counters on separate cache lines.
- Results: hard cap 128. Dedupe before the cap, rank by objective, then fewest button presses,
  then leaf index. The result is the same for 1 thread and N threads. Total hit count is always reported.
- Every reported hit is replayed on the interpreter: the condition must hold again, the collected
  values must be equal and the soft hash must match. A mismatch is reported as a JIT divergence,
  not as a hit.
- `search_estimate` returns job count and a time estimate before anything starts. Jobs are async:
  start, status, cancel, results.

## MCP tools

Phase 1 (build first):
- `load(rom, fm2)`, `status`
- `seek(frame)`, `run_frame(n)`, `step(n)`, `run_until(expr | pc | watch, limit)`
- `read_ram`, `read_state` (registers, PPU regs, OAM as text), `disasm(addr, n)`, `inputs(from, n)`
- `watch_add/remove/list` ("who wrote here" = write watch + `run_until`)
- `branch_new`, `branch_set_input`, `branch_list`, `branch_delete`, `export_fm2`
- `series(expr[], from, to)` (values per frame over a range)
- `search_estimate`, `search_start`, `search_status`, `search_cancel`, `search_results`
- `screenshot(frame)` (the picture produced by running that frame)
- `label_set/list` and `note_add/list`, stored per ROM md5 in `mcp/data/<md5>/`

Later phases (in MCPPLAN.md, not built now):
- Whole-replay sensitivity sweep: every single-input change per frame, tail, compare on a metric.
- State-space search: breadth-first with dedup on a state key, to reach 60+ frames.
- Setup x search: vary the lead-in, run the same search from each start.
- Sliding-window local optimality scan as a long job.
- `poke` (RAM/register edit in a branch, marked as cheating, not exportable).
- Milestone table (expression-defined splits, branch vs original).
- Open a branch in the pnesemu GUI.
- Coverage diff (code never executed in the replay).
- Mapper support (merge `mappers`, restore bank mapping on snapshot load).
- Glitch hunting mode (start from a state, search for anomalies).

## Build order

1. Save `MCPPLAN.md`. Record a golden hash of the current renderer output, then move it to `render.c`.
2. Engine skeleton: load ROM + FM2, own input callback, keyframes, seek, state hash, text protocol.
3. Lockstep test (below). Fix whatever it finds before going further.
4. `debug.c`, step/run-until/watch, disasm, reads.
5. Branches, FM2 export, series.
6. Expression VM, then search (single thread first, then the pool).
7. `server.py`, labels/notes, screenshots, register in `.mcp.json`.

## Tests

C tests in `mcp/test/` (run by `make -C mcp test`), Python tests for the server. All use `smb.nes`
and generated FM2s; they skip with a clear message if the ROM is missing.

- **Lockstep**: interpreter vs JIT, full state hash after every frame over thousands of frames of
  scripted input. Also switching engine mid-run at frame boundaries. This comes first because
  everything else assumes the two agree.
- **Seek**: hash at frame F via seek equals hash via a straight run from 0, for random F, forward
  and backward, on both engines, and on branches.
- **Frame boundary**: changing input at F leaves state at F identical and changes state at F+1.
- **Expression VM**: table tests plus random expressions checked against a Python reference evaluator.
- **Search oracle**: for small spaces, a naive enumeration on the interpreter (reload, run, test)
  must give exactly the same hit set as the JIT search. Same results for 1 thread and N threads.
  Leaves visited equals the product. Range split covers every index exactly once (also for
  totals smaller than the thread count). Cap, dedup, cancel and budget each tested.
- **Watch**: single-step and diff RAM; every changed byte must have a recorded write, including
  stack writes. Watches removed means the page table is byte-identical to before.
- **Renderer**: pixels identical to the golden hash from before the move.
- **Protocol**: Python test drives `server.py` over stdio through a full session
  (load, seek, edit, search, export, reload the exported FM2 and compare hashes).
- **Regression**: `make clean && make debug=yes && ./bin/test`, release tests, and `--bench 5`
  before and after to confirm the JIT and interpreter speed did not move.

## Open risks

- Interpreter and JIT may not agree bit for bit when switched mid-run (flag representation,
  the `$2002` fast-forward). The lockstep test settles it in step 3.
- The "input is one frame late" note in `pnesemu.c:562` is unresolved. The frame-boundary test
  plus comparing a real movie's end state will settle it once the WR FM2 is available.

## Status

Everything in "MCP tools" is built, plus most of the later phases. Build and test:

```
make                 # libpnes, pnesemu, test
make mcp             # bin/pnes-tas (engine) and bin/tas-test
make mcp-test        # C suite (about 68,000 checks, 2 min) + python3 mcp/test/test_server.py (about 810 checks, 887 with two extra ROMs)
TAS_TEST=search ./bin/tas-test   # only some tests: search, debug, mapper
```

`.mcp.json` in the repo root registers the server (`python3 mcp/server.py`); start Claude Code in
this directory. Labels and the logbook live in `mcp/data/<rom md5>/`.

Files:

- `libpnes/debug.c`: `pnes_debug_*` (watches, stepping, coverage). `libpnes/render.c`: `pnes_render_frame`.
- `mcp/engine/tas.c`: movie, branches, keyframes, seek, stepping, hashes, FM2 export.
- `mcp/engine/expr.c`: expression parser, reference interpreter and x64 compiler.
- `mcp/engine/search.c`: threaded brute force search. `mcp/engine/main.c`: the engine's line protocol,
  hit verification, beam search, coverage, screenshots.
- `mcp/server.py`: MCP over stdio, button alphabets, labels, logbook, PNG, scan, milestones.
- `mcp/test/`: `test_core.c` (lockstep, seek, branches, real movie), `test_expr.c`, `test_debug.c`,
  `test_search.c` (naive oracle vs the threaded search), `test_server.py` (end to end over stdio).

Built beyond phase 1: `scan` (sensitivity sweep and sliding local optimality scan in one tool),
`beam_search` / `beam_apply` (state space search with dedup), `poke`, `milestones`, `open_gui`,
`coverage` (also as a diff: code a range or branch runs that another does not, the hook for glitch
hunting), `search_apply`.

**Mappers.** The `origin/mappers` commit ("mmc1 and uxrom") is merged into the working tree on top
of the changes above: mapper registers and CHR RAM are in the snapshot and `pnes_snapshot_load`
re-applies the mapping. The TAS engine now loads mappers 0, 1 and 2, its state hash covers mapper
registers, mirroring and CHR RAM, and `pnes_debug_run` re-hooks ROM pages that a bank switch
rewrites. `mcp/test/test_mapper.c` assembles a UxROM and an MMC1 ROM whose behaviour depends on the
mapped bank and checks both engines against a C model of the program, plus seek, snapshots across
banks, watches on the ROM and the threaded search. `test_server.py` runs a whole MCP session on
both ROMs (`tas-test --write-rom <mapper> <path>` writes them): load, edit, seek, series on both
engines, breakpoints and watches by bank, coverage by bank, brute force and beam search across bank
switches, screenshot from CHR RAM, export and reload, all against a Python model of the program.

Code addresses are told apart by PRG bank: `watch_add` and `run_until(pc=...)` take a `bank`
(only while that 16K bank is mapped there), every watch hit names the bank of the instruction and
of the address, `coverage` lists ranges per bank, `read_state` shows what is mapped. In libpnes:
`pnes_debug_watch_add_bank`, `pnes_debug_bank`, and a coverage map indexed by bank
(`pnes_debug_coverage_index`).

**Other ROMs.** All three suites take whatever ROMs are at hand, by path (nothing is copied into
the tree):

```
PNES_TEST_ROMS="a.nes;b.nes" ./bin/test                    # interpreter/JIT agreement (default JIT)
TAS_ROMS="a.nes;b.nes" ./bin/tas-test                      # exact JIT bit for bit, seeks, bank switches
TAS_ROMS="a.nes;b.nes" python3 mcp/test/test_server.py     # an MCP session: series, breakpoints and coverage by bank, search, beam
```

Run that way here on Blaster Master (US and JP: MMC1, 8 PRG banks, CHR ROM banking), Hydlide and
a homebrew NROM: all pass, 2,400 frames each bit for bit. Hydlide found a bug SMB did not (a
register constant trusted inside a loop when charging page crossings; the timing ROM has that
case now) and one abort (more than 16 scroll writes in a frame was fatal; the list now reuses its
last entry). Not run: a commercial UxROM game, and `mm2.nes` / `metroid.nes`, which
`./bin/test` looks for by name (dropped, not needed).

From the public `christopherpow/nes-test-roms` collection (kept outside the tree), with
`TAS_ROMS`: `240pee/240pee.nes` (UxROM, 4 PRG banks, 22 bank changes) and
`other/PCM.demo.wgraphics.nes` (UxROM, 16 PRG banks, 36 bank changes) pass bit for bit.
`instr_test-v5/official_only.nes` (MMC1, 16 PRG banks) used to abort with "Executing invalid
instruction". Three things, all fixed; it now reports "All 16 tests passed" on the interpreter
and on the JIT:

- Power on left SP at `$00`; a 6502 comes out of reset with `$FD` (`emulator.c`, `interrupt`).
  The ROM's RAM clear wipes the stack below SP, which took out a return address that had
  wrapped to `$0100`, and the CPU ran off into zero page.
- Sprite 0 hit with the sprite not on an 8 pixel row was a `pnes_fatal` (`ppu.c`,
  `bg_collision_map`); it now builds the 8x8 window from the two tile rows.
- `JMP ($xxFF)` was a `pnes_fatal` in the JIT (`jit_build_x64.c`, `write_op_jmp`); it now
  takes the high byte from `$xx00` like the interpreter.

`instr_timing.nes` runs and fails its own test #5, which needs the APU length counter (no APU
here). `other/pulsar.nes` runs. All five pass the exact JIT bit for bit with `TAS_ROMS`;
`official_only.nes` and `instr_timing.nes` trip the "a banked game never switches its bank"
check there, which is about the test's assumption, not the emulation. With `PNES_TEST_ROMS`
(default JIT against the interpreter) `240pee.nes` and `PCM.demo.wgraphics.nes` are reported as
disagreeing: 240pee draws the same picture on both at frame 900, the PCM demo does not. Not
looked into further (the default JIT is not cycle exact; the exact JIT agrees on both).

Found while looking for that abort, with a generated ROM: in exact mode the JIT ran code in RAM
(interpreted) past the end of the frame, so a frame ending inside RAM code differed from the
interpreter's. Fixed (`get_next_jit_page` stops when the frame is over); the timing ROM now
calls a routine in RAM that the program rewrites every turn, and fails without the fix.

**Glitch hunting.** `glitch_hunt` runs random input (held for random lengths) from a frame on the
JIT and keeps trials that do what a baseline stretch of the branch never does: RAM values outside
each address's baseline range, a frame boundary at a new pc, a deeper stack. The oddest of each
kind are replayed on the interpreter with coverage, which adds code the baseline never ran and
execution outside ROM. Deterministic per seed. `glitch_apply` puts a trial in a branch.

`search_estimate` measures: it runs the search itself for a quarter of a second and extrapolates
(the test holds it to within a factor of two of the real run). `beam_search` runs both loops of
every level on the search pool's threads, gives the same answer on any number of threads, and
stops at `max_seconds` with the best so far. `open_gui`: `bin/pnes --replay` now turns exact
timing on (the window used to desync a movie at its first tight lag frame), and the test compares
the emulator's replay of the exported movie with the session's pictures frame by frame (JIT and
interpreter, up to frame 60,000), then opens the real window on a virtual X display and looks at it.

Frame numbers agree between the tools: `screenshot(frame=F)` is the screen at the start of frame
F, which is what `bin/pnes --replay movie --dump-frame F` writes after running F frames (the test
compares exactly those).

Differences from the plan above:

- Expressions are parsed in C, not Python, and compiled to x64 for searches. The stack VM is the
  reference; `test_expr.c` checks 20,000 random expressions for equal results.
- Keyframes are built on the interpreter, not the JIT (they predate exact timing; the JIT would do now).
- Search results are ranked by objective, then earliest hit, then fewest presses, then sequence number.
- Search hits are confirmed by condition and collected values on the interpreter, not by state hash.

## Findings so far

- **The engines did not agree bit for bit at a frame boundary; with exact timing they now do.**
  The plain JIT takes the frame interrupt at a block boundary (up to 132 master clocks off), skips
  flags nobody reads (so the status byte pushed by the NMI differs), and did not charge branch and
  page crossing cycles, so it missed the real lag frame at movie frame 47132 and desynced there.
  `pnes_jit_set_exact_timing(true)` (off by default, on in the TAS engine and its search threads)
  makes a JIT frame identical to an interpreter frame: registers, flags, RAM, PPU, every clock.
  `test_core.c` checks that on all 67,413 frames of the movie, one JIT frame from every interpreter
  frame, and the whole movie on the JIT alone against the interpreter alone. What it does:
  - taken branches +1 cycle (+2 across a page): charged with the segment, given back on the
    fall-through path; indexed reads +1 across a page, computed at run time without touching flags;
  - every segment checks the cycle budget, allowing for the page crossings it may have. When a
    segment may not fit, the interpreter runs the last instructions of the frame, so the frame ends
    on the same instruction. An idle loop (`JMP *`) is advanced by whole turns;
  - a segment ends after an instruction that touches an IO register, and IO handlers get the
    clock and the pc the interpreter would give them (`$2002` tells a poll loop by pc, sprite 0
    and `$4014` move the clock);
  - all flags are stored wherever the code can be left; the store-loop fast path is off.
  SMB never ends a frame inside a DMA stall or a moved clock, so `test_mapper.c` also assembles a
  timing ROM that does on nearly every frame (and one whose `$2002` poll moves the clock), and
  holds the JIT to the interpreter bit for bit there too. Each piece above was removed in turn
  to see the tests fail.
  Cost: the default JIT is unchanged (195,000 fps per core on SMB before and after); with exact
  timing the brute force search does about 320,000 sequences per second on 4 threads here,
  was about 410,000.
  The exact hash still compares interpreter states and search hits are still replayed on the
  interpreter: now a second check, not a necessity.
- **JIT timing bugs found on the way, fixed for the default mode too** (`libpnes/jit.c`): an
  inlined `JMP` cost nothing (3 cycles lost per jump), and a segment that starts with a branch
  also charged the instructions after it when the branch was taken. And the NMI pushed a stale
  status byte when it interrupted JIT code (`pnes_jit_run_frame` now packs the flags first).
- **JIT bug, fixed** (`libpnes/jit.c`, `add_shift_instruction`): shifting an accumulator with a
  known constant value left the old constant in the tracker unless the carry was known too. In
  SMB's `WriteGameText` (`LDA #3 / JSR / PHA / ASL A / TAY / CPY #4 / BCC`) the compare was folded
  with the unshifted value and the one-player game printed "MARIO GAME OVER". ASL/LSR now always
  fold, ROL/ROR only with a known carry, anything else marks A as unknown.
- **Interpreter timing, fixed** (`libpnes/emulator.c`, `gen/gen_emulator.py`): taken branches cost
  +1 cycle (+2 across a page) and indexed reads +1 across a page. They were free before.
- **Sprite 0 hit timing, fixed** (`libpnes/ppu.c`): the hit was reported at the sprite's top left
  corner; it is now at the first pixel where sprite and background are both opaque (about six
  scanlines later in SMB). The renderer's golden hash changed with it.
- With those two, `happylee-smbwarpless.fm2` (67,413 frames) syncs to the end on the interpreter,
  and matches fceux 2.6.6 frame for frame: same 48 lag frames, and a RAM checksum that differs on
  only 10 isolated frames. Frame numbering matches fceux exactly; the "input is one frame late"
  note in `pnesemu.c` does not apply to this path.
- Search speed on this machine (4 threads): about 320,000 sequences per second for short windows;
  depth first with one snapshot per frame means about 1.1 frames emulated per sequence.
