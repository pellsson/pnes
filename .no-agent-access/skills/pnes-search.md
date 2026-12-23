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

Results are only real once confirmed on the interpreter (`search_results` does this; apply
beam and glitch results to a branch and check the condition with `series`).

## 4. Report

1. Add a `note_add` line per bookmark for finds and for dead ends so future sessions
   remember what was tried.
2. Every confirmed result is posted with `report_finding` the moment it is confirmed
   (`shared-instruction.md`, section 7): an `"input_sequence"` (or `"glitch"`) with its
   `branch`, `start_frame`, and `hit_frame`, and a `"mechanic"` or `"dead_end"` for anything
   established or ruled out. Post what is still missing, then call `end_pass(summary)`.
3. Give a concise plain-English summary in chat (one short row per bookmark by its title,
   what was tried, and whether a solution was found). Do not mention internal branch numbers,
   raw MCP tool names, or print a stats table — the user can replay any find from the
   Activity tab, and everything is kept in the session's directory.
