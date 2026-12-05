# Changelog

## 0.11.0

- **Invite friends through Steam:** while hosting, open the Steam overlay, right-click a friend and choose Invite to
  game. Accepting joins your game (Steam starts GTA IV if it isn't running).
- **Getting in and out of cars:** friends now open the door and climb in or out instead of popping into the seat.
- **Armour works against friends' gunfire** and explosions, using it up before health like any other hit.
- **More of the story syncs:** missions that clear an area of traffic, people or police now clear it for everyone;
  mission cars' damage, smoke and fire match; blips a mission puts on people or cars it took over (rather than
  spawned) show for everyone.
- **Cutscenes:** the main character in a friend's copy of a cutscene wears the host's actual clothes.
- **More of the on-screen display shows for friends:** The Ballad of Gay Tony's nitro meter in races, the results
  screens' button prompts, The Lost and Damned's stats panel, and mission markers drawn as cylinders and spheres.
- **The Lost and Damned:** up to three friends race as themselves in the bike races (their own bike, their own place),
  and gang wars start and finish properly when friends get there first or do the killing.
- **The Ballad of Gay Tony:**
  - **Fight club:** everyone takes their turn in the ring against the club's fighters.
  - **Drug wars:** friends count as much as the host: their shots start the fight, they can drive the target car
    and make the drop-off, and the end shows who took out how many.
  - **Races:** the race circles start the mixed skydive, speedboat and car race. Friends now race it alongside you,
    with their own boat and car and their own place. (0.9.0 said TBoGT races were in, but that adapter never
    engaged: these races were never the type it looked for.)
  - **Nightclubs:** going through a club's door no longer risks leaving a friend stuck on a black screen.

## 0.10.0

- **More characters:** Multiplayer > Character > Model now offers ordinary city looks as well as the multiplayer
  man and woman: street, uptown, punk, business, executive, old timer, bouncer, biker, mobster, Russian, and three
  women. Every outfit, hat and glasses option still applies. A look the current episode doesn't have is skipped.
- **Your weapons stay with you** when your character changes (joining, leaving, or switching looks): weapons, ammo,
  the one in your hand, health and armour carry over.
- **Shared traffic amount:** Co-op Settings > Ambient sync is now Off / Low / Mid / High / Max (8, 12, 20 or 32
  shared cars). Mid is the old amount. Players on 0.9.3 joining a 0.10.0 host get Mid.

## 0.9.3

Fixes for the bugs testers reported (thank you!):

- Fixed a crash on the joining player's side the moment a story cutscene started (#1, seen in Roman's mission
  "Three's a Crowd").
- A mission car the host drives no longer shows up twice for friends, one copy clipping under the other (#4).
- Alt-Tabbing (or anything else that pauses the game for a moment) no longer drops friends from the session when
  playing over Steam (#3).
- After rejoining, the other players are visible and solid again (they could be invisible, and couldn't be hit or
  interacted with) (#3).
- Shooting a friend's car now damages it: burst tyres, broken windows and lost health show for everyone (#5).
- Lower ping over Steam: the connection no longer waits on the game's frame rate (#6).

Shared traffic is still off by default (Co-op Settings > Ambient sync), so each player's traffic is their own unless
the host turns it on.

## 0.9.2

Sorry for the quiet few weeks: GTA 6 came out and I was busy playing it. Back on this now, and thanks to everyone who
tested and reported bugs.

- Fixed the host crashing when getting into a car a friend was driving or sitting in (issue #2). Fix by dyeness
  (pull request #7): each friend's character now has its own group, which the game's car-entry code expects.
- The game is never asked who sits in an empty passenger seat, which could crash it.
- A friend who leaves while sitting in a car is taken out of it first, so the car doesn't go with them.

## 0.9.1

- Fixed the crash when joining a friend in The Ballad of Gay Tony, the moment your character changed to the co-op
  character.
- Two safety checks in the game's drawing code skip a character that's mid-change instead of crashing.

## 0.9.0

- Air hockey (The Lost and Damned, The Ballad of Gay Tony): one against one, a friend on the far paddle with their
  own controls.
- Races (The Ballad of Gay Tony): up to three friends race as themselves in their own cars, starting on the grid,
  each with their own finishing place.
- Golf, air hockey, arm wrestling and hi-lo cards cameras show only for the players taking part.
- Known issue (fixed in 0.9.1): joining a friend in The Ballad of Gay Tony could crash the game the moment your
  character changed to the co-op character.
- Fixed a crash when a race checkpoint was shown to partners (0.8.0).

## 0.8.0

- Activities with everyone as their own character, each with their own score and turns:
  - Bowling: up to four players, each bowling as themselves (no longer the host's character throwing for you).
  - Darts: up to four players, each with their own 301 and a shared scoreboard.
  - Pool: one against one, a friend against the host; others queue and play the winner.
  - Golf in The Ballad of Gay Tony: up to four golfers.
  - Arm wrestling (one against one) and hi-lo cards (up to four) in The Lost and Damned.
- Balls, pins, darts and pucks are simulated once, on the host, and replayed for everyone at 60 updates a second with
  smoothing that follows their motion, so shots end exactly where they did on the host (no desyncs).
- Fixed a crash that could happen when joining a host far away (a partner's character was moved across the map in
  the same moment its player slot was reused).
- The team version of pool and darts from 0.7.1 is replaced by the above.
- Drinking nights out now make partners drunk too (it never triggered before).
- Street vendors, nightclub dancing (TBoGT) and base jumps (TBoGT) work for every player on their own.

## 0.7.1

- Multiplayer pool and darts, in all three games: everyone at the table plays your side against your friend,
  taking turns shot by shot (pool) or dart by dart (darts). Players at the table watch through the same camera.
- Bowling's full ten-frames-each mode now works in The Lost and Damned and The Ballad of Gay Tony too (TBoGT's
  alley takes two bowlers).
- Fixed some game actions that failed to hook up on every launch.
- The debug overlay shows the mod's version.
- New player README and this changelog.

## 0.7.0

- Co-op in The Lost and Damned and The Ballad of Gay Tony: weapons, armour and health that the story gives or takes
  now apply to partners too, and every player gets their own parachute.
- Race checkpoints and the race route show for everyone, and so do the Episodes' activity screens and minigame
  screens (darts, pool, air hockey, golf, drug wars).
- One-step log saving: phone > Multiplayer > Save logs, or Ctrl+Shift+L, puts a zip on your Desktop. The installer
  has a Collect logs button for when the game won't start. The previous launch's log is kept too.
- Fixed a crash at startup caused by one game action.
- Fixed the debug overlay showing in the banner font.
- Closing the phone while editing your character discards the edits.

## 0.6.1

- Installer: optional Radio Restoration, with the original Vladivostok FM songs in GTA IV and club music in the
  Episodes.

## 0.6.0

- Invasions: another group of up to four can invade as FBI agents while the host is on a mission or wanted. Invaders
  revive each other, the invasion fails if they all go down, and Elden Ring style banners announce the result.
  Sessions can reach 8 players.
- Multiplayer bowling: partners take turns for a full 10 frames each on a shared scorecard, with a lane camera.
- Only the front seats choose a car's radio station; the back seats follow.
- Sturdier networking: automatic router port opening, protection against oversized or flooding traffic, clean
  drop-outs, and a clear message when versions don't match.

## Earlier

0.5.0 and before: the base co-op game, including Steam and IP joining, the character creator, fighting and fire
damage between players, shared mission characters, cars, sounds, pickups and cutscenes, weather and radio sync,
shared pedestrians and traffic, and the phone menu.
