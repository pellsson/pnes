# Know the game before searching it

Read by `/pnes-search` and `/pnes-improve-tas` before anything else. A search is only as good
as the condition it is given, and the condition comes from knowing where the game keeps its
state and which tricks are already known. Most of this work revolves around speedrunning, so
the game's glitches and TAS strategies matter as much as its addresses.

Scale the effort to the task: enough to state the goal as an expression and to know which
known tricks apply. Come back and go deeper when a search finds nothing.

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
- Use reason for how long a search may take: there is no fixed limit. Ask what this search
  can show and what it costs on this machine, and pick the depth and the combinations where
  the two meet. A few minutes is fine as long as it makes sense for the question; so is a few
  seconds. Several different formulations usually beat one enormous search, and cutting the
  space with what is known about the game (fewer buttons, `max_presses`, `prune`, a better
  `key`) buys more depth than time does.
- Hours only when both hold: high confidence that the thing exists, and shallower searches
  that already came close to it. Tell the user the estimate before starting one. Never spend
  hours on a blind search.

## 6. Write it down

So the next session starts at step 1 and stops there:

- `label_set` every confirmed address, with a note saying what it is and its unit.
- `note_add` lines that start with `[map]`: mechanics, frame rules, each known glitch with
  its preconditions, the URLs worth reading again, and claims that turned out false.
- The measured speed is not written down: it belongs to the machine, not to the game.

## 7. Close with the numbers

When the work is done, call `stats` and put the table it returns at the very bottom of the
final reply, below everything else, as it is: the frames played on all threads, the master
clocks, how long that is on a real NES, and what it took here. Rows may be left out to keep
it small; the first three stay.

Under the table goes one line of your own that puts the NES time in human terms, and it may
be funny: how many times the fastest run of this game fits in it, how far someone would have
walked, how old a child born on the first frame would be. Work it out from the seconds in the
table, do not guess, and make a new one each time.

The table is about the machine, not about the game: no finding goes in it, and nothing in it
is a reason to search more or less.
