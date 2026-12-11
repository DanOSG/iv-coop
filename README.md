# GTA IV Co-op

A co-op mod for **Grand Theft Auto IV: The Complete Edition**. Up to **4 players** play the story together across
**GTA IV**, **The Lost and Damned** and **The Ballad of Gay Tony**.

One player hosts and plays their own save and story. Everyone else joins that world as their own character and plays
the missions alongside the host. Your own saves are never loaded or changed when you join someone else's game.

**[Website](https://danosg.github.io/iv-coop/) · [Download the latest release](https://github.com/DanOSG/iv-coop/releases/latest) · [Report a bug](https://github.com/DanOSG/iv-coop/issues)**

> **Testers wanted.** The mod has only been tested on one PC against a test bot, so it needs people playing it with
> real friends. Expect rough edges, and please report what you find (see "Reporting bugs").

## About this project

I've wanted a co-op campaign for GTA IV since I was 11 years old. This is a side project I made for fun with spare AI
tokens: Anthropic's Claude wrote the code and I steered it. I'm not a reverse engineer and don't claim to be, just a
fan of the game. I am a good programmer, though, and the project is built on solid fundamentals: a clean structure,
every change reviewed, and automated tests that host, join and switch stories on the real game. Help, bug reports and
pull requests are welcome.

## What you need

- GTA IV: The Complete Edition on Steam, version **1.2.0.59**, on Windows.
- **Every player owns their own copy** of the game, and plays on their own PC.
- The Complete Edition includes both episodes, so nothing else is needed for The Lost and Damned or The Ballad of
  Gay Tony.

## Install

1. Download `iv-coop-setup-<version>.exe` from the [releases page](https://github.com/DanOSG/iv-coop/releases) and run it.
   Releases are built by GitHub from the tagged source; you can check a download came from this repo with
   `gh attestation verify <file> --repo DanOSG/iv-coop`, or compare it with `SHA256SUMS.txt`.
2. The installer finds your game automatically and checks it is the supported version.
3. If you don't have **TJGM's FusionFix pack** yet, the installer downloads it from its official mirror and installs
   it (anything it replaces is backed up first). The mod needs it to run.
4. **Tick Radio Restoration (strongly recommended).** It brings back the original Vladivostok FM songs in GTA IV and
   the club music in the Episodes.
5. Click install, then start the game normally from Steam.

Everyone in the group should install the same version.

### Antivirus warnings

Windows Defender and some other antivirus engines may flag or delete the installer (for example as
`Trojan:Win32/Wacatac.B!ml` or `Yomal!rfn`). This is a false positive: every detection is a machine-learning guess, not
a known piece of malware. The installer is new, not yet code-signed, carries the mod's DLL inside it, and downloads the
FusionFix pack, and that combination looks suspicious to those engines. The installer's full source is in
[`tools/installer`](tools/installer).

I'm working on getting releases code-signed as soon as I can, which should stop this. Until then:

- Only download from this repo's [Releases page](https://github.com/DanOSG/iv-coop/releases). Never run a "fix" or
  download link someone posts in an issue or comment.
- Check the file: compare its SHA-256 with `SHA256SUMS.txt` on the release, or run
  `gh attestation verify <file> --repo DanOSG/iv-coop`.
- Or skip the installer: from 0.11.1 on, each release also has the plain mod files as a zip (copy
  `plugins/iv-coop.asi` into your game's `GTAIV/plugins` folder, with the FusionFix pack installed).
- If Defender already removed it, you can restore it from Windows Security > Protection history once you've checked
  the hash.

**About the mod pack:** I chose TJGM's pack because it gives the game a good, stable base to build on. It's the only
setup the mod is tested with: other mods haven't been tested and may not work alongside it. I'm not affiliated with
TJGM or the makers of FusionFix. I just consider their work a baseline for the game, and the installer fetches it
from their official downloads to save you downloading it separately.

## Host or join a game

Use your in-game phone and open **Multiplayer**.

- **Host:** choose **Host**. You get a **6-digit password**. Share it with your friends.
- **Or invite through Steam:** once you're hosting, open the Steam overlay (Shift+Tab), right-click a friend and
  choose **Invite to game**. When they accept, their game joins yours (if GTA IV isn't running yet, Steam starts it).
- **Join:** choose **Join** and enter the host's password. The connection goes through Steam, so nobody has to open
  router ports.
- **Leave** when you are done, or **Go to host** if you got separated.

If the phone menu isn't available, you can connect directly by IP address instead: the host presses **F10**, and a
joiner presses **F11** (it joins the address written in `plugins/iv-coop.ini` under `[Net] JoinAddress`). Pressing
the same key again leaves the session. The host's router port is opened automatically when the router allows it.

The host's story is what everyone plays. In The Lost and Damned or The Ballad of Gay Tony, everyone must be in the
same episode as the host. If you are in a different one, the mod tells you which to start.

### Your character and the host settings

- **Character:** choose a look (the multiplayer man or woman, or one of a dozen city characters) and any clothes,
  hat or glasses, with a live preview. Everyone sees your look, and you keep your weapons when it changes.
- **Co-op Settings** (decided by the host): Team fire (Off / On / No aim), Revive, Shared pay, Radio sync, Weather
  sync, Partner blips, Scenes (host camera or your own), Ambient sync (shared pedestrians and traffic: Off by
  default, then Low, Mid, High or Max for how much is shared) and Invasions.

### Activities

Bowling, darts, pool, air hockey and golf; in The Lost and Damned arm wrestling, hi-lo cards and the bike races; in
The Ballad of Gay Tony the fight club and the skydive/boat/car races: all are played with everyone as their own
character, with their own score, turns or place. Stand near the host when they start the activity. Bowling, darts,
golf, cards and races take up to four players; pool, air hockey and arm wrestling are one against one, and whoever
is waiting plays the winner; in the fight club everyone takes a turn in the ring. In a race each player has their own
vehicle. Gang wars (The Lost and Damned) and drug wars (The Ballad of Gay Tony) are fought together, and everyone's
part counts.

### What to expect

Partners are real characters: they take damage, ragdoll and catch fire. On missions a deadly hit leaves you down, and
a friend can revive you. Mission characters, cars, sounds, cutscenes, the radio and the weather are the same for
everyone. Each partner keeps their own money for each host. Press **J** to scream.

## Invasions (optional)

When the host is on a mission or has three or more wanted stars, and Invasions is switched on in the settings,
another group of up to four players can invade as FBI agents and hunt the host's character. Invaders can't respawn
and can only revive each other; if they all go down, the invasion fails. Start one from phone > Multiplayer >
**Invade**.

## Reporting bugs

Please attach the logs. They only contain the mod's own information.

- In the game: phone > Multiplayer > **Save logs**, or press **Ctrl+Shift+L**. A zip appears on your **Desktop**.
- If the game won't start: open the installer and click **Collect logs**.

[Open an issue](https://github.com/DanOSG/iv-coop/issues) and attach the zip, with a short description of what you
were doing (which mission, what went wrong).

## Uninstall

Run the installer again and click **Uninstall**. It removes the mod. The FusionFix files it installed are left in
place, and the backups it made stay in your game folder in case you want to restore anything.

## Known limitations

- Early access: invasions, the multiplayer activities, the character creator, shared pedestrians and traffic, and the Episodes support
  have had little play-testing.
- The Episodes' own minigames and some HUD meters aren't fully shared yet.
- The radio can hiccup briefly when a song changes.

## Licence

iv-coop is released under the [MIT licence](LICENSE): you're free to use, change and share it, as long as the
licence and copyright notice come along. The Cinzel font in `src/render/assets` is under the SIL Open Font Licence
([OFL.txt](src/render/assets/OFL.txt)), and the libraries fetched at build time (MinHook, Dear ImGui, ENet) keep
their own licences.

## Disclaimer

This is an unofficial fan project. It is **not affiliated with, endorsed by or sponsored by Rockstar Games or
Take-Two Interactive**, nor with TJGM or the makers of FusionFix. Grand Theft Auto and related names belong to their
owners. You need your own legal copy of
the game. Use the mod at your own risk.

## For developers

See [docs/FEATURES.md](docs/FEATURES.md) and [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

Needs Visual Studio 2022 with the "Desktop development with C++" workload, and GTA IV CE with
[FusionFix](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix) installed (it provides the ASI loader).

```
cmake --preset x86
cmake --build --preset debug
```

The post-build step copies `iv-coop.asi` into `<game>/plugins/` (a running copy is renamed to `*.old` first). Use
`-DIVCOOP_GAME_DIR=...` if the game is elsewhere, or `-DIVCOOP_DEPLOY=OFF` to skip the copy. On first run the plugin
writes `plugins/iv-coop.ini` with all settings; check `plugins/iv-coop.log`. F8 toggles the debug overlay.

Only one game runs per PC, so `build\Debug\iv-coop-bot.exe --name Alice --radius 3 --retry` stands in for another
player after you host with F10. For local tests set `[Net] BindAddress=127.0.0.1`.

### Testing

Only one copy of the game runs per PC, so a second player is simulated by the test bot (`iv-coop-bot.exe`, built
with the Debug preset). The scripts below drive the real game unattended. They need:

- the Debug build deployed (`cmake --build --preset debug`) and the game folder at the Steam default
  (`C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV`; the scripts' `GAME` constant
  otherwise);
- the game started once through Steam with the mod installed, since the scripts reuse the launch command line from
  `plugins/iv-coop.log`;
- nobody touching the game window while they run. It's sent behind other windows and kept running unfocused;
  clicking into it or closing it spoils the run.

**Self-test** (about 4–5 minutes for all three games):

```
python tools/self_test.py           # GTA IV, The Lost and Damned and The Ballad of Gay Tony
python tools/self_test.py 2         # one episode: 0 GTA IV, 1 TLAD, 2 TBoGT
```

For each episode it switches the game to that episode (skipping intros), then:

- hosts a bot, which joins and sits at an activity;
- joins a bot host in the same episode, then the client model swap, player mirror, race checkpoint and activity
  seat checks run;
- joins a bot host in another episode, and is turned away;
- opens the phone's Multiplayer menu.

Results print as they come and end up in `plugins/iv-coop/selftest_result.txt` (the driver's log is
`selftest_driver.log` next to it). A release needs every check to PASS (39 for all three games). A crash shows up as
`EXCEPTION 0x...` in `plugins/iv-coop.log`, with a stack of static VAs to look up in `GTAIV.exe`.

**Mission runner** (long: up to 15 minutes per mission):

```
python tools/mission_saves.py list         # the mission saves on the playlist (docs/coverage.md)
python tools/mission_saves.py install 1    # installs a batch of up to 10 into free save slots
python tools/mission_runner.py [script ...]
```

It loads each installed mission save, hosts a session the bot joins, and plays the mission with auto-play while
recording everything sent. Results are in `plugins/iv-coop/runner_result.txt`, reports in `audit/<script>.md`, and
recordings in `runner-<script>.ivcrec`. The saves come from GTASnP user uploads.

**Crash triage:** `python -I tools/minidump.py <file.dmp>` reads a crash dump without a debugger;
`python -I tools/find_pattern.py <exe> "<bytes>"` finds engine code by byte pattern.

What the self-test can't cover (it has one game and a bot) needs two real PCs: playing a mission together, the Steam
relay, shooting at each other's cars, activities with real players. Say which of these a change touches when you
submit it.

AI agents working on this repo: see [AGENTS.md](AGENTS.md).
