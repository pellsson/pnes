---
name: play
description: Open the pnes window for the user to play a game and bookmark frames, then search from those bookmarks with the pnes-tas tools. Use when the user types /play, or asks to play, set up, or bookmark places in a game for a search (clips, glitches, faster inputs).
---

# /play: the user plays and bookmarks, then Claude searches from the bookmarks

Arguments: an optional ROM (`/play smb.nes`). Without one, use the ROM loaded in pnes-tas
(`status`); if none is loaded, list the `*.nes` files in the repo root and ask which.

## 1. Open the window

1. `load` the ROM in pnes-tas if it is not the loaded one (no movie is needed).
2. Call `play` (pass `rom`; pass `branch` and `frame` only if the user wants to start from a
   place in a movie that is loaded).
3. Show the user the key table the tool returns and stop. Never send keys or mouse input to the
   window: the user plays. They come back when they have bookmarks (the window may stay open).

## 2. When the user comes back with a goal

1. `bookmark_list`. No bookmarks: say so and remind them of `B`.
2. `bookmark_import` (all, or the ids the user named). Each bookmark becomes a branch whose
   last frame is the bookmarked frame. The note the user typed says what the place is for.
3. Turn the goal into something measurable before searching:
   - `label_list` and `note_list` first: the addresses may already be known for this ROM.
   - Otherwise find them: `series` over the frames before a bookmark on values that should
     move (position, speed), `watch_add` + `run_until(watch=true)` to find who writes them,
     `screenshot` to see what the user saw. `label_set` what you find.
   - State the condition to the user in one line (for example "X position inside the wall
     column while not dead") before spending search time on it.
4. Per bookmark: `branch_select(branch, frame)`, then the search that fits:
   - `glitch_hunt` when the goal is "something odd happens" (clips, wrong warps, crashes);
   - `beam_search` for a goal some dozens to hundreds of frames away;
   - `search_start` (after `search_estimate`) for a short window to brute force exactly.
5. Results are only real once confirmed on the interpreter (`search_results` does this; apply
   beam and glitch results to a branch and check the condition with `series`).

## 3. Report

One row per bookmark: its note, what was tried, found or not, and for a find the branch and
frame. Offer `play(branch, frame)` or `open_gui(branch)` so the user can watch a find, and
`export_fm2` to keep it. Add a `note_add` line per bookmark for finds and for dead ends.
