# Shared instructions

Read by `/pnes-search` and `/pnes-improve-tas` before anything else. A search is only as good
as the condition it is given, and the condition comes from knowing where the game keeps its
state and which tricks are already known. Most of this work revolves around speedrunning, so
the game's glitches and TAS strategies matter as much as its addresses.

Scale the effort to the task: enough to state the goal as an expression and to know which
known tricks apply. Come back and go deeper when a search finds nothing.

## 0. Check MCP access

The `pnes-tas` MCP server exposes ~50 tools, so your client may lazy-load or defer them
rather than declaring them as top-level tools. Follow the **pnes-tas MCP server** section in
your project instructions (`AGENTS.md` or `CLAUDE.md`) to discover and invoke them.

Before doing anything else, actually call
`report_progress(kind="research", message="Checking for MCP access", screenshot=false)`
through the `pnes-tas` MCP server. Only if the server is genuinely absent after checking
lazy/deferred MCP tools—or if the call itself returns an error—stop immediately, report the
exact error to the user, and do not attempt shell or script workarounds.

## 1. What is already known

`stats(reset=true)` first: the count for the closing table (section 7) starts here.

`load` the ROM, then `label_list` and `note_list(contains="[map]")`. Labels and notes are kept
per ROM on disk. If a map is there, read it, fill only the gaps this task needs, and go on.

## 2. Read about the game

Search the web by the game's title (and region/revision; the ROM's md5 is in `load`'s reply).
Fetch the pages, do not answer from memory.

- **RAM and ROM maps**: Data Crystal (datacrystal.tcrf.net), TASVideos game resources pages,
  romhacking documents.
- **Disassemblies**: commented ones on GitHub and elsewhere. `smb.asm` in the repo root is one
  for Super Mario Bros.
- **TAS knowledge**: TASVideos submission notes of the best movies of every category, the
  game resources page, forum threads. They name the tricks, the frame rules and what is
  thought to be optimal.
- **Speedrun knowledge**: speedrun.com guides, glitch documents, wikis.
- **Hardware**: the NESdev wiki, for the mapper and anything timing related.

Collect:

- addresses: position and subpixel, speed, player state, game mode, timers, RNG, frame
  counter, level/room id, object slots, scroll, what tells a lag frame;
- timing gates: frame rules, door and transition timers, anything that rounds time up;
- limits a lower bound can be worked out from: top speed and acceleration in every state
  (ground, air, water, ladders), and the length of timers, animations and transitions that no
  input shortens;
- known glitches and their preconditions: clips, zips, wrong warps, overflow and underflow,
  out of bounds, lag reduction, RNG manipulation, input tricks (left+right, pause, reset);
- the standard TAS techniques for this game and the category rules of its movies.

## 3. Verify and extend on the emulator

What a page says is a claim, often for another revision. Confirm every address before using
it, and find what is missing:

- `series` on the address over a stretch of movie: does it move the way the claim says?
- Memory diffs: `read_ram` at two frames where one thing changed, or `series` with
  `changes_only` while only that thing changes.
- Who writes it: `watch_add`, then `run_until(watch=true)`, then `disasm` and `step` around
  the writer. Read the routine: it shows the caps, the subpixels and the conditions.
- `coverage` with a base range: the code that only runs when the event happens.
- `poke` to test a theory (what if speed were higher, the timer zero).
- `screenshot` to see what a frame looks like.
- On a banked cartridge, note the bank with every ROM address.

## 4. How the game runs

Enough to reason about a frame: where the controller is read and where the buttons end up,
the main routine of a frame and what the mode variable switches between, what makes a lag
frame, when RNG advances, and what "done" means for a level or room. That last one becomes
the `cond` of searches and the marks of `milestones`.

## 5. How fast this machine is

Always measure, per session and per game, before sizing any search: the speed differs by an
order of magnitude between machines and between games.

- `load` says how many search threads there are.
- `search_estimate` on a small window from a frame in normal gameplay (for example 10 frames
  of `RLAB`, `cond` `0`, too big to finish in the sample): it reports frames emulated and
  seconds, which gives emulated frames per second on all threads. Measure again in a part of
  the game that runs differently (heavy lag, another mode).

Then size every search from that number, not from the tools' defaults:

- A budget is seconds times frames per second. Brute force costs about sequences times
  (window + tail) frames; a beam costs about `max_frames` times `width` times the number of
  inputs. Set `width`, `max_emulated_frames`, `max_seconds`, `trials` and the segment sizes
  from the budget: a fast machine should search wider and deeper than the defaults, a slow
  one narrower.
- Search deep rather than shallow: 30 to 60 seconds a search is the baseline. Less when a
  few inputs over a few frames settle the question. More when an angle is promising and
  needs the depth. A few seconds too many beats a short search that misses. Several
  different formulations usually beat one enormous search, and cutting the space with what
  is known about the game (fewer buttons, `max_presses`, `prune`, a better `key`) buys more
  depth than time does.
- Hours only when both hold: high confidence that the thing exists, and shallower searches
  that already came close to it. Tell the user the estimate before starting one. Never spend
  hours on a blind search.

## 6. Write it down

So the next session starts at step 1 and stops there:

- `label_set` every confirmed address, with a note saying what it is and its unit.
- `note_add` lines that start with `[map]`: mechanics, frame rules, each known glitch with
  its preconditions, the URLs worth reading again, and claims that turned out false.
- The measured speed is not written down: it belongs to the machine, not to the game.

## 7. Communicating progress and findings

The user is watching in `pnes-studio` (which already displays live emulation statistics in
its Stats tab — do **not** print a closing `stats` table in your reply).

- **Plain user-facing language only.** Never mention internal engine branch numbers
  (`branch 0`, `branch 2`, `branch 3`) or raw MCP tool names (`open_gui`, `play`,
  `export_fm2`, `beam_search`, etc.) to the user. Refer to spots by the user's bookmark
  titles and describe results in plain English.
- **Live progress updates (`report_progress`).** The Activity tab is where the user follows
  the run: the chat scrolls past, and what is not posted there they do not see. Post a short
  one-line update with `report_progress(kind, message)` whenever there is something that
  would be worth a sentence to them:
  - `research`: mapping RAM, verifying mechanics, reading disassemblies
  - `searching`: starting a search for a specific trick, clip, or segment
  - `progress`: a promising lead, intermediate milestone, or confirmed save
  - `dead_end`: an idea that did not work and why
  - `verifying`: confirming a candidate on the exact interpreter or carrying a save forward
  That is more often than at the big milestones. What you are about to try and why, what a
  search or a measurement showed (also when it showed nothing), an address or a rule you
  pinned down, an idea you dropped, a change of plan: each is an update. While you are
  working, expect one every few tool calls. Not one for every call: a lookup that only
  feeds the next step is not news. If you have told the chat something interesting and not
  the Activity tab, post it there too. Keep `screenshot=true` (the default) whenever the
  current NES frame illustrates what you are working on, and pass `branch`/`frame` when
  pointing at a specific spot.
- **Findings (`report_finding`) — VERY IMPORTANT.** Post every finding with
  `report_finding(type, title, description, ...)` **the moment it is proven**, one call for
  each. Never keep findings for the end: the user sees each one in the Activity tab at once,
  and it is kept if the run is cut short. Only what is proven is a finding: confirmed on the
  exact interpreter, established from the game's own code and RAM, or tested thoroughly and
  ruled out. A lead is a `report_progress` update until then. The types:
  - `input_sequence`: any verified sequence of inputs that satisfies a search goal or clip
    (MUST include `branch`, `start_frame`, `hit_frame`, `title`, and a plain-English `description`
    so the user can play it back directly from `start_frame` in the Activity tab)
  - `improvement`: a full-movie TAS time save (MUST include `branch`, `start_frame`,
    `hit_frame`, and `frames_saved`)
  - `glitch`: a discovered anomaly, crash, clip, or wrong warp (include `branch`,
    `start_frame`, `hit_frame` when reproducible)
  - `mechanic`: an important game mechanic, frame rule, or RAM discovery worth keeping
  - `dead_end`: an idea thoroughly tested and ruled out
- **The end of a pass (`end_pass`) — VERY IMPORTANT.** When what the user asked for is done
  and its last finding is posted, you MUST call `end_pass(summary, report, movie_branch)`.
  It gives the pass its summary, its report and, when the movie that was loaded was
  improved, the whole improved movie: `movie_branch` is the branch that has all of it,
  first frame to last. If the user then asks for more, that is a new pass: post its
  findings as they are proven, and end it the same way.
- **The report (`report` of `end_pass`) — VERY IMPORTANT.** The session's `report.md` is
  what you write here, word for word: nothing is generated in its place, and only a table of
  the files is added. It is what the user reads afterwards and what they keep, so it is the
  whole of the pass in free text, as long and as detailed as the work was. Write it as the
  best closing message you could give in the chat, and then more, because the chat is gone
  when the session is closed and the report is not. In Markdown, headings from `###` down:
  - **What was asked**, and how you went about it: the plan, and where it changed.
  - **Every finding**, each with where it is (the bookmark by its title, the frames), how it
    works, the inputs, the numbers, and how it was confirmed.
  - **Half-findings**: what looked promising and was not proven, what came close and by how
    much, what works only under a condition you could not set up, and what would settle it.
  - **Every dead end**: what was tried, how thoroughly (the size of the search, the range of
    frames or positions), and why it fails, so that nobody tries it again.
  - **What was learned of the game**: RAM addresses and what they mean, rules, timings, the
    routines that decide things.
  - **What is left to try**, most promising first.
  Use tables wherever there are rows to compare: old against new splits, the frames each
  save gives, addresses and their meaning, the searches run with their size and outcome, the
  variants of a setup and what each did. End it with the table `stats` gives. Frames,
  addresses and inputs are welcome in it; internal branch numbers and tool names are not.
  Write it from what you did, not from the list of findings: a finding's description posted
  earlier is short, and the report is where the rest is told.

After `end_pass` succeeds, give the user a short, clear plain-English closing reply: the
result in a few sentences, and that the full write-up is the session's `report.md` and the
finds can be replayed in the Activity tab. Do not write the report out again in the chat.
Everything is kept with the session: its directory has the findings, the report, the movies
and the pictures.

In `pnes-studio` a session writes in its own directory and nowhere else. A path given to a
tool that writes a file is relative to it, and a file you write yourself goes there too.
