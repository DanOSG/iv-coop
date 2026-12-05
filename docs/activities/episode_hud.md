# Episode HUD: what the scripts draw and what `story/hud` captures

Source: `research/GTAIVMissionScripts/{IV,TLAD,TBOGT}/*.txt` (line numbers are those files). Counts are scripts or call
sites found by grepping the decompile. "Local" = the script is in `is_story_script`'s always-local list
(`spcellphone*`, `parachute*`, `*stattracker`, `*vendor`, `dancing`, `clubsecurity`, `basejump*`), so each player runs
their own copy and nothing needs replicating.

## What the engine's own counters and timers do

Nothing in any of the three games calls `DISPLAY_ONSCREEN_COUNTER*`, `DISPLAY_ONSCREEN_TIMER*`, `DISPLAY_NTH_ONSCREEN_*`
or `FREEZE_ONSCREEN_TIMER`. The only references are one `CLEAR_ONSCREEN_COUNTER` and one `CLEAR_ONSCREEN_TIMER` in IV.
So there is no persistent counter/timer state to replicate. Every meter in the episodes is drawn by the script each
frame with `DISPLAY_TEXT*`, `DRAW_RECT` and `DRAW_SPRITE`, which `story/hud` already captured (sprites with their
texture dictionary and name: `LOAD_TXD` / `GET_TXD` / `GET_TEXTURE` / `GET_TEXTURE_FROM_STREAMED_TXD`; no episode
script uses anything else to get a texture handle). The partner loads the same dictionary itself.

Also checked and not needed: `SET_STAT_FRONTEND_*` / `REGISTER_STRING_FOR_FRONTEND_STAT` (`e1stattracker` 204 call
sites, `e2stattracker` 947) belong to the local stat trackers; `DISPLAY_RADAR` / `DISPLAY_HUD` are already part of the
mission-state sync.

## What was missing, ranked by use in story (non-local) scripts

| Native (hash) | Where | Notes |
| --- | --- | --- |
| `DRAW_SPRITE_WITH_UV_COORDS` (0x2D1D17C9, 14 args) | TBoGT `racesp.txt:8854`, `brother2.txt:11665` | The **nitro meter** (`nitrohud` dictionary, `NitrousRED` clipped by UV): TBoGT street races (`racesp`) and the race mission `brother2`. The old format's 10-argument limit dropped it. Highest value. |
| `DRAW_FRONTEND_HELPER_TEXT` + `INIT_FRONTEND_HELPER_TEXT` (0x44E14770, 0x617B191D) | TBoGT `racesscreen.txt:145-146`, `drugwarscreen.txt:155-156`; local: `basejumpscreen.txt:146-147`, `missionstattracker.txt` x13, `puzzle`, `spcellphonenetwork` | The button-prompt bar on the race and drug-war results screens (`ResultsDesc3`, `ResultsExitBut`). |
| `SET_SPRITES_DRAW_BEFORE_FADE` (0x615959BA) | 60 call sites in TBoGT, 27 in TLAD, 15 in IV | Sprite draw-order flag (before or after the screen fade). Without it replayed sprites can draw on the wrong side of a fade. |
| `DRAW_CURVED_WINDOW` (0x4B684D0B, 5 args) | TLAD `ability_stats.txt:379`, IV `multitutorial.txt:3879` | The panel behind TLAD's ability stats list (its text and rects were already captured). |
| `DRAW_COLOURED_CYLINDER` (0x309860C4, 9 args), `DRAW_SPHERE` (0x769F6E66, 4 args) | TBoGT `brother3.txt:7951`, `brother1.txt:10278`, `tony11.txt:15203`; IV `empiredown`, `empiretelescope` | World markers in missions. World coordinates mean the same on every machine. |
| `DRAW_SPRITE_WITH_FIXED_ROTATION` (0x7CB404D4, 10 args) | TBoGT `dancing.txt:5138-5469` | Club dancing is local, so currently moot. Handled like `DRAW_SPRITE` for completeness. |

Not captured, with reasons:

- `DISPLAY_TEXT_SUBSTRING`, `DISPLAY_TEXT_WITH_LITERAL_SUBSTRING`: only the phone (local).
- `DISPLAY_TEXT_WITH_BLIP_NAME` (`taxi.txt`, all three games): its argument is a blip handle, which differs per machine.
- `DISPLAY_ALTIMETER_THIS_FRAME` (TBoGT `parachutelauncher.txt:777`): local parachute script, shows the local player's altitude.
- `SET_MULTIPLAYER_HUD_TIME` (`vigilante.txt`, `multitutorial.txt`): engine string state, not used by story missions.
- `DRAW_SPRITE_PHOTO`, `DRAW_MOVIE` (`spcellphonemain`, `ambtv`): phone and ambient TV.
- `DRAW_LIGHT_WITH_RANGE`: a lighting effect, not HUD.

Already captured before this change and used by the episodes (useful for testing): TLAD `gangwarc` / `racelauncher`
(sprites 1458-2167, `DISPLAY_TEXT_WITH_NUMBER`), `malcrace` / `roadrash` (race text 7678-7927), `ability_stats`,
`recurringloststats` (bar rects 991-997); TBoGT `rocco1`, `tony3`, `golf` (sprite and rect meters), `bulgarin2`
(`DRAW_CHECKPOINT_WITH_ALPHA`).

## How it is replicated

All of it rides the existing `StoryMsg::Hud` (32) draw list, with the same filter (host, `is_story_script`, not while a
script renders to an in-world screen). The only wire change is an optional extension section after the list; see
`docs/ARCHITECTURE.md` (story/hud).
