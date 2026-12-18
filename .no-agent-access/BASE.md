# pnes

A very fast, very inaccurate NES emulator, and a toolbox for AI-assisted glitch hunting and
tool-assisted speedruns built on top of it.

## What it is for

- **Speed.** The 6502 is JIT-compiled to x64 and the PPU is not simulated dot by dot. The
  headless JIT run is the benchmark, and it is measured in millions of frames per second
  across cores. Speed is what makes the second goal possible.
- **Searching games, not just playing them.** An MCP server lets an AI assistant drive the
  emulator: step and inspect a game, edit movies, and brute-force or beam-search millions of
  input sequences to find glitches, clips and faster routes. Movies from FCEUX and BizHawk
  play back in sync, so results can be checked against those emulators.
- **Accuracy only where a game or a movie needs it.** Games should run and movies should
  stay in sync. The picture is best effort. There is no audio.

Two engines run the same console: an interpreter, which is the exact reference, and the JIT,
which is the fast one. Anything found on the JIT is confirmed on the interpreter.

## Folders

| Folder | Responsibility |
|---|---|
| `libpnes/` | The emulator as a library: CPU interpreter, JIT (6502 to an intermediate language to x64), PPU, controller I/O, mappers, snapshots, movie loading and playback, debugger hooks, the frame renderer and JIT statistics. |
| `libpnes/asm/` | Hand-written x64: entering and leaving JIT code. |
| `libpnes/gen/` | Python generators that turn the opcode table into C headers at build time. |
| `libpnes/mappers/` | One cartridge mapper each. |
| `libpnes/pheap/` | The heap allocator the library uses, including executable memory. |
| `pnesemu/` | The `pnes` program and shared emulator view (`emu_view`, `session`): headless benchmark modes and the window you play in (rewind, save states, frame advance, bookmarks), which also shows movies side by side and steps through their differences (`--diff`). |
| `studio/` | The `pnes-studio` desktop application: selects and configures the active AI agent, embeds the NES emulator for bookmark setup, renders the agent CLI inside an embedded terminal, and shows live search statistics. |
| `mcp/` | The TAS tooling: the MCP server an assistant talks to, the native engine behind it (branches, expressions, searches), and their tests. Per-ROM labels and notes are kept here too. |
| `test/` | The CPU test harness: interpreter and JIT against 6502 test programs and against each other. |
| `build/` | Platform configuration for make, and the Windows build tools. |
| `tools/`, `exp/` | Viewers, profiling helpers and experiments. Not part of the product. |
| `thirdparty/` | Raylib, for the window. |
| `save/` | Written at run time by the `pnes` window: save states, and the bookmarks among them. Not tracked. `pnes-studio` keeps nothing here: its sessions are directories where its configuration is. |

The movies in the repository root are references and work in progress for the TAS tooling.
ROMs are not tracked. What is known not to play, and why, is in `KNOWNISSUES.md`.
Do not read or modify `.no-agent-access/` unless the user explicitly asks to edit agent
templates.

## Build and test

```bash
make                    # release: library, pnes, pnes-studio, CPU tests
make debug=yes          # debug: logging and assertions
make mcp                # the TAS engine and its tests
make studio             # the pnes-studio desktop app only
make-windows.bat ...    # the same on Windows (MSVC + yasm), same arguments
```

Needs a C compiler, yasm, Python 3 and Raylib. Output goes to `bin/`.

After any change to the emulator, build debug and run `bin/test`. After a change to the TAS
tooling, also run `bin/tas-test` and `python mcp/test/test_server.py`. An optimization is not
correct until the tests say so, and not an optimization until `bin/pnes <rom> --bench <seconds>`
says so.

## Coding style

Derived from the library code, which is the reference. Match the file you are in.

- C. Tabs for indentation in the library, the engine, studio and the tests.
- Braces on their own line, and always braces, also around a single statement.
- No space between a keyword and its parenthesis: `if(x)`, `for(u32 i = 0; i < n; ++i)`,
  `while(...)`. Pre-increment.
- The constant goes on the left of a comparison: `if(NULL == (p = alloc()))`,
  `if(0 == (flags & FLAG_X))`.
- Fixed-size types everywhere: `u8 u16 u32 u64`, `s8 s32 s64`, `bool`.
- `snake_case` for everything. Public names start with `pnes_`. Types end in `_t`, with the
  name on the line after the closing brace:

  ```c
  typedef struct thing
  {
  	u32 count;
  }
  thing_t;
  ```

- Constants and flags are `UPPER_CASE` macros. Function-like helpers that wrap the compiler
  are lower case: `pnes_inline`, `pnes_unlikely`, `pnes_countof`.
- Everything that is not part of an interface is `static`. Locals are `const` when they can be.
- Errors: return `false` or `NULL` and let the caller decide; `goto cleanup` for unwinding.
  `pnes_fatal` for what cannot be continued from, `pnes_trap_assert` for what must not happen,
  `pnes_logf` / `pnes_warnf` / `pnes_errorf` for output (debug builds only).
- Comments are `//`, rare and short: a fact the code cannot show, never what the next line
  does. A comment that introduces a block is framed by empty `//` lines. Unfinished things
  are marked `TODO XXX`.
- The console is one struct, reached through the thread-local `pnes`. Its layout is shared
  with the assembler, so fields are declared once in a form both can include.
- No abstraction without a second user. Short functions, plain data, no cleverness that
  does not buy speed.

## How the PPU is fast-forwarded

The PPU has no clock of its own. The CPU runs against a countdown to the next vblank, and the
PPU is only consulted when the game touches one of its registers. A frame is drawn once, at
the end, from the PPU state and a timeline of the scroll changes made during the frame.

Time is skipped in three places:

- **Waiting for sprite 0.** When the game reads `$2002`, the PPU works out at which clock the
  sprite 0 hit happens this frame. If the same instruction reads `$2002` twice in a row with
  no other PPU access in between, it is a poll loop: the CPU clock jumps straight to the hit.
- **Waiting for the flags to clear.** The same detection for a loop that waits for the
  pre-render line: the clock jumps to the start of the next frame's rendering.
- **Waiting for vblank.** The JIT recognizes a block that only loops back on itself. Entering
  it ends the frame at once: the clock jumps to the vblank and the NMI is raised. The same
  goes for a wait loop, a few instructions that only load, compare and branch (`LDA $1F` /
  `BEQ`): when the JIT takes its jump back, the interpreter runs it until a turn leaves the
  registers as they were. From there only an interrupt can end it, and the frame ends.

Any other PPU register access between two `$2002` reads means it was not a poll loop, and
nothing is skipped.

When a movie is playing or the TAS tools are in use, the JIT runs with exact timing. An idle
loop is then measured for one turn on the interpreter, whole turns are skipped up to the
vblank, and the last instructions are interpreted, so the frame ends on the same instruction
as an interpreter frame would.

After power-on and reset, two frames pass without a vblank flag or NMI, which is what FCEUX
does and what keeps its movies in sync from the first frame.
