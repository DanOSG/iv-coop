# TBoGT fight club, drug wars and the "triathlon" (racesp type 7) - research for several players

Sources: `research/GTAIVMissionScripts/TBOGT/{fightclublauncher,fightclubring,fightclubscreen,drugwarscontrol,drugwarsdeal,
drugwarspickup,drugwarsconvoy,drugwarsshipment,racesplauncher,racesp,parachutelauncher}.txt` (line numbers below are those
files). Conventions as in pool.md/darts.md: `l_U<n>` is static word `n`, an array `l_U<n>[k]` is word `n+1+k`, a struct
field `_fU<b>` is word `base+b/4`; statics are `*(int32**)(find_thread(name)+0x58)` (`activity_seats::statics("<lower
case name>")`). `sub_N` numbers are code offsets, not line numbers; the line of each is given where it matters.

## 0. Three findings that change the plan

1. **The TBoGT "triathlon" is a parachute, boat and car race, not swim/bike/run.** `racesplauncher` (420 lines) has only
   three start circles (racesplauncher :27-30 `l_U471/474/477`) and every one of them starts `racesp` with a *mixed
   vehicle race*: `sub_13822` (racesp :2188-2209) picks the race index `l_U877._fU848` = 8 / 9 / 7 by circle, and
   `sub_14165` (:2288-2727) gives all three the race type `_fU852 = 7` (:2486, 2618, 2680, 2724). Checkpoint legs
   (`_fU620[i]`): 1 = skydive and land in water (one checkpoint), 2 = boat (9 checkpoints on race 7), 3 = car (17-18
   checkpoints). Race indexes 0-6 (heli, boat, "R_EAST"/"R_JERSEY" car races, quadathlon) exist in the data but nothing in
   `racesp` can select them in this game version (`sub_13822` is the only writer of `_fU848`, :2192, 2198, 2204).
2. **`activities/races.cpp` therefore never takes over a TBoGT race**: its fingerprint wants the race type word
   (`l_U877._fU852` = static 1090) in 0..2 and says "boats/helis/mixed stay vanilla" for anything else, but the only
   values that ever occur are 7 (and 3-6 in data that is unreachable). It has been logging "stay vanilla" since it landed.
   The mixed race is handled by the new `activities/triathlon.cpp`.
3. **These natives are needed but their hashes are not in the repo** (LOCATE_CHAR_ANY_MEANS_3D, LOCATE_CHAR_ANY_MEANS_CHAR_3D,
   LOCATE_CHAR_ON_FOOT_3D, LOCATE_CHAR_IN_CAR_3D, TASK_COMBAT, HAS_PLAYER_COLLECTED_PICKUP, IS_CHAR_INJURED,
   IS_CHAR_IN_ANY_CAR as a hook target (the invoker wrapper exists, a hook only needs the same hash), IS_CHAR_IN_WATER).
   The adapters below only use hooks on natives whose hashes are already in `natives.h` or in existing code. What that
   costs is listed per activity ("not done").

## 1. Cage fighting (fight club)

### Scripts and start
- `fightclublauncher` (410 lines, host only): enters at (-396.61,1463.02,15.52) r=7 with `g_U15811[25]==1`, help
  `FIGHT_HELP`, then `START_NEW_SCRIPT("FightClubRing", 1820)` (:137). `FightClubScreen` (the HUD) is requested by
  `sub_9371` (fightclubring :1420, `g_U43590 = 1`).
- `fightclubring` (7258 lines) is one big state machine on `l_U963` (main loop :140-250):
  0 idle: `LOCATE_CHAR_ANY_MEANS_3D(player, l_U323 = (-394.05,1483.98,9.70), 50 m)` (:153), `sub_3822` (:618) shows the
  "press LB" help and waits for `IS_CONTROL_PRESSED(2, 23)`; 1 intro door camera and menu (`sub_6968` :1161-1287): hold
  control 78 (`sub_8090` :1338) = **$50, bet on two AI fighters** (`l_U1013 = 0`, :1206-1221), hold control 79
  (`sub_8300` :1347) = **$100, fight yourself** (`l_U1013 = 1`, :1227-1241), 23 leaves; 2 fade out, load models/anims
  (`sub_8662` :1365), place the crowd and the player (`sub_9423` :1427 -> `sub_10007` :1472 `sub_10050` puts the player at
  `l_U151` = (-388.26,1492.73,9.71) heading `l_U339` = 298); 3 `SET_CHAR_HEALTH(player, 200)` (:212); **4 fight mode**
  (`sub_19906` :2718); **5 bet mode** (`sub_41741` :5395: fighters `l_U532[0]`/`[1]` spawn at `l_U144` and fight each
  other, the player watches from `l_U982` = (-384.35,1480.52,9.71), picks left/right with (2,132)/(2,133), the bet is
  `ADD_SCORE(player, -bet)` :5561); 6/7 bet result; 8 exit (`sub_54850` :7005-7086: fade out, `SET_CHAR_COORDINATES(player,
  l_U979 = (-397.44,1474.17,9.97), l_U1007)` :7030, give the saved weapons back, `TERMINATE_THIS_SCRIPT` :7079).

### Who is "the player"
Everything goes through `sub_1354()` = `GET_PLAYER_CHAR(CONVERT_INT_TO_PLAYERINDEX(GET_PLAYER_ID()))` (:341-347) and
`sub_1261()` = the player index (:336). There are no per-player arrays. The main loop only runs while
`NOT IS_CHAR_INJURED(sub_1354())` (:144) so a dead player stalls it; real player death goes through
`HAS_DEATHARREST_EXECUTED` (:126-131) -> cleanup -> the script ends. Leaving the ring area (`sub_2895` :552: the door
box (-377.57,1492.28) or the angled area by the cage door) ends the match with `FCDisqual` and state 8 (:523-550).

### Fight mode (what decides a result)
- Round `l_U972` (6,5,4,3,2,1 = rounds A-F, :2756-3191) and fight `l_U974` (0..2). Fight sub-state `l_U1133`:
  0 = set up the next opponent (`sub_29202` :4497: `CREATE_CHAR(8, model, door)` :4518, `SET_CHAR_HEALTH(opp, arg)` :4541,
  health 300/200 by round; `sub_30670` :4675: walk to `l_U118[n]` then `TASK_COMBAT(opp, sub_1354())` :4684), 2 = fighting
  (:2970-3191), 4 = post-round menu (`FightChoice` :3237, control 78 pays $50 and goes to bet mode :3285), 5 = belt scene
  after the last round (`AWARD_ACHIEVEMENT(59)`, `ADD_SCORE(player, 4000)` :3384).
- **A fight is won when `IS_CHAR_INJURED(l_U532[0|1|3])`** (:2997-3022, then `INCREMENT_INT_STAT(209)`, `l_U1133 = 0`, `l_U974++`;
  after the third fight `l_U1133 = 4` or 5). It does not matter who hurt the opponent. The only player-only reads are the
  taunt timer `HAS_CHAR_BEEN_DAMAGED_BY_CHAR(opp, player)` (`sub_33734` :4795, a 15 s idle opponent taunts then
  `TASK_COMBAT(opp, sub_1354())` again) and `sub_33206` (crowd cheers when either health < 150).
- Opponent AI uses the combat decision makers `l_U474/475` and relationship group 5 vs the player group
  (`SET_CHAR_RELATIONSHIP(opp, 5, 0)` :4539). Money: `ADD_SCORE(-50)` :1212 / `-100` :1231 / `+4000` :3384 only to the
  host's player (`story_sync` mirrors positive payouts when "shared payouts" is on).
- Two-player-ness: the script has no second human seat and no way to make two humans fight each other. The crowd
  (`l_U477[0..52]`), the bookie `l_U531`, and two to four fighters are script peds.

### Decision
**Turn by turn against the AI**, not human vs human. Reasons: (a) the opponent slot is a script-created ped whose
health the script sets (180-300) and whose death ends the fight; putting a partner's puppet in it would set the
partner's health and needs a winner rule the script does not have (venues.md 3.3 rated it high risk); (b) the fight is
already "the player vs one opponent at a time", so rotating *whose character is the player* (the `activity_seats`
idea: `GET_PLAYER_CHAR` returns the active human) gives every human the real fight, the real opponent AI and the real
win/lose flow with no new rules; (c) it needs no second script seat. The cost: players take turns, one fight each.

### What the adapter does (`activities/fight_club.cpp`, message 86 for the partner side)
Fight mode (`l_U963 == 4`, `l_U1013 == 1`) with at least one partner within 20 m of the host starts the rotation. Members
= host first, then partners in session order. The member whose turn it is becomes `GET_PLAYER_CHAR` for `fightclubring`
only (after-hook on `GET_PLAYER_CHAR`, 0x511454A9), so the opponent's `TASK_COMBAT`, the disqualification box, the
health reads and the "player injured" gate all use that human's puppet. When `l_U1133` leaves 2 (fight over) the turn
passes on. On a post-round menu or the belt scene (`l_U1133` 4/5) and in the exit state (8) the host is "the player" again,
because the menu, the cutscene cameras, the money and the exit teleport (`SET_CHAR_COORDINATES(player, l_U979)`) are
host-side. Before a turn the previous fighter is moved to the waiting spot `l_U982` and the new one to the ring spot `l_U151`
(host: `SET_CHAR_COORDINATES`; partner: message 86 "move"). The script's own `SET_CHAR_COORDINATES`/`SET_CHAR_HEADING`
on the active partner's puppet (it would otherwise be overwritten by the partner's movement stream) are forwarded to
that partner as "move" messages. A partner whose puppet is dead or gone for 1.5 s loses the turn (the stalled main loop
would hang the whole club); the next fighter takes over the same opponent.
Not done: human vs human; partners betting (their own money); `TASK_COMBAT` retargeting of an opponent already fighting
someone else (no hash; the script retargets by itself after the 15 s taunt); crowd and bookie are the host's.

## 2. Drug wars

### Scripts
- `drugwarscontrol` (1112 lines, `initial`; host): four site families of 3/3/2/2 map blips (:78-87), 120 s between
  offers (:614, 682, 747, 812), trigger = `LOCATE_CHAR_ANY_MEANS_3D(player, site)` (:631...), `sub_2154` (:305: not wanted,
  no mission, not in a friend activity...), then `g_U12379 = 1`, `SET_PLAYER_CONTROL_ADVANCED(player, 0,1,1)` (:674) and the
  next state `sub_8003` (:1015-1110) picks one script by dice (:1032-1048): Convoy 25 %, Pickup 25 %, Deal 25 %,
  Shipment 25 %. It sets `g_U42894 = 1` while a war runs and waits for it to drop. Wars won: `g_U42919` (rewards at 10/20/
  30/40/50: :883-948; `g_U42920` = the achievement count).
- `DrugWarsDeal` (9364 lines), `DrugWarsPickup` (9412), `DrugWarsConvoy` (8108), `DrugWarsShipment` (8565) share one code
  base (same sub names, same statics): main loop `switch (l_U886)` (deal :215-232): 0 set-up, 1 go to the site
  (`sub_34595` :3748), 2 approach (`sub_66381` :6627), 3 the fight (`sub_73452` :7403), 4 get away / deliver (`sub_75990` :7746).
  `l_U740 = 1` runs the win routine (`sub_90848` deal :9132: `g_U42919++` :9137, payout 4000-15000 by `g_U42919`, minus 1000
  per dead ally, `ADD_SCORE(player, payout)` :9233), `l_U739 = 1` the loss (`sub_92227` :9344).

### Statics shared by all four (checked against the four files)
`l_U886` state; `l_U917` site; `l_U739` lose flag; `l_U740` win flag; enemy peds `l_U1249[25]` (words 1250-1274), `l_U1275[25]`
(deal only really), `l_U1439[50]` (reinforcements), `l_U1562[21]` (more, e.g. shipment guards); enemy cars `l_U1311[6]`,
`l_U1318[6]`; allies `l_U1607[2]` (the player's two gang members, `SET_GROUP_MEMBER(player group)` deal :5952); target car
convoy `l_U1311[0]`, convoy health limit `l_U928` (convoy :203); loot pickup `l_U1856` deal / `l_U1388` shipment;
drop-off `l_U1029[l_U922]`.

### Who is "the player"
Again only `sub_2048()`/`sub_1950()`/`sub_1853()`/`sub_1884()` (deal/convoy/pickup/shipment) = `GET_PLAYER_CHAR(host)`:
- **detection** (deal/pickup/shipment, state 2): `HAS_CHAR_BEEN_DAMAGED_BY_CHAR(enemy, player)` (deal :6905, :7176;
  pickup :6535; convoy :5741; shipment :6413), `HAS_CAR_BEEN_DAMAGED_BY_CHAR(enemy car, player)` (deal :6936),
  proximity (`LOCATE_CHAR_ANY_MEANS_CHAR_3D(player, enemy, 10-20 m)`) and `IS_CHAR_IN_CAR(player, enemy car)`; bullets
  anywhere near an enemy also alert (`IS_BULLET_IN_AREA`, :6924), so shooting partners already alert them;
- **the target car** (convoy :6660, :7135, pickup :6855-7197): `IS_CHAR_IN_CAR(player, l_U1311[0])` and `LOCATE_CHAR_..._3D(player,
  drop-off)` (convoy :7268, 7283); a partner driving it with the host as a passenger satisfies both without any hook
  (`IS_CHAR_IN_CAR` is true for any seat);
- **loot** (deal :7294, shipment :6952): `HAS_PLAYER_COLLECTED_PICKUP(0, pickup)`: host only;
- distances and despawns use the host (`sub_59370(enemy, player)` > 320/550 releases the enemy, deal :6699-6850), and the
  fail rule "target more than 300 m from the player and off screen" (`sub_75204` :7711);
- enemies in cars are tasked at the host only (`TASK_COMBAT(enemy, player)` deal :7500, 7577); everyone else reacts through
  relationship groups, so partner puppets (player group) are shot at too.
There is **no kill counter** and no timer to sync: a wave is over when the enemy handles are injured (`IS_CHAR_INJURED`, any
killer). The only timer is the convoy truck health limit; the score (`g_U42919`) and the payout are the host's globals;
the HUD is `DrugWarScreen` (replicated by `story/hud`), the camera cuts are `scene_cam` story cameras.

### What the adapter does (`activities/drug_wars.cpp`)
- after-hooks (script name starting `drugwars` only) so partners count as the player: `HAS_CHAR_BEEN_DAMAGED_BY_CHAR` and
  `HAS_CAR_BEEN_DAMAGED_BY_CHAR` with the host as the attacker also answer true when a partner's puppet damaged the victim;
  `IS_CHAR_IN_CAR(host, car)` also answers true when a partner is in it;
- a kill tally per human: the four enemy arrays above are polled every frame; an enemy seen alive and then dead is
  credited to everyone who `HAS_CHAR_BEEN_DAMAGED_BY_CHAR` it; at win/loss (`l_U740` / `l_U739`) the tally and the payout
  seen on `ADD_SCORE` are announced to everyone (phone text on the host, message 86 to partners);
- the payout itself is the existing `story_sync` mirror (every positive `ADD_SCORE` of a story script, "shared payouts").
Not done (no hash in the repo): proximity/`LOCATE` unions (a partner near the drop-off while the host is far does nothing),
partners collecting the loot pickup, retargeting car-borne enemies, the 300 m fail rule for partners chasing alone.
Remaining risk: whether damage by a partner's puppet is attributed to that puppet in the host's copy of the enemy
(`HAS_CHAR_BEEN_DAMAGED_BY_CHAR(enemy, puppet)`); if not, partners' kills show as 0 in the tally but still end the war.

## 3. The mixed race ("triathlon", racesp type 7)

### Script flow (racesp 8865 lines)
- Racer array `l_U1129[4]` (count word 1129), the player is slot `l_U1128 = 3` (:173); per racer: `_fU0` ped, `_fU8` car,
  `_fU12` model (`sub_24166` = 1063483177 for the player, :2779), `_fU24`/`_fU28` blips, `_fU32` checkpoint, `_fU36` position,
  `_fU48` heading, `_fU52` next checkpoint index, `_fU56` the checkpoint after, `_fU60` lap, `_fU68` distance, `_fU72` status
  (5 = finished). Race struct `l_U877`: checkpoints `_fU16[i]` vec3, legs `_fU620[i]`, count `_fU824`, laps `_fU828` (1),
  racers `_fU832` (4), index `_fU848` (7/8/9), type `_fU852` (7), boat spots `_fU928[4]` + headings `_fU980[4]`, car spots
  `_fU856[4]` + headings `_fU908[4]` (:2600-2615 for race 7). Stage `l_U874` (0 grid/countdown, 1 running, 2 cleanup),
  sub-stage `l_U875` (5 = grid populated, set :2277), checkpoint radius `l_U42 = 20` (:44).
- Set-up: `sub_28109` (:3239) builds the three AI racers as **parachuting peds** (`CREATE_CHAR(7, 504377658, grid pos in the
  sky above `_fU0`, z 650)`, `SET_PARACHUTE_PED_DESTINATION(ped, _fU928[I])`, `FORCE_ENTER_FREE_FALL` via `g_U2692`
  :3249-3262); the player's intro `sub_30163` (:3359-3432) puts the player in a heli (`l_U1457`, model -1660661558),
  fades in and makes them dive (`Free_Fall`/`PARACHUTE`, `sub_24213` registers them in the global parachute table
  `g_U2692`, element 18 words; `parachutelauncher`/`parachute_player`/`parachute_ai` run on that table and are always
  local scripts). Countdown `sub_32209` (:3576-3638) runs while they fall; `HAS_RACE_COUNTDOWN_AND_FLYBY_FINISHED` -> stage 1.
- Progress: `sub_40021` (:4360) advances the **player's** `_fU52`: `sub_40055` (:4428) = is the racer in the right state for
  that leg (leg 1: not landed, leg 2: `IS_CHAR_IN_ANY_BOAT`, leg 3: in a car that is not a boat), `sub_40913` (:4560) = within
  `l_U42` (20 m, z 40 m) of the checkpoint (leg 1: any time in water). The AI racers advance in `sub_55779` (:6190-6250,
  `_fU72 = 5` at :6244) only while in their vehicle and near the checkpoint, with warps when the player is far
  (:6260-6271) and transition sequences boat->car (:6286-6353).
- Vehicles appear by the player's leg: **boats** for all four slots when the player's leg is 2 (`sub_42024` :4601-4677: models
  -1205801634 / -1731432653 / 861409633 / 944930284 for slots 0/1/2/3 at `_fU928[I]`, :4626-4638), **cars** for all four when
  the leg is 3 (`sub_43103` :4696-4863, `l_U1488[4]`: 1063483177 / -1696146015 / -591610296 / 1063483177 at `_fU856[I]`).
- Result: **the race ends the moment any racer finishes.** The player finishing (`_fU72 == 5`, :377) runs `sub_60080`
  (:6569: `ADD_SCORE(player, 1000)` flat, `g_U42998/7/9 = 1` for race 7/8/9, achievement when all three are done, then
  cleanup `sub_2072` :414 and `TERMINATE_THIS_SCRIPT`); an AI finishing first prints `LOSEBR2` (`sub_55603` :6170-6188) and
  runs `sub_42800` (:4679) = cleanup. There is no place table: the HUD (`RacesScreen`, `sub_34378` :3789) shows
  `sub_2125` (:453) = rank by lap, checkpoint, distance.

### Why not "partners in the AI slots" (as races.cpp does for car races)
A partner would need the parachute (`g_U2692` entry, `FORCE_ENTER_FREE_FALL`, a local `parachute_player` that is only started when
the engine thinks the player boarded a heli), then be warped into script-created boats and cars by script code that targets the
AI ped. Each of those is a global/engine state of the partner's machine that this repo has no accessors or hashes for, and the
existing redirect pattern would have to handle three vehicle types per slot. Too much to do blind.

### What the adapter does (`activities/triathlon.cpp`, message 85)
Partners are **extra racers beside the script's four**, tracked by the adapter from their puppet's position (the same
checkpoint list the script uses, found in the statics by matching the race's first checkpoint, 20 m radius, z 40 m, in
order, with one skipped checkpoint tolerated). Up to three partners near the start when the grid is populated (stage 0,
sub-stage 5) are entered. They skip the dive and join when the host lands (the host's `_fU52` reaches 1): each gets a boat of
its slot's model built beside that slot's boat spot (message 85 "vehicle", the partner builds it, as races.cpp does for
grid cars) and sits in it; when a partner reaches the first leg-3 checkpoint they get the car of their slot's model at the
car spot. A partner finishing is told their place at once; when the script ends (host or AI finished, or a wreck) everyone
still racing gets their place from the standings (finish time, then checkpoint index, then distance), the results go to all
entrants and to the host's phone text. Places count the host and the three AI racers (read from the racer array `_fU52`,
`_fU72`) and the other partners.
Not done: the skydive for partners (no parachute accessors), a finishing partner ending the race, partner payouts (the
script's flat $1000 goes to the host and is mirrored by `story_sync` only when the host wins), car races (unreachable).
