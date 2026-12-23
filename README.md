# pnes

`pnes` is an x64 NES emulator library (`libpnes`), a standalone runner and replay viewer (`pnes`), and an AI-assisted TAS search environment (`pnes-studio` + MCP server).

The project is split into three components:

- **`libpnes/`** — Static library containing a 6502 interpreter, a 6502-to-x64 JIT compiler, a deferred-rendering PPU, cartridge mappers, movie playback (`.fm2`, `.bk2`, `.pnessave`), snapshots, and debugger hooks.
- **`pnesemu/`** — Standalone CLI and Raylib frontend (`bin/pnes`) for interactive play, movie playback, side-by-side movie diffing, and multi-core headless benchmarking.
- **`studio/` and `mcp/`** — Desktop frontend (`bin/pnes-studio`), native TAS search engine (`bin/pnes-tas`), and zero-dependency Python MCP server (`mcp/server.py`) for driving searches and movie edits from an LLM CLI.

Accuracy is targeted to game execution and FCEUX/BizHawk movie sync. Audio (APU) is not emulated, and mid-frame PPU rendering state is not simulated.

---

## Build

### Prerequisites

- **Architecture:** x86-64 (Linux or Windows)
- **Compiler:** GCC or Clang on Linux; MSVC (`cl.exe`) on Windows
- **Assembler:** `nasm`
- **Python 3:** Required at build time to generate opcode/decoder/emitter tables (`libpnes/gen/`) and at runtime for `mcp/server.py`
- **Raylib:** System `-lraylib` on Linux; bundled in `thirdparty/raylib/` on Windows (6.2, static, one library for `/MT` and one for `/MTd`; `thirdparty\raylib\build-windows.bat [tag]` rebuilds them)
- **C runtime (Windows):** linked statically (`/MT`, `/MTd` with `debug=yes`), so the binaries need no VC++ redistributable

### Commands

Linux:

```bash
make                    # Release build: libpnes, pnes, pnes-studio, CPU test binary
make mcp                # TAS engine (bin/pnes-tas) and its test binary (bin/tas-test)
make studio             # pnes-studio only
make pnesemu            # pnes only
make libpnes            # libpnes.a only
make clean              # Remove build artifacts
```

Windows (from any shell; `make-windows.bat` initializes the Visual Studio environment):

```bat
make-windows.bat
make-windows.bat mcp
make-windows.bat studio
```

### Build Options

Pass as `key=value` arguments to `make` or `make-windows.bat`:

| Option | Default | Effect |
|---|---|---|
| `debug=yes` | off | Disables optimization, adds debug symbols, enables assertions and logging (`PNES_DEBUG`) |
| `stats=yes` | off | Compiles in JIT/IO instrumentation for `--stats`, `--blockmap`, and `--graphs` (`PNES_STATS`) |
| `verbose=yes` | off | Prints full compiler/linker invocations |

### Output Binaries (`bin/`)

- `libpnes.a` / `pnes.lib` — Emulator static library
- `pnes` / `pnes.exe` — Standalone emulator and benchmarker
- `pnes-studio` / `pnes-studio.exe` — Desktop TAS studio
- `pnes-tas` / `pnes-tas.exe` — Native search/branch engine driven by `mcp/server.py`
- `test`, `tas-test`, `studio-test` — Test executables

### Release (Windows)

```bat
release-windows.bat 1.0             :: clean build, then pnes-win64-v1.0.zip in the repository root
```

The zip is plain, with no installer: `bin/` (`pnes.exe`, `pnes-studio.exe`, `pnes-tas.exe`), `mcp/server.py`, the agent templates and skills (`.no-agent-access/`), the fonts, the README and the licences. ROMs, movies and labels are not in it, and Python 3 is something the user installs. `build/release.py` decides what goes in, and refuses binaries that are not linked against the static CRT.

Pushing a tag `pnes-v<version>` runs the same script on GitHub (`.github/workflows/release.yml`) and attaches the zip to a release of that tag:

```bash
git tag pnes-v1.0 && git push origin pnes-v1.0
```

### Running Tests

```bash
make debug=yes && bin/test          # CPU interpreter and JIT test suite
make mcp-test                       # Native TAS engine tests (bin/tas-test)
python3 mcp/test/test_server.py     # MCP server integration tests
make studio-test                    # pnes-studio unit tests (bin/studio-test)
```

---

## pnes-studio

`pnes-studio` (`bin/pnes-studio`) embeds the NES emulator alongside a PTY-hosted AI agent CLI connected to `mcp/server.py` and `bin/pnes-tas`.

### Architecture

1. `pnes-studio` installs agent configuration, skills, and MCP server wiring for the selected CLI, then spawns the agent inside an embedded terminal.
2. The agent communicates over MCP (JSON-RPC over stdio) with `mcp/server.py`, which manages the native `bin/pnes-tas` process over a pipe.
3. Heavy searches (`search_start`, `beam_search`, `glitch_hunt`, `scan`) execute on the multi-threaded JIT engine across CPU cores. Interactive inspection, stepping, and final verification of every reported hit execute on the reference interpreter.
4. Verified outputs are exported as standard `.fm2` movies.

### Supported Agents

- **Claude Code** (`claude`)
- **Antigravity** (`agy`)

### Command-Line Options

```bash
bin/pnes-studio [--install claude|agy] [--clean-agent] [-h|--help]
```

| Option | Description |
|---|---|
| `--install <claude\|agy>` | Write agent instructions, skills, and MCP configuration into the repository root and exit |
| `--clean-agent` | Remove installed agent configuration files (`CLAUDE.md`, `AGENTS.md`, `GEMINI.md`, `.mcp.json`, `.claude/`, `.agents/`) and exit |
| `-h`, `--help` | Print usage |

### Workflows

- **Improve a TAS Movie (`/pnes-improve-tas`):** Takes a ROM, an existing `.fm2` or `.bk2` movie, and category constraints. Maps the game, builds split tables, identifies candidate segments, and searches for frame improvements.
- **Search for Glitches & Strategies (`/pnes-search`):** Starts in the embedded emulator so you can play, rewind, and drop annotated bookmarks (`B`), then instructs the agent to search each bookmarked state.
- **Playground:** Opens the ROM and agent session with all MCP tools loaded and no initial task prompt.

### Workspace Tabs

Switch tabs with `Alt+1` through `Alt+4`:

| Tab | Shortcut | Contents |
|---|---|---|
| **Activity** | `Alt+1` | Structured progress log, screenshots, and verified findings grouped by pass, with playback and diff launch |
| **TAS Research** | `Alt+2` | Embedded terminal running the agent CLI |
| **Stats** | `Alt+3` | Live frame throughput, total frames searched, search counts, and tool timings |
| **Playground** | `Alt+4` | Embedded NES emulator (remappable keyboard/gamepad controls, rewind, save states, bookmarks) |

### MCP Tooling (`mcp/server.py` + `bin/pnes-tas`)

The MCP server exposes ~60 tools covering:

- **Search:** Exhaustive brute-force (`search_start`, up to 64 frames with custom goal/prune expressions), multi-threaded beam search (`beam_search`, with custom score, bucket, and state-hash expressions, and up to four objectives that share the width), randomized glitch fuzzing (`glitch_hunt`), and frame-by-frame movie scanning (`scan`).
- **Experiments:** Batches of small changes replayed against a condition (`variants`: waits, alternative inputs, pokes), the same inputs under other random numbers (`seed_survey`), carrying a change through the rest of a movie segment by segment (`resync`), and named states that keep a poked console to return to (`state_save`, `state_load`).
- **Checks:** Category input rules (`check_inputs`), a pass/fail replay of the exported movie from power-on (`verify`), input comparison of two movies (`movie_diff`), and a RAM comparison against FCEUX (`verify_fceux`, needs `PNES_TAS_FCEUX`).
- **Movies & Branches:** Non-destructive branching (`branch_new`, `branch_select`, `branch_set_input`, `branch_splice`, `branch_delete`), `.fm2` export (`export_fm2`), and side-by-side GUI launch (`open_gui`).
- **Inspection & Debugging:** Frame stepping, breakpoints (`run_until`), 6502 disassembly (`disasm`), RAM read/write (`read_ram`, `poke`), watchpoints, code coverage (`coverage`), split tables (`milestones`), and multi-frame telemetry (`series`).
- **Persistence:** Per-ROM RAM labels (`label_set`, `label_list`) and research notes (`note_add`, `note_list`) stored under `mcp/data/<rom-md5>/`.

### Storage Layout

- **User configuration:** `~/.config/pnes-studio/config` (or `$XDG_CONFIG_HOME/pnes-studio/config`) on Linux; `%APPDATA%\pnes-studio\config` on Windows.
- **Sessions:** Stored under `<config-dir>/session/<session-id>/` with:
  - `session.json` — Metadata, ROM/replay paths, agent/model/effort, workflow, goal
  - `findings/` — `findings.json`, `report.md` (the write-up of each pass as the agent wrote it when it ended the pass, with a table of the files), exported `.fm2` movies, and finding screenshots
  - `bookmarks/` — Session `.pnessave` bookmarks
  - `logs/` — `activity.json`, `stats.json`, activity screenshots, and terminal chat logs
  - `temp/` — Live stats and temporary playground state

---

## pnesemu (`bin/pnes`)

`bin/pnes` is the standalone executable for running ROMs headlessly, playing interactively, inspecting movie replays, comparing two movies side by side, and benchmarking `libpnes`.

### Usage

```bash
bin/pnes <rom> [options]
```

By default, `bin/pnes` runs headlessly on the **interpreter**, except for `--bench`, `--stats`, `--blockmap`, and `--graphs`, which default to the **JIT**.

### Command-Line Options

| Option | Description |
|---|---|
| `--emu` | Force the reference 6502 interpreter (mutually exclusive with `--jit`) |
| `--jit` | Force the x64 JIT compiler (mutually exclusive with `--emu`) |
| `--gui` | Open a Raylib window for live play or replay viewing (implied by `--diff` / `--diffn`) |
| `--scale <factor>` | Window scale multiplier over the `256x240` NES framebuffer (default: `2.0`) |
| `--ffwd` | Run GUI mode uncapped instead of pacing to 60 Hz |
| `--replay <file>` | Play an `.fm2`, `.bk2`, or `.pnessave` movie; pass multiple times to display consoles side by side in a grid |
| `--repeat` | Loop `--replay` playback, synchronized to the longest loaded replay |
| `--diff` | Compare exactly two `--replay` movies side by side, jumping through input divergences with 2.0 s of surrounding context (implies `--gui`) |
| `--diffn <seconds>` | Same as `--diff`, with a custom context window in seconds (`>= 0`) |
| `--resume <file>` | Replay a movie into live `--gui` mode and hand over interactive control (cannot be combined with `--replay`) |
| `--at <frame>` | Frame number at which `--resume` hands over control |
| `--bench <seconds>` | Multi-core headless benchmark: spawns one thread per online CPU core, runs for `<seconds>`, and reports aggregate and per-core FPS |
| `--step` | In headless mode, wait for Enter on stdin before each frame |
| `--dump-frame <N> <file>` | Run `N` frames headlessly and write the rendered framebuffer(s) as a binary PPM (`P6`) image |
| `--start <frame>` | Press `Start` for 8 frames starting at `<frame>` (for `--stats` or `--dump-frame`) |
| `--stats <frames>` | Run 60 warmup frames then `<frames>` measured frames and print JIT/IO statistics (requires `stats=yes`) |
| `--blockmap <file>` | Emit JIT code block map to `<file>` (requires `stats=yes`) |
| `--graphs <frames> <dir>` | Run `<frames>` on the JIT and dump control-flow graphs to `<dir>` (requires `stats=yes`) |
| `--session-test <dir>` | Run the built-in save state, rewind, reset/power-cycle, second-controller, and bookmark self-test using `<dir>` |

### Interactive Controls & Hotkeys (`--gui`)

#### NES Controllers (Defaults)

| NES Button | Controller 1 (Keyboard) | Controller 1 / 2 (Gamepad) |
|---|---|---|
| A | `X` | South face button (A / Cross) |
| B | `Z` | West face button (X / Square) |
| Select | `A` | Back / Select |
| Start | `S` | Start |
| D-Pad | Arrow keys | D-Pad |

Controller 2 is mapped to Gamepad 2 by default (unbound on keyboard; all bindings are remappable in `pnes-studio`).

#### Emulator & TAS Hotkeys

| Key | Mode | Action |
|---|---|---|
| `Space` | Live / Replay | Pause or resume emulation |
| `Space` | `--diff` | Play current divergence hunk (or restart from hunk #1 after the end) |
| `.` (Period) | Paused | Step forward 1 frame (hold to repeat). While paused in live mode, controller buttons pressed are latched (input lock) and consumed on the next stepped frame |
| `Esc` | Paused (Live) | Clear latched inputs and cancel any pending reset/power command |
| `,` (Comma) | Live / Replay / Diff | Rewind 1 frame (hold to repeat) |
| `Shift + ,` | Live / Replay / Diff | Rewind 60 frames |
| `F` | Live / Replay / Diff | Hold to fast-forward |
| `F1` – `F10` | Live / Replay | Load save state slot 1–10 (stored in `save/`) |
| `Shift + F1` – `F10` | Live / Replay | Save state to slot 1–10 (not available in `--diff`) |
| `B` | Live | Create a bookmark (`.pnessave` in `save/`) with title and optional note (`Tab` switches field, `Enter` saves, `Esc` cancels) |
| `Ctrl + R` | Live | Soft reset (recorded as a movie command) |
| `Ctrl + Shift + R` | Live | Power cycle (recorded as a movie command) |
| `N` / `B` | `--diff` | Jump to next / previous divergence hunk (including the ending comparison) |

---

## libpnes

`libpnes` (`libpnes/`) is a self-contained C/x64 static library implementing the NES hardware model.

### Core Structure

- **Generated tables:** At build time, Python scripts in `libpnes/gen/` turn `gen/opcodes.json` into C headers for decoding (`gen_decode.h`), interpretation (`gen_emulator.h`), lookup tables (`gen_lookups.h`), and x64 emission (`gen_emit_x64.h`).
- **Shared C/ASM layout:** `libpnes/pnes.hybrid` declares `pnes_state_t` and `ppu_t` once so both C (`hybrid.h`) and NASM (`asm/hybrid.inc`) share identical struct offsets.
- **Thread-local console state:** Each thread owns an independent `pnes_state_t *pnes` (`__thread` / `__declspec(thread)`), with its own memory/executable heap (`pheap`, lock-free with `PHEAP_LOCK_PRIMITIVE=0`) and JIT code cache. Multiple consoles execute across cores with zero shared mutable state or synchronization.
- **Dual CPU engines:** Both the reference interpreter (`emulator.c`) and the JIT (`jit.c`, `jit_build_x64.c`, `asm/jit_exec_x64.asm`) operate on the same `pnes_state_t`, allowing frame-accurate cross-verification and seamless switching at frame boundaries.

### JIT Design & Throughput Techniques

1. **Multi-stage translation (6502 -> IL -> x64):** Basic blocks and traces are lifted to an intermediate representation (`jit.c`) before x64 emission (`jit_build_x64.c`). Optimization passes perform constant propagation, register value-range analysis, trivial instruction merging, and flag liveness analysis across block edges (`graph.c`).
2. **Pinned guest registers:** The x64 entry trampoline (`asm/jit_exec_x64.asm`) keeps 6502 registers resident in callee-saved x64 registers across blocks (`A` in `rbx`, `X` in `r12`, `Y` in `r13`, `SP` in `r14`, console pointer in `rbp`/`rdi`, and interrupt countdown `intclk` in `r15`/`rbp`).
3. **Native host-flag forwarding:** Flag liveness determines which 6502 `N/Z/C/V` updates are dead (omitted entirely) and which producers can feed a subsequent branch or consumer directly through x64 `EFLAGS` without materializing guest flag bytes.
4. **2 KB page table & bank specialization:** The 64 KB CPU address space is split into 32 pages (`PAGE_SIZE = 0x800`) tagged with `PAGE_FLAG_FIXED`, `PAGE_FLAG_IO_READ`, `PAGE_FLAG_IO_WRITE`, and `PAGE_FLAG_VOLATILE`. Fixed ROM reads and RAM accesses emit direct memory operations; I/O writes dispatch directly to specialized handlers when fixed. Translations are indexed per PRG bank (`jit_pages` + `jit_entry` dispatch table) and linked directly via branch patching, with hot/cold code separation.
5. **Master-clock countdown (`intclk`):** The JIT tracks only a single countdown to the next frame/interrupt boundary (`intclk`), synchronizing `cpuclk`/`emuclk` lazily on I/O accesses (`pnes_sync_clocks`).
6. **Lean snapshots:** All serializable console state precedes `save_state_offset` in `pnes_state_t`, making a full snapshot a single contiguous `memcpy`. For high-frequency search state save/restore, `pnes_snapshot_save_lean` / `pnes_snapshot_load_lean` omits unused cartridge RAM (`ex_ram` and `chr_ram` when absent), cutting snapshot copy size by roughly three quarters for CHR-ROM/no-WRAM cartridges.

### Deferred PPU & Clock Fast-Forwarding

The PPU (`ppu.c`, `render.c`) is not stepped per dot. Instead, the CPU runs against the vblank countdown and consults the PPU only on `$2000`–`$2007` / `$4014` register accesses. Scroll/address updates are recorded in a timestamped timeline (`t_updates`), and the `256x240` frame is rendered once at end-of-frame only if a frame callback is registered (omitted completely in headless/search runs).

Idle cycles are skipped in three cases:

- **Sprite 0 hit polling:** On `$2002` reads, the PPU computes the exact master-clock cycle of the sprite 0 hit for the current frame (cached across frames when OAM, nametables, and CHR generation are unchanged). Consecutive `$2002` reads from the same PC with no intervening PPU access advance the clock directly to the hit.
- **Pre-render flag clear polling:** Consecutive `$2002` reads waiting for the vblank/sprite-0 clear jump directly to the pre-render line.
- **Vblank / busy-wait loops:** The JIT detects self-looping blocks (`JIT_EXIT_INFINITE_LOOP`) and short load/compare/branch wait loops (`JIT_EXIT_WAIT_LOOP`, e.g. `LDA $1F / BEQ`). When execution reaches a fixed point where only an NMI can break the loop, the clock jumps straight to vblank.

When movie playback or TAS search is active (`pnes_jit_set_exact_timing(true)`), wait loops are measured for one iteration on the interpreter, whole iterations are skipped up to vblank, and the remaining instructions execute on the interpreter so the frame terminates on the exact same instruction and cycle as the interpreter.

### Mapper Coverage

Supported iNES mappers (sub-mapper 0 only):

| iNES ID | Mapper | Implementation |
|---:|---|---|
| 0 | NROM | `libpnes/mapper.c` |
| 1 | MMC1 | `libpnes/mappers/mmc1.c` |
| 2 | UxROM | `libpnes/mappers/uxrom.c` |
| 9 | MMC2 | `libpnes/mappers/mmc2.c` |

### Movies & Compatibility

- **Replay formats:** FCEUX `.fm2` (`recording_fm2.c`), BizHawk `.bk2` (`recording_bk2.c`), and native `.pnessave` save states/bookmarks (`savestate.c`, which store snapshot + full input/command log for rebuild and rewind).
- **FCEUX quirk mode (`pnes_set_fceux_quirks`):** Enabled automatically when loading `.fm2` movies; matches FCEUX's 2-frame power-on/reset NMI suppression, 512-cycle OAM DMA stall, odd-frame dot skipping, NMI timing, controller open-bus (`$40`/`$41`), and `$2004` bus-value read behavior.
- **Known limitations:** No APU/audio emulation; mid-frame `$2007`/`$2002` reads that depend on dot-by-dot rendering state (`RefreshAddr`) are not emulated.

---

## License

MIT: see `LICENSE`. raylib (zlib licence) is linked into the Windows binaries, and the DejaVu fonts are shipped in `studio/assets/`; their licences are in `thirdparty/raylib/LICENSE` and `studio/assets/DejaVu-LICENSE.txt`.
