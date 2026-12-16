---
name: improve
description: Search a whole TAS movie for time improvements. The user gives a ROM and a movie (FM2 or BK2), plus any ideas or instructions; Claude maps the game, splits the movie into segments and looks for frames to save in each, with the pnes-tas tools. Use when the user types /improve, or asks to improve, optimize or find time saves in a movie.
---

# /improve: find frames to save anywhere in a movie

Arguments: `/improve <rom> <movie> [anything else]`. The rest of the line is the user's
ideas, focus areas and constraints (category rules such as warpless or no left+right). They
come before the defaults below. Without a ROM or a movie, ask.

## 0. Know the game

Read `.claude/skills/shared/know-the-game.md` and do what it says before anything else. In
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

## 2. Where to look

Rank the segments by what they could give, and tell the user the order in one short list:

- what the user pointed at;
- known tricks the movie does not use, or uses slower than the best movie;
- lag frames (`series` on `lag`, `changes_only`);
- speed below the maximum, waits, menus and transitions with more frames than needed;
- then everything else, in movie order. The whole movie gets looked at.

## 3. Search a segment

Cheapest first; stop at the first that finds something and move on to carrying it through.

1. `scan` over the segment: where does some input beat the movie a few frames later?
2. `search_start` (after `search_estimate`) for a short window around a scan hit or a trick.
3. `beam_search` from the segment's start with `cond` = the segment's end: the earliest frame
   it can hold. Give it a `key` or `ignore` from the map, and `bucket` when the way there
   first looks worse.
4. `glitch_hunt` and `coverage` where a skip is plausible, with a condition from the known
   glitches of the game.

A segment the searches cannot beat is noted as such, with what was tried.

## 4. Carry a gain through the movie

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

## 5. Report

- The split table, old against new, and the total.
- Per save: where, how many frames, and how it works.
- What was tried without a gain.
- `export_fm2` the working branch, and offer `open_gui` to watch it.
- `note_add` per finding and per dead end, so the next run does not repeat them.
