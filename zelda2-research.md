# Zelda II TAS improvement: research handoff

Written 2026-12-17 at the end of a long session, for an agent that starts with no context.
Everything here was measured on the pnes emulator with the pnes-tas MCP tools. Nothing has
been checked on FCEUX or BizHawk yet.

## 1. Where things stand

| File (repo root) | Frames | Saved | Contains |
|---|---|---|---|
| `zelda2-tas.bk2` | 126133 | 0 | the original: TASVideos baseline [4367M], Arc & Inzult, 34:58.74 |
| `zelda2-tas-improved.fm2` (v1) | 126127 | 6 | Maze Island segment |
| `zelda2-tas-improved-v2.fm2` | 126123 | 10 | v1 + Helmethead fight (4) |
| `zelda2-tas-improved-v3.fm2` | 126119 | 14 | v2 + Rebonack fight (4) |
| `zelda2-tas-improved-v4.fm2` | 126117 | 16 | v3 + Rebonack second pass (1) + door parity frame (1) |

Rules the user set: never overwrite an exported version; every version is cumulative
(vN contains vN-1); the next export is `zelda2-tas-improved-v5.fm2` and must be built on v4.

v4 was verified on the interpreter (`milestones` with `fast: false`) from segment 7 to
Dark Link's 7th hit, and run past its last input: Dark Link's HP reaches 0 at frame 126129
(original 126145) and the ending state `game_state==3` comes at 127037 (original 127053).

Milestones, original against v4 (frame where the expression first holds):

| Milestone | Original | v4 |
|---|---|---|
| restart 7 (after Parapa crystal) | 33519 | 33519 |
| Helmethead dead | 47731 | 47727 |
| crystal 2 (Midoro) / restart 8 | 48591 / 48618 | 48587 / 48614 |
| Rebonack dead | 62203 | 62194 |
| crystal 3 (Island) / restart 9 | 63093 / 63120 | 63083 / 63110 |
| crystal 4 / restart 10 | 70246 / 70273 | 70236 / 70263 |
| Boots owned | 80097 | 80081 |
| crystal 5 | 87250 | 87234 |
| crystal 6 (Sea) | 106221 | 106205 |
| Dark Link room entered | 124946 | 124930 |
| Dark Link HP 1 (7th hit) | 126089 | 126073 |

Frame offsets, original to v4, for stretches whose inputs are unchanged:
0 up to 47681; -4 from original 47888; -9 from original 62356; -10 from original 63094;
-14 from original 73784; -16 from about original 74640 to the end (with re-timed inputs in
Maze Palace rooms 15 and 19).

The MCP session state (36 scratch branches) dies with the session. To continue:
`load(rom="zelda2.nes", fm2="zelda2-tas-improved-v4.fm2")` so that branch 0 is v4, then
`branch_new`. Labels and the logbook are on disk (`mcp/data/`) and survive: read
`label_list` and `note_list(n=200)` first. The logbook has every finding below as a note
(lines starting with [map], GAIN, RESULT, Dead end).

## 2. How the game works (what the searches rely on)

Addresses (all confirmed here): mode `$0736` (5 overworld, 11 side view, 9/10 loading,
17 lives screen, 18 encounter load, 7 enter location, 12-15 fall into a hole, 6/8
transitions); world `$0707`, room `$0561`, continent `$0706`, area `$0748`; Link X
`$4D`, page `$3B`, X subpixel `$3D6`, X speed `$70` (signed, max 24 = 1.5 px/frame),
Y `$29`, Y subpixel `$3E6`, Y speed `$57D`, pose `$80` (9 downstab, 7 crouch-stab),
facing `$9F`, sword timers `$400` and `$50A`, held buttons `$F7`, pressed `$F5`;
life `$774`, magic `$773`, XP `$775/$776`, XP still to be added `$755/$756`, levels
`$777-$779`, keys `$793`, crystals left `$794`, kill counters `$5DF` (small) and `$5E0`
(big), hammer `$78B`, boots `$788`, jump spell `$77C`; pause/dialog state `$524`;
overworld X/Y `$74/$73`, terrain `$563`, step counter `$26`, spawn timer `$516`, global
21-frame tick `$500`; RNG `$51A-$522`. Enemy slots are arrays: slot 6 (index 5) has HP
`$C7`, X `$53`, X sub `$3DC`, speed `$76`, stun `$413`, AI `$B4`; slot 4 (index 3) has HP
`$C5`, X `$51`, speed `$74`, stun `$411`, AI `$B2`, Y `$2D`.

Input bytes in expressions: R=128 L=64 D=32 U=16 Start=8 Select=4 B=2 A=1. In `series`
the `input` column at frame F is the input of frame F-1.

Structure:

- **Every Up+A restart is a full sync point.** RAM is wiped, RNG and timers restart
  identically. The movie is 14 independent segments (power-on plus 13 restarts). A frame
  saved in a segment carries to the end with `branch_splice`. Restart frames in the
  original: 29 9014 10582 14083 17657 24140 25705 33519 48618 63120 70273 80124 87277.
  The last segment (Sea Palace, Great Palace, Dark Link) has no restart after it.
- **Inside a segment RNG chains.** `$51A` is set to $A5 at every side-view start but
  `$51B` keeps history, so a frame saved in room N changes enemy behaviour in every later
  room of that segment. This is the main cost of any mid-segment gain.
- **Restart sequence is tight**: Start on the first frame after the item flag or crystal
  count changes, 13 frames of menu, Up+A on controller 2 at `$524==5`, Start again. 27
  frames from flag to mode 17. No button shortens the 157 frames to the North Palace.
- **Overworld**: 16 game frames per tile, a step when `($26 & 15)==2`; the counter stalls
  at `&15==1` until a direction is pressed, so waits show up as 17+ frame steps. Swamp
  runs the counter at half speed (32 per tile, 31 for the first). Lag frames come from
  scrolling and depend on map position. Roaming enemies: `$516` is set to 8 on overworld
  entry, drops by one per wrap of the global 21-frame tick `$500`, spawn at 0 on
  spawnable terrain. Spawn time is on the global clock, so a frame gained before an
  overworld walk is usually paid back in that walk. The A button (hammer) only plays a
  sound on forest; on a boulder it is needed and costs one frame. Map: RLE at `$7C00`
  (high nibble length-1, low nibble terrain, 64 columns, row = `$73` - 30).
- **Level-ups freeze Link in place and keep his speed.** The freeze and the menu inputs
  are tied to the kill frame, not to Link. A lead gained before the freeze survives it:
  keep the menu inputs at their absolute frames and delete the gained frames after it.
- **XP arrives late**: a kill bumps the kill counter at once, the XP total about 69
  frames later. Any "same state" condition must use the kill counters `$5DF/$5E0`
  (equality, they wrap at 6) and not only XP. Every sixth small/big kill drops a jar or
  P-bag that the route depends on.
- **Falling into an overworld hole** absorbs one frame in two (arriving 3 earlier gave
  the room 2 earlier).
- **Palace entrance statue** (Maze Palace room 15): the route downstab-bounces off it to
  clear a step at full speed; the hit rolls red jar or red Iron Knuckle from RNG.
- **Locked door after a boss**: the door check runs on alternate frames. Link stops at
  the first checked frame where he is past the threshold, so his stop position varies by
  up to about 3 px with his position phase, which is worth a frame at the statue.
  Observed stops on page 2 (X*256+sub): Horsehead 10352 (40.44), Helmethead in v4 10640
  (41.56), Rebonack 10352 before and 10720-ish (41.88) in v4. Threshold is somewhere in
  (38.94, 40.44].
- **Boss fight rules** (Horsehead, Helmethead, Rebonack, Gooma all behave this way):
  a downstab hit registers 2 frames after a new Down press (pose 9). If Down is still
  held on the damage frame Link bounces (Y speed -2) and keeps his X speed; if not, no
  bounce and X speed becomes -4 (recoil). The pose is re-armed by pressing left/right or
  by the bounce; releasing Down alone mid-air does nothing. Downstab reaches about 23 px
  ahead and needs Link above the head (Y about 123..144 for Helmethead). The air
  crouch-stab (Down+B, pose 7) hits by itself every 2 frames for 6 frames, reaches about
  37 px, only when Link is low (Y >= 140). After a boss dies: 128 frames to the key, the
  movie waits at X*256+sub == 10432 on page 1, runs right timed so the level-up freeze
  and the key grab (in the air, as far right as possible) cost nothing, then door, then
  statue. Shifting the waiting spot by +1.5 px makes Link miss the key.
- **Dark Link**: Link is stopped dead on the first pixel >= 113 of page 1, the intro then
  runs on a fixed clock, first possible input 530 frames later, first damage 28 frames
  after that, later hits exactly 56 frames apart.

## 3. Gains in v4 and how each was found

1. **Overworld walk to the Maze Island bridge, 4 frames** (original 73183-73784). The
   movie waits on forest tiles for roaming enemies; a different step order needs no wait.
   Bounded exhaustive search says 4 is the maximum.
2. **Maze Island walk to the magic container hole, 2 frames** (original 74121). The
   movie's 3 waits there are RNG manipulation for the Maze Palace statue. Dropping them
   needed two re-timings found by search: the statue bounce in room 15 and one jump in
   room 19 (both at zero cost). Rooms 18, 23, 24, 30, 31 and everything later sync.
3. **Helmethead, 4 frames** (fight 47682-47727 in v4). Fight solver, section 5.
4. **Rebonack, 6 frames** (kill at 62194 in v4): 4 from the fight solver over both phases,
   1 from a two-stage solve (earliest dismount state, then the knight phase alone), 1
   from the door parity (delete one idle frame before the pause at the statue).

## 4. Searched without a gain (do not repeat)

Exhaustive unless marked:

- Segment 2 North Palace 20-frame delay: every delay 0..19 against all overworld inputs,
  none reaches the Trophy cave before original 9895 (19 ties).
- Restart sequence and restart screen (see above).
- Midoro swamp walk (original 33962-35565, about 29 frames of waiting): optimal from the
  movie's state at 34548, with and without A. Arriving 1-2 frames earlier at (34,65) is
  always caught. A whole-walk search from 33962 (width 39000) found nothing, not
  exhaustive: a different route past the forest could still exist.
- Island Palace cave approach (13 waits from the boulder at (46,77)): optimal from 49889.
- Raft landing in East Hyrule (3 waits, both segments 11 and 13): needed.
- Southeast Hyrule walk 108434: 3 frames faster but the next walk needs them back.
- Death Mountain wait at 4461: removable, walk 5214 then needs one more.
- Overworld lag: 15 further walks have no faster arrival at all (472, 2462, 3815, 24583,
  27528 and its two repeats, 51688, 73806, 75835, 76102, 76359, 108016, 108254, 109197,
  111197). Not exhaustive, no hit: 26148 (Parapa approach part 1, done three times),
  75160, 3922. Not searched: 11025, 14526, 18100, 33962 as a whole, 49061 before the
  boulder, 70716/87714, 89105, 106748.
- Spell houses (Jump 13320, Fairy 23358): the dialog is fixed length (no one- or
  two-button press brings `$524==5` forward) and it is started on the earliest frame.
- Dark Link first hit: 58M sequences (R held, up to 4 one-frame presses of A/B/D
  combinations) plus held-press variants, nothing before original 125753.
- Horsehead fight (first hit 32779, dead 32815): old-style wide beams from 4 start
  frames, then the fight solver from 32766 and 32779 with three key/bucket variants.
  Nothing faster. Not exhaustive.
- Hammer cave fight (room 21, 8300-8450): solver returns the movie's own timing.
- Great Palace first block wall (original 115880-116110): width 40000, movie's timing.
- Gooma: solver from the first hit kills 2 frames sooner (v3 timeline 105529 vs 105531).
  Not applied: it is mid-segment and the whole rest of the run would need re-syncing.
  The fight is paced by Gooma's own cycle (five passes about 32-38 frames apart).

## 5. Search recipes that worked

Constraints of the tools: every pnes-tas call must be in a script made only of literal
tool calls (no variables in arguments); `series` returns at most 20000 points per call;
`beam_search` needs `max_frames * width <= 64M` and `width <= 262144`; `beam_apply` and
`search_results` act on the most recent search only, so apply before starting another;
`milestones` cannot look past the end of the movie (use `series` for the ending); a
custom `key` makes "the branch's own path left the search" meaningless. Wide beams in
busy rooms cost about 5 minutes per 100 frames of depth at width 150000 x 24 inputs.

**A. Overworld walk, exhaustive.** `beam_search` from the first overworld frame,
`inputs: ["", "R", "L", "U", "D"]`, `cond` = arrival (`mode==7 && room==N`, or 12 for
a hole, or `mode==0 && room==N` for a town/palace/continent change), `prune:
"ram[$0736]==18 || frame + 16*(abs(ram[$0074]-X)+abs(ram[$0073]-Y)) > D"` with D = the
movie's last step frame + 14, `minimize` the Manhattan distance, `ignore: ["$00-$0F",
"$F5-$F8", "$E0-$EF", "$100-$1FF", "$200-$2FF", "$7E0-$7FF"]`, `max_frames` one less than
the movie needs. With the deadline that tight the state count stays small and the
result says "No state was dropped". For swamp or detours replace the Manhattan term by a
per-column remaining-time table built from the movie's own steps (sum of
`c*(ram[$0074]>=k)` terms).

**B. Dodge at no cost after an RNG change.** Find the first frame where the shifted
movie diverges (compare `series` of X, Y, speed, life against the original at the
offset). Start a beam 30-100 frames before it, `buttons: "RDBA"`, `cond` = the
original's own position a little after the hazard at the original's own frame
(`x >= X && life == L && speed == 24 && y == Y`), `prune` life loss, `maximize` x. If
every fast state dies, add a `bucket` that separates outcomes (sum of the enemy type
bytes `$A1..$A6` for the statue; `(y>>3)*64 + (vy&63)` for projectiles). Apply, then check
that no movie input (a jump) was overwritten at the end of the replaced range.

**C. Fight solver.** From the first hit (or a few frames before):

- `inputs: ["", "R", "L", "D", "RD", "LD", "DB", "RDB", "LDB"]`
- `cond`: boss dead (`ram[$00C7]==0 || ram[$00C7]>127`; for Rebonack
  `ram[$00C7]<=32 && ram[$00C5]==0`)
- `prune: "ram[$0774]<prev(ram[$0774])"`
- `minimize`: remaining boss HP (Rebonack: `(C7>32)*(C7+16) + (C7<=32)*C5`)
- `bucket: "HP*32768 + (ram[$0029]>>2)*512 + (((ram[$0053]-ram[$004D])>>2)&63)*8 +
  (((ram[$0070]+32)&63)>>3)"`
- `key`: a 64-bit hash, `(...((a0)*1000003+a1)*1000003+a2...)`, over `$C7 $29 $3E6 $57D
  $70 $80 $9F $400 $50A (ram[$F7]&$22) $53 $4D (ram[$3D6]>>6) $413 $B4 $76 $AD $5DE
  $774` (add `$C5 $51 $411 $B2 $74 $2D $AB` for a second target). Coarsening the X
  subpixel to quarter pixels and keeping only the Down and B bits of the held buttons
  cuts the state count about 18 times; that is what made it beat the movie. Do not
  ignore `$F7` entirely: a hit needs a new press.
- `width: 262144`. Results are not exhaustive; different buckets give different answers.
- Two-stage variant that gave a frame on Rebonack: solve "earliest phase change" alone,
  apply it, then solve the second phase from that state.
- A local `scan` (4 frames x 24 inputs, tail 8, minimize boss HP) is a quick way to see
  whether a fight has slack at all, but its metric saturates near the end of a fight.

**D. Joining a faster kill.** After the kill run a small beam (`inputs ["", "L", "R"]`)
to the movie's exact waiting state: `ram[$004D]*256+ram[$03D6]==10432 && speed==0 &&
y==176 && ram[$009F]==2 && ram[$003B]==1`. Apply, fill idle up to the frame where the
movie's waiting state held, `branch_splice` delete as many frames as the kill gained, then
`milestones`. Check the crystal frame against the pause: if the crystal comes earlier than
the shifted Start press, delete the spare frame too (door parity).

**E. Faster pass of an enemy or obstacle.** Beam from before the slow stretch to the
movie's state after it (X, speed 24, Y, life) with kill counters equal to the movie's
(`ram[$05E0]==b && ram[$05DF]==s`), `bucket` on kill counter and the sum of enemy HP
`$C2..$C7`, `max_frames` = what the movie needs.

## 6. Open leads, best first

1. **Door phase at Horsehead (segment 7, unchanged from the original, so original
   frames).** Link stops at the boss door at 10352, the worst phase seen; the other
   bosses stop 1.1-1.4 px deeper. Kill 32815, movie reaches the waiting spot about 32920
   (wobbles between 10432 and 10480 while idling), starts the run with R at 33067, jumps
   at 33123, key about 33146, door stop 33248, crystal 33492, restart 33519. Try small
   shifts of the waiting position (multiples of 16 units, both signs, well under the
   384 that loses the key), or a one-frame change of the run start, and watch the stop
   position and the crystal frame. Same check for Helmethead (stop 10640 in v4) and
   Rebonack (already good). Likely 1 frame at Horsehead, possibly 1 at Helmethead.
   The same door mechanic applies to every key door inside the palaces.
2. **Death Mountain cave, segment 1, 2 frames found but not kept.** The 100-XP enemy in
   room 15 can be passed 2 frames sooner (same kill frame 5780, Link further ahead).
   Inputs from frame 5690: 21 idle, DB, LD, R, LD, R, RA, DB, LD, R, LD, 22 R, RA, 4 R,
   20 idle, LDB, R, LD, R, LD, A, DB, R, LD, R, LD, 9 R, idle, 8 R, idle, R, idle, 18 R;
   Link is at X*256+sub 95232 at frame 5818 (movie: 95344 at 5820). Keep frames
   5818-6069 at absolute timing (level-up menu), delete 2 frames at 6070. Then rooms 16,
   19, 20 and the Attack-2 level-up sync 2 early, and in the Hammer cave (room 21) a red
   Daira's projectile (slot `$59/$35`, 2 px/frame along the ground) overtakes Link at
   8879. No dodge found at full speed or with one frame lost (three wide beams from 8780
   and 8848). With an exact one-frame lead instead (4 idle frames at 5820-5823 and one at
   5829, delete 1 at 6070) Link is hit at 6198 in room 15 itself; one dodge beam timed
   out. Ideas: stun or kill the Daira in passing before it throws, different lead sizes
   between 384 and 656 units, or search room 15 after the level-up for the one-frame case.
3. **Fights again**: Helmethead and Rebonack results are not exhaustive; rerun with other
   buckets, from before the jump (add `"RA"`), and with the door parity in mind (a kill
   one frame later can be worth the same if it flips the door phase). Horsehead: try a
   start before the jump with `"RA"` and `"DA"` in the inputs.
4. **Enemy kills inside palaces** (recipe E and the fight solver). Kill frames in the
   original, small/big counters: segment 7 big kills at 29771 30059 30557 31086 31278
   31363; segment 8 at 36532 38442 38679 39721 41110 43291 43762 44010 44310 44584 45714
   46506; segment 9 small at 52981 53633 53640 55897 55908 56147 56858 56997 58298 59070
   59303 and big at 51494 53049 57308 58562 59878 61243; segment 13 big at 93182 94961
   95217 95357 99759 104496 and small in the Great Palace at 115955 116022 116085 116413
   116414 124126. Each gain needs the rest of its segment re-synced (recipe B) and the
   boss re-solved for the new RNG (recipe C), so start with the kills closest to the end
   of a segment: 61243 (room before Rebonack), 46506 (before Helmethead), 31363
   (before Horsehead).
5. **Gooma** (2 frames with the solver) plus anything else in the last segment: worth it
   only together, since the whole of southeast Hyrule and the Great Palace must be
   re-synced once.
6. **Great Palace block rooms** (original rooms at 115692 and 120397, about 640 frames of
   block breaking): only the first wall was searched, narrowly. Block and enemy mechanics
   there are not understood yet.
7. **Not looked at**: Rauru healer-glitch room (original 944, 177 frames standing), Ruto
   trophy dialog (12568), Mido rooms (20758 with 498 frames standing, 22606), the
   remaining long overworld walks listed in section 4, a different Midoro route.
8. **Confirm v4 on FCEUX or BizHawk** before anyone relies on it.
