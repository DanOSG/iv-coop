# TLAD bike races (RoadRash) and gang wars (GangWar1 / GangWar2)

Source: `research/GTAIVMissionScripts/TLAD/{racelauncher,roadrash,malcrace,gangwarc,gangwar1,gangwar2}.txt`. Line numbers are
those files. Statics `l_U<n>` = static n (word index); an array's count is in the word at its own number and its elements
start at the next word; struct field `_fU<off>` = base + off/4 (words). "Inferred" = worked out from the decompile, not
yet seen running; the adapters fingerprint the statics and fall back to the vanilla script (with a log line) on a mismatch.

---------------------------------------------------------------------------------------------------------

## 1. Bike races: `raceLauncher` -> `RoadRash`

### Which scripts
- `racelauncher.txt` is started from `initial.txt:86` (`START_NEW_SCRIPT("raceLauncher", 1024)`). The start circle is
  `l_U362` (blip `l_U366`); the host's ped on foot or bike enters it (`:207`, `LOCATE_CHAR_ANY_MEANS_3D(sub_4678(), ...)`),
  then `g_U12303 = 1`, fade out, `REQUEST_SCRIPT("RoadRash")` / `START_NEW_SCRIPT("RoadRash", 8192)` (`:238-243`).
  Only the host's player is checked, so only the host can start a race (partners are not required to be anywhere).
- `roadrash.txt` (9306 lines) is the race (the Road Rash style race with melee from the bike). Registered in the debug menu at
  `main.txt:2662`. Its friend-race variant is the same script (`"JIMRACE"` :174 and the buddy slot below).
- `malcrace.txt` (9867 lines) is the same race code, but it only runs inside mission `malc2`: story-mission content, left to
  the host's mission sync. Not touched here.
- Not `racesp`: that is TBoGT (activities/races.cpp). RoadRash has **8 racers, not 4** (the older note in `venues.md`
  3.5 says four for both).

### Racers and how they are placed
- Racer array `l_U630`: count word 8, elements of **22 words** from word 631. Inferred and consistent with the next static: the
  race struct `l_U807` starts at 631 + 8 x 22 = 807. Slots: AI racers 0-5, **buddy** `l_U628` = 6 (`:134`, a friend biker
  that rides along: speech `RR_PASS_FRIEND`, `SET_CHAR_ONLY_DAMAGED_BY_PLAYER`, `sub_15619` :1930), **player** `l_U629` = 7
  (`:135`). `sub_15619` (:1909) initialises them (`l_U807._fU320 = 8` :1913, lap 1, checkpoint 0, the player's `_fU56 = 1`,
  `_fU0 = GET_PLAYER_CHAR`).
- Racer fields (words): ped 0, ped model 1 (`sub_19918` :2419 picks both models from `l_U955` / `l_U950`), car 2, car model
  3, checkpoint blip/handle 6-8 (`_fU24` blip, `_fU32` checkpoint, used by the player's `sub_64372` :8065), position 9-11
  (`_fU36`), heading 12, next checkpoint 13 (`_fU52`), flag 14 (`_fU56`, 1 = player), lap 15 (`_fU60`), cruise speed 16
  (`_fU64`), distance to the checkpoint 17 (`_fU68`), status 21 (`_fU84`, **5 = finished**).
- Race struct `l_U807` words: start position 0-2, heading 3 (`_fU12`), checkpoints `_fU16[]` (count word at 4, 24 x 3
  words), checkpoint count 78 (`_fU312`), laps 79 (`_fU316`), racers 80 (`_fU320`), race index 91 (`_fU364`).
- Grid: `sub_21053` (:2527) creates the AI bikes (`CREATE_CAR(_fU12, _fU36 ...)` :2536, rider by
  `CREATE_RANDOM_CHAR_AS_DRIVER` :2544 or `CREATE_CHAR_INSIDE_CAR` :2548/2553), all before the main loop. The player gets
  slot 7's grid spot (`SET_CAR_COORDINATES` :235, a new bike `CREATE_CAR` :226 when `l_U1049`, i.e. the screen was faded).

### State, countdown, finish
- Main loop `:263` `switch (l_U624)`: 0 setup/countdown, 1 racing (set `:452`), 2 over. `l_U625` = 5 (set `:254`) is the grid
  state. The countdown is `l_U920` (initial 4 `:136`; `sub_55752` :7168 steps 4 -> 3 -> 2 -> 1 -> 0 on 1 s timers after a
  3 s intro; 0 = GO). At GO `sub_59360` (:7507) clears every AI rider's tasks, unfreezes its bike and resets its checkpoint.
- Per frame while racing (`:460-530`): `sub_65311` -> `sub_68918` (bike melee, below), `sub_70457`, `sub_73447` (:9200), `sub_73600`
  (:9220, AI progress), `sub_74415`, `sub_64372` (:8065, the player's own progress), `sub_60264` (HUD place from `sub_59571`).
- Progress: `sub_64398` (:8122) `LOCATE_CHAR_IN_CAR_3D(racer ped, checkpoint, l_U37 = 20 ...)`. `sub_73600` for each AI slot: on a
  reached checkpoint `_fU52++`, then `_fU60++` (lap), then `_fU84 = 5` (:9246); if `GET_SCRIPT_TASK_STATUS(ped, 80) == 7` it
  (re)issues `TASK_CAR_DRIVE_TO_COORD(ped, car, next checkpoint, _fU64 ...)` (:9262, :9329/9333); a rider off its bike is warped back
  in when off screen (`WARP_CHAR_INTO_CAR` :9279) or sent `TASK_ENTER_CAR_AS_DRIVER`; rubber-banding teleports with
  `SET_CHAR_COORDINATES` (:9364) and speeds with `SET_DRIVE_TASK_CRUISE_SPEED` (`sub_59704`/`sub_59920`, :7607/7632). Every frame
  `_fU36 = GET_CHAR_COORDINATES(ped)` and `_fU68 = VDIST(_fU36, checkpoint)`, which is what `sub_59571` (:7531) ranks by
  (lap, then checkpoint, then distance): the same rule as racesp.
- **First across the line wins**: `sub_73447` (:9200) fails the race (`PRINT_NOW "LOSEBR"`, `sub_46884`) when any slot 0-6 has
  status 5; the player finishing runs `sub_75435` (:9409: stats, payout, `g_U39118`). Hence a partner who finishes first beats the
  host exactly as an AI would.
- End: the script terminates (statics gone); `g_U38746`/`g_U39117` carry the launcher's result.

### Melee from the bike (the script's own)
`sub_65395` (:8154) is a state machine on `sub_1506()` (= `GET_PLAYER_CHAR(GET_PLAYER_ID())`, so the host): it reads controls 137/138
(controller 51/42 or 84/42), plays `MISSBIKE_COMBAT` anims through `sub_66118`, tests the swing against the 7 other riders
(`sub_67760`) and fills three bit sets (`l_U916`); `sub_68918` (:8661) applies them: AI riders (slot < 6)
`KNOCK_PED_OFF_BIKE` + `APPLY_FORCE_TO_PED` (:8719-8720), buddy / others `APPLY_FORCE_TO_CAR` + a short anim sequence
(:8752-8796), `INCREMENT_INT_STAT(138)`. Single instance: one state in `l_U1097` / `l_U256-258`, so it cannot be run for several
players, and its natives (`KNOCK_PED_OFF_BIKE`, `TASK_PLAY_ANIM`, `IS_CHAR_ON_ANY_BIKE`, ...) have no hash in the repo.

### What the adapter does (`sync/activities/roadrash.cpp`, message 83)
- Waiting: from the script's start, partners within 40 m of the host are remembered as candidates (the host is still at the
  launcher then; it is warped to the grid later).
- Take-over, once, when `l_U624 == 0`, `l_U625 == 5`, `l_U920 >= 1`, every racer has a ped and a bike, and the fingerprint matches
  (`l_U628 == 6`, `l_U629 == 7`, array count 8, 8 racers, 2-24 checkpoints, 1-20 laps, slot 7's ped is the host's with flag 1, all
  laps 1): up to 3 candidates take AI slots 0, 1, 2. Each gets message 83 kind 0 (slot, the slot's bike model, grid position and
  heading), builds that bike there, sits on it, freezes it. The slot's AI bike and rider become the "stand-in": frozen, no
  collision, invincible, 200 m above the grid (re-pinned every frame because GO unfreezes them).
- When the partner's puppet sits on the host's copy of its bike (`coop::puppet_vehicle`, same model) the slot's ped and car words
  are replaced by the puppet and the copy. The script's own checkpoint / lap / place / finish code then runs on them. The "go"
  message (kind 1) releases partners' bikes when `l_U624` becomes 1; a partner not on a bike 5 s after GO is given back to the AI.
- Before-hooks redirect what the script does to a partner's racer (CLEAR_CHAR_TASKS*, TASK_CAR_*, TASK_PERFORM_SEQUENCE,
  TASK_LEAVE_*, WARP_CHAR_INTO_CAR / FROM_CAR_TO_COORD, SET_CHAR_COORDINATES / HEADING, APPLY_FORCE_TO_CAR / PED, SET_CAR_HEADING,
  SET_CAR_ON_GROUND_PROPERLY, FREEZE_CAR_POSITION, SET_CAR_FORWARD_SPEED, SET_DRIVE_TASK_CRUISE_SPEED, DELETE / MARK_AS_NO_LONGER_NEEDED)
  to the stand-in, so the partner's own riding is not fought and cleanup does not delete the partner.
- Result: standings by the script's rule from the last frame of the race; every partner gets "you came Nth of 8" (kind 2) and
  the host a phone text; a race that ended early sends kind 3.

### Left
- `TASK_CAR_DRIVE_TO_COORD` (the AI's drive order; :9262, :9329, :9333) is redirected to the stand-in (0x69715285, from
  FusionFix's natives.ixx); `GET_SCRIPT_TASK_STATUS` is not hooked: the
  order lands on a partner's rider. The vehicle sync overwrites the bike's position every frame, so it should only show as steering
  / wheel noise on the host's copy [verify]. Add the hash row to `kRedirects` to close it.
- `KNOCK_PED_OFF_BIKE` / `TASK_ENTER_CAR_AS_DRIVER` likewise: a host punch that hits a partner's puppet knocks it off the host's
  copy of the bike only; the script then sends it back on (`:9279`).
- Partner bike melee: not scripted. Partners punch through the engine / melee_sync like anywhere else; the script's state machine
  and its hit list (`l_U916`) only know the host. To do it, feed the bits of `l_U916` for a partner's swing (needs their
  swing events and the missing hashes).
- Racer blips (`_fU16`) stay on the stand-ins (above the grid); the checkpoint blips and the GPS track are the host's, shown to
  partners by race_sync.
- Only the first 3 partners that were near the host when the script started take part; the buddy slot is never replaced.

---------------------------------------------------------------------------------------------------------

## 2. Gang wars: `GangWarC` -> `GangWar1` / `GangWar2`

### Which scripts
- `gangwarc.txt` (1779 lines, started `initial.txt:85`, `START_NEW_SCRIPT("GangWarC", 1820)`) is the controller: it adds the
  turf blips (`l_U376/377`, sprite 114, positions `l_U380/390/400/407`, `:170-176`), prints `GW_HELP_01..03`, and on the host
  entering one **on a bike** (`IS_CHAR_ON_ANY_BIKE(sub_1543())`, `:661-700`) sets `g_U12303 = 1`, `SET_PLAYER_CONTROL_ADVANCED`, then
  `sub_8617` (:1085) picks `GangWar1` (75 %) or `GangWar2` (25 %) and `START_NEW_SCRIPT(name, 8192)` (:1124-1139); the war's result
  comes back in `g_U39122` / `g_U39123` / `g_U39219`.
- `gangwar1.txt` (11847 lines, "assault": the Lost ride to the rivals' turf and attack) and `gangwar2.txt` (12709 lines) share one
  structure; their static numbers differ (below). Both call the Lost's `ability_backup` (`:1892` / `:1883`) as the player's backup.

### Structure (GangWar1; GangWar2 in brackets)
- `main` :1-250: picks the gang (`l_U602` 6 or 7, or 1), fades out, `sub_8202` (:1218) saves **the host's ped in `l_U592`**
  (`= GET_PLAYER_CHAR`, :1222 [gw2 :1221]) and builds the war, then `l_U617 = 1` (running) and loops
  `switch (l_U666)` [`l_U663`] (`:219-235`): 0 intro (`sub_8928`), 1 ride to the turf (`sub_50664` :6021 [`sub_50384`]),
  2 approach (`sub_82168` :10434 [`sub_97210` :11530]), 3 fight (`sub_83549` :10590 [`sub_98190` :11619]), -1 over.
  After the loop: `l_U619 == 1` -> won (`sub_92452` :11565: stat 177, `g_U39219++` = wars won, cash `1000 + wars x 250`, max 15000),
  `l_U618 == 1` -> failed (`sub_97710` :12295).
- Entities: rival peds `l_U809[28]` [`l_U850[20]`], rival cars `l_U1002[7]` [`l_U1062[5]`], backup peds `l_U783[12]`, allied Lost bikers
  `l_U838[6]` [`l_U871`], the friend riders `g_U11081[2]` / `g_U11028`, `l_U845[0]` (friend struct). Rivals use the relationship
  groups: `SET_CHAR_RELATIONSHIP(ped, 5, 0)` (hate group 0 = the player's) in stage 3.
- Stage 1 -> 2 when the host (`l_U592`) is within 450 m of the turf `l_U719` (`:6102` `l_U666++`; creates the blips of every
  rival, `SET_WANTED_MULTIPLIER 0.05`).
- Stage 2: rivals stand around unaware. The fight begins (`l_U666 = 3`, :10469-10505 [gw2 :11565-11601]) when a rival
  `HAS_CHAR_BEEN_DAMAGED_BY_CHAR(rival, l_U592)`, the host is within 8 x 15 x 4 m (x 10 x 17 x 4 if armed) of one, a bullet is in
  the area of one (`IS_BULLET_IN_AREA`), a rival car was damaged by or has the host in it. All of it keyed on `l_U592`.
- Stage 3 (`l_U622 == 0` init): every rival `TASK_COMBAT(rival, l_U592)` (so they all go for the host), allies `TASK_COMBAT` their
  rival; backup waves: `sub_88559` (:11128) schedules up to three arrivals (probability falls with `g_U39219`, 10-60 s timers)
  and `sub_89814` creates them; vehicle variant (`l_U1061 == 1`, 25 %): one rival car `l_U1002[1]` to destroy, cash pickups when it dies.
- **Win**: `sub_91513` (:11461) each stage-3 frame: every ped in `l_U783[12]` and `l_U809[28]` missing / dead / injured (or, in
  the vehicle variant, the car dead or sunk) -> `l_U666 = -1`, `l_U619 = 1` (:11550). It does not look at who killed them, so
  **partners' kills already count**.
- **Fail**: `sub_58138` (:6950): the friend `l_U845[0]`, `g_U11081[0..1]` or any of `l_U838[0..5]` dead -> `GW_FAIL_03`,
  `l_U618 = 1`; the host dying (`HAS_DEATHARREST_EXECUTED`, `sub_1150` :255) too.
- No kill counter or wave number exists in the script (only `g_U39219` = wars won, saved). Its "HUD" is the rival blips, `PRINT_NOW`
  `GW_COMMAND_*`, `GW_FAIL_03` and help text `Leader_4`; all go through `PRINT_*`/blip natives from a story script, which
  story_sync already replicates to partners (GangWar1/2 are not in the always-local list).

### What is already covered
Rival peds and cars, backup, allied bikers, blips, print/help lines (story_sync + entity_sync, host-owned mission entities); the
win check; rewards (`ADD_SCORE` -> payout hook).

### What the adapter does (`sync/activities/gangwars.cpp`, no message)
A partner's damage reaches the host's copy only as a health loss on the entity (entity_sync `apply_damage`, no attacker), so the
script's `HAS_CHAR_BEEN_DAMAGED_BY_CHAR(.., l_U592)` never sees it, and the stage 2 -> 3 checks look only at the host. If the
partners get to the rivals first (or snipe them) the war would sit in stage 2: rivals unaware, stage 3's win check never run, even
after every rival is dead. The adapter, while stage == 2 and the host's ped word matches (fingerprint: `l_U592` = host ped, array
count words 28/7 [20/5], stage in -1..3, running flag 0/1), writes stage = 3 as soon as a rival ped or car lost health or died
since stage 2 began, or any partner is within 15 m (8 m up/down) of a living rival. Stage 3 is exactly what the script would have
entered when the host arrived. Each transition is logged.

### Left
- Rivals `TASK_COMBAT` the host only (no `TASK_COMBAT` hash in the repo, so no redirect to the nearest partner); they will still
  shoot partners who are close through the engine's relationship rules, if the puppets' relationship group is the player's group
  (group 0) [verify in game].
- Kill counts per player: the host's copy has no attacker for a partner's damage, so a per-player tally would be guesswork; the
  script keeps no kill count anyway.
- Stage 1 (the ride) stays host-led: allied bikers follow the host.

---------------------------------------------------------------------------------------------------------

## Hashes used / missing
In the repo (used): CLEAR_CHAR_TASKS, CLEAR_CHAR_TASKS_IMMEDIATELY, TASK_CAR_MISSION(_COORS_TARGET), TASK_CAR_TEMP_ACTION,
TASK_CAR_DRIVE_WANDER, TASK_PERFORM_SEQUENCE, TASK_LEAVE_ANY_CAR, TASK_LEAVE_CAR_IMMEDIATELY, WARP_CHAR_INTO_CAR,
WARP_CHAR_FROM_CAR_TO_COORD, SET_CHAR_COORDINATES, SET_CHAR_HEADING, APPLY_FORCE_TO_CAR, APPLY_FORCE_TO_PED (coverage_natives.inc),
SET_DRIVE_TASK_CRUISE_SPEED, DELETE_CHAR / CAR, MARK_*_AS_NO_LONGER_NEEDED, REMOVE_CHAR_ELEGANTLY, SET_CAR_HEADING,
SET_CAR_ON_GROUND_PROPERLY, FREEZE_CAR_POSITION, SET_CAR_FORWARD_SPEED, GET_CHAR_HEALTH, GET_CAR_HEALTH, IS_CHAR_DEAD.
Not in the repo when this was written (most are in FusionFix's natives.ixx now): GET_SCRIPT_TASK_STATUS, KNOCK_PED_OFF_BIKE, TASK_ENTER_CAR_AS_DRIVER, TASK_COMBAT,
TASK_PLAY_ANIM, SET_CAR_COORDINATES, SET_CHAR_PROOFS, SET_CAR_PROOFS, IS_CHAR_ON_ANY_BIKE.
