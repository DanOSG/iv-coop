# Notes for AI agents

This repo is a 4-player story co-op mod for GTA IV: The Complete Edition (an ASI plugin), largely written with AI
help. These are the working rules. Read [README.md](README.md) (build and Testing) and
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) before changing anything.

## Hard rules

- **No DRM bypass.** `GTAIV.exe` starts with a Rockstar launcher stub. Don't patch, unpack or work around it.
- **Never read, dump or disassemble the protected region `0x401000`–`0x4FB000`** of `GTAIV.exe` (it's encrypted
  on disk). Calling an engine function there is fine; reading its bytes is not. `native_hooks` refuses to hook
  handlers in that region on purpose: don't remove that check.
- Engine addresses are static VAs for **GTAIV.exe 1.2.0.59** (image base `0x400000`). Every one in the code has a
  comment saying what it is and how it was found. Keep it that way.
- Third-party downloads (the installer's FusionFix/TJGM pack, Radio Restoration) come from their **official
  mirrors only**. Never rehost them.
- Don't change the network protocol version, or switch a setting on by default for existing players, without a
  clear reason in the PR. Players on different builds must still be able to tell what went wrong.

## Making a change

1. Build: `cmake --preset x86`, then `cmake --build --preset debug`. This deploys to the game's `plugins/` folder
   (a running game keeps the old copy until it's restarted).
2. Test: `python tools/self_test.py` (see the README's Testing section). Every check must PASS, and
   `plugins/iv-coop.log` must have no `EXCEPTION 0x` lines. For a change in one episode, run that episode first
   (`python tools/self_test.py 2`), then all three before you finish.
3. Say what the self-test can't cover. It has one game and a bot: anything needing two real players (missions
   together, the Steam relay, combat, activities) needs a human test. Write that in the PR rather than claiming it
   works.
4. Update [CHANGELOG.md](CHANGELOG.md) under the next version, in plain words for players. Engine detail belongs in
   comments and `docs/ARCHITECTURE.md`.

## Releasing

Releases are built by GitHub Actions (`.github/workflows/release.yml`), never uploaded from a PC: bump the version in
`CMakeLists.txt`, update the changelog, push, then push a tag `vX.Y.Z` matching it. The workflow builds the installer,
a plain-files zip and `SHA256SUMS.txt` from that tag, records build provenance, and leaves a draft release for the
maintainer to write notes on and publish. Don't upload binaries by hand.

## Debugging a crash

- The mod logs `EXCEPTION 0x...` with registers and a stack of static VAs to `plugins/iv-coop.log`. Players attach
  that log (phone > Multiplayer > Save logs) to their issues.
- Look up the VAs in `GTAIV.exe` with a disassembler (outside the protected region). The game has RTTI: the word
  before a vtable points to its CompleteObjectLocator, which names the class.
- Prefer finding the cause over guarding the symptom. When you do add a guard, make it log when it fires, and
  write down why it's there.

## Style

- Match the surrounding code: C++20, the existing naming, short comments that explain why.
- Native hashes come from the existing tables in `src/game/natives.h` and the modules. IV's hashes aren't the
  joaat of the name, so don't compute them.
- Commits: one topic each, with a message that says what changed and why.
