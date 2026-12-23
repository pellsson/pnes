---
name: pnes-search
description: The user bookmarks one or more places in a game where they suspect something can be improved, glitched or otherwise found; {{agent}} then searches every one of those bookmarks for what the user asked, with the pnes-tas tools. Use when the user types /pnes-search, or asks to look for a clip, glitch, skip or faster input at places they marked or want to mark.
---

# /pnes-search: the user marks the places, {{agent}} searches each of them

Arguments: `/pnes-search [rom] [what to look for]`. Without a ROM, use the one loaded in
pnes-tas (`status`); if none is loaded, list the `*.nes` files in the repo root and ask
which. The rest of the line is the goal, and any ideas or constraints the user has; it may
also come later, or be in the bookmark notes.

## 0. Know the game

Read `{{shared:shared-instruction.md}}` and do what it says before anything else that
is not opening the window: the user can play while the game is being mapped.

## 1. Get the bookmarks

1. `load` the ROM in pnes-tas if it is not the loaded one (no movie is needed).
2. `bookmark_list`. If there are bookmarks already, ask whether to search those or to add more.
3. To make bookmarks: call `play` (pass `rom`; pass `branch` and `frame` only to start from a
   place in a loaded movie), show the user the key table the tool returns, and leave the
   window to them. Never send keys or mouse input to it. They put a bookmark (`B`, with a
   note) wherever they suspect something, and say when they are done. The window may stay open.

## 2. Turn the goal into something measurable

1. `bookmark_import` (all, or the ids the user named). Each bookmark becomes a branch whose
   last frame is the bookmarked frame. Its note says what the user suspects there; a note
   can set a goal of its own for that bookmark.
2. No goal on the command line, in the conversation or in the notes: ask.
3. Write the goal as an expression over the labels from step 0. Look at the place first:
   `screenshot`, `series` over the frames before the bookmark. What is known about the
   game's glitches says what to look for (the position range inside a wall, the state value
   of a clip, the timer a skip avoids) and how it is usually set up.
4. State the condition to the user in one line per bookmark (for example "X position inside
   the wall column while not dead") before spending search time on it.

## 3. Search every bookmark

Per bookmark: `branch_select(branch, frame)`, then the search that fits:

- `glitch_hunt` when the goal is "something odd happens" (clips, wrong warps, crashes);
- `beam_search` for a goal some dozens to hundreds of frames away;
- `search_start` (after `search_estimate`) for a short window to brute force exactly;
- `scan` over the frames before the bookmark when the question is whether some input does
  better than what was played.

Choose buttons, windows and start frames from how the known tricks of the game work, not
blindly. A bookmark is roughly where the user stood, not the exact frame: start earlier when
the setup needs room (speed, subpixels, an enemy's position). When a search finds nothing,
change the formulation (earlier start, other buttons, looser condition, a bucket for the
beam) before calling the bookmark a dead end. A find at one bookmark does not end the work:
all of them are searched.

`glitch_hunt` is run more than once. The first run is blind: it says which RAM addresses are
odd, in how many trials each, and which of them are odd in most trials. Look at those (`ram`,
the map, `label_set` what they turn out to be): timers, counters, RNG and sound are noise, and
go in `ignore` from then on, which is what lets the rare ones stand out. When it is known
which addresses matter (the player's state, position, the level), `watch` them instead. As
soon as there is a lead, say it: `keep` with the state value, the position past the wall or
the level number keeps every trial that got there, cut at the frame it did, with `maximize`
or `minimize` to order them. Follow what a run finds with another run from it, not by hand.

Results are only real once confirmed on the interpreter (`search_results` does this, and
`glitch_hunt` for the results it replays; apply beam and glitch results to a branch and
check the condition with `series`).

## 4. Report

1. Add a `note_add` line per bookmark for finds and for dead ends so future sessions
   remember what was tried.
2. Every confirmed result is posted with `report_finding` the moment it is confirmed
   (`shared-instruction.md`, section 7): an `"input_sequence"` (or `"glitch"`) with its
   `branch`, `start_frame`, and `hit_frame`, and a `"mechanic"` or `"dead_end"` for anything
   established or ruled out. Post what is still missing, then call
   `end_pass(summary, report)`.
3. `report` is the write-up of the whole search, in full (`shared-instruction.md`,
   section 7): it becomes the session's `report.md` as you wrote it. For a search it has at
   least a table with a row per bookmark by its title (what was asked, what was tried,
   whether a solution was found, at which frame), and then for each bookmark the solution
   with its inputs and how it works, what came close, every approach that failed with how
   much was searched and why it fails, and what is left to try.
4. Give a concise plain-English reply in chat (one short row per bookmark by its title and
   whether a solution was found), and say that the details are in `report.md`. Do not
   mention internal branch numbers or raw MCP tool names — the user can replay any find from
   the Activity tab, and everything is kept in the session's directory.
