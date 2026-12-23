---
name: pnes-improve-tas
description: Search a whole TAS movie for time improvements. The user gives a ROM and a movie (FM2 or BK2), plus any ideas or instructions; {{agent}} maps the game, splits the movie into segments, works out where there is time to gain and looks for frames to save there, with the pnes-tas tools. Use when the user types /pnes-improve-tas, or asks to improve, optimize or find time saves in a movie.
---

# /pnes-improve-tas: find frames to save anywhere in a movie

Arguments: `/pnes-improve-tas <rom> <movie> [anything else]`. The rest of the line is the
user's ideas, focus areas and constraints (category rules such as warpless or no left+right).
They come before the defaults below. Without a ROM or a movie, ask.

## 0. Know the game

Read `{{shared:shared-instruction.md}}` and do what it says before anything else. In
addition, find the published best TAS of this game and category: what it does that this movie
does not is the first list of candidates.

## 1. Baseline

1. `load(rom, movie)`.
2. Say what is being measured: the frame at which the end condition holds (or the last
   input, if that is the category's rule), as an expression. Check that branch 0 reaches it:
   a movie that does not sync to the end cannot be improved here; say so and stop.
3. `milestones` with one mark per level, room or phase, in order. This split table is the
   baseline, and shows the timing gates: a frame saved before a frame rule or a transition
   timer is worth nothing unless it crosses the gate.
4. `branch_new` from branch 0: the working branch, which collects every improvement.

## 2. Triage: where there is time to gain

Before any search, work out for every segment of the split table the least it could take
with the mechanics as the map knows them, and compare the movie against it:

- movement: the distance at top speed, plus what acceleration, turns and forced stops cost
  (`series` on position and speed shows where the movie is below the cap, and for how long);
- fixed costs: timers, animations, transitions and text that no input shortens;
- lag frames (`series` on `lag`, `changes_only`): each one is a frame above the bound;
- the gate at the end: how many frames have to be saved before the next frame rule or
  transition timer lets any of them through.

The movie's frames minus that bound is the segment's slack. Add the bound and the slack to
the split table, and tell the user the order in one short list:

- what the user pointed at;
- known tricks the movie does not use, or uses slower than the best movie;
- segments by slack, largest first, those whose slack reaches their gate before those where
  it does not;
- segments at their bound last. They get a `scan` and no deep search: a bound is only beaten
  by breaking what it assumes, which is section 4.

The whole movie is triaged. Search time goes where the slack is, not evenly over the movie.
A bound that a search beats was wrong: correct it, and the map with it.

## 3. Search a segment

Cheapest first; stop at the first that finds something and move on to carrying it through.

1. `scan` over the segment: where does some input beat the movie a few frames later?
2. `search_start` (after `search_estimate`) for a short window around a scan hit or a trick.
3. `beam_search` from the segment's start with `cond` = the segment's end: the earliest frame
   it can hold. Give it a `key` or `ignore` from the map, and `bucket` when the way there
   first looks worse.
4. `glitch_hunt` and `coverage` where a skip is plausible: blind first, then with `ignore`
   for the addresses the first run shows to be noise, and with `keep` set to a condition from
   the known glitches of the game.

A segment the searches cannot beat is noted as such, with its bound and what was tried.

## 4. Experiment

Do not only tighten what the movie already does, and do not be afraid to try things that may
fail. The shortest way is not always the straight line: the large saves in a TAS come from
discoveries, and a discovery looks slower than the movie until it works. Part of every
session goes to that:

- another way through: a different route in the room, another order, the other side of an
  obstacle, taking damage or dying where the game allows it;
- arriving differently: give up frames before a gate to come in with other subpixels, speed,
  RNG or enemy positions, and see what that opens later;
- what a bound assumes: a speed cap, a collision check, a timer. Read the routine (`disasm`,
  `step`) for the case it does not handle, and `poke` the state to see what it would be worth
  before looking for inputs that reach it;
- anything odd that a search or `glitch_hunt` turns up, also when it is not what the search
  was for. Follow it until it is understood.

An experiment has a question ("can this be reached", "what does it save if it can") and a
budget. It is judged at the end condition, not at the next split: `bucket` and `ignore` keep
a beam from throwing away what is slower at first. One that fails is a result too: `note_add`
what was tried and why it does not work.

## 5. Carry a gain through the movie

1. `search_apply` or `beam_apply`, then copy the found inputs into the working branch
   (`inputs`, `branch_set_input`), or make the result the working branch.
2. `branch_splice(frame, delete=n)` right after the improved stretch, n being the frames
   saved: the rest of the movie moves earlier.
3. `milestones` against branch 0. Where the movie no longer syncs (RNG, subpixels, a frame
   rule), redo that stretch from the new state with the searches above, with the old inputs
   as the first guess.
4. A gain counts once the end condition holds earlier than on branch 0. A gain that is lost
   at the next gate is kept only if it sets up something later; otherwise drop it and note it.

Everything found on the JIT is confirmed on the interpreter before it is believed.

## 6. Report

- Add `note_add` entries per finding and per dead end so the next run does not repeat them.
- Every finding is posted with `report_finding` the moment it is proven
  (`shared-instruction.md`, section 7): a save that holds to the end of the movie as an
  `"improvement"` (with its `branch`, `start_frame`, `hit_frame`, and `frames_saved`), a
  notable segment save as an `"input_sequence"`, and any `"mechanic"` or `"dead_end"`. Post
  what is still missing, then call `end_pass(summary, report, movie_branch)` with the
  branch that has the whole improved movie.
- `report` is the write-up of the whole pass, in full (`shared-instruction.md`, section 7):
  it becomes the session's `report.md` as you wrote it. For an improved movie it has at
  least:
  - The split table: every gate, old against new, the lower bound, the slack left, and the
    total of frames saved.
  - Per save: where it happens, how many frames it saves, how it works, and whether it holds
    to the end of the movie or is lost at a later gate (and at which).
  - The saves that were found and dropped, the near-misses, and what would make them count.
  - Every experiment that gave nothing, with how much was searched and why it fails.
  - What was learned of the game on the way, and what is left to try.
- Then a short plain-English reply in chat: the frames saved, the saves in a line each, and
  that the details are in `report.md`.
- Never mention internal branch numbers or raw MCP tool names to the user — the user can
  replay finds from the Activity tab, and everything is kept in the session's directory.
