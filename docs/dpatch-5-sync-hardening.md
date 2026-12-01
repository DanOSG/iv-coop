# DPatch 5: vehicle authority, personal wanted, combat and cutscene lifecycle hardening

## Status and scope

**Experimental draft; not a claim that multiplayer synchronization is solved.** This is the cumulative source patch behind `0.9.1 + DPatch 5`, based on upstream `ba389b166d245c0cc59af1da6f4a6b520284d223`. It includes the earlier DPatch vehicle/seat/crash work required by DPatch5, not just the delta against a separately published DPatch4 source branch.

The supported native-internals target is **GTA IV Complete Edition 1.2.0.59, Windows x86**. No game executable, disassembly dump, player logs, account identifiers, compiled ASI/PDB, dependencies or release ZIPs are included in this PR.

**The user tested DPatch5 with a friend on two separate PCs.** Their gameplay testing found police pop-in/duplicates, missing client wanted stars, disappearing shooting after repeated reconnects, poor relative movement, missing in-car shooting presentation, unwanted passenger window-breaking, and host pause/menu disconnects. These are **open issues**, not silently counted as fixed here. Mission work is currently deferred; a later report specifically says Roman loaded for the client but the host remained loading.

## Why this patch exists

There were multiple overlapping state writers and incomplete lifecycles: the legacy player-vehicle synchronizer and entity vehicles could both control a car; delayed ownership snapshots could rewind a new driver; ordinary sync-owned NPCs were mistaken for protected mission actors; native passenger queries and missing private groups could crash vehicle entry; ordinary NPC damage had no sufficiently explicit authoritative event path; and a shared wanted maximum was assigned to unrelated players.

The patch attempts to make those ownership and event boundaries explicit. The user's two-PC gameplay testing is real test coverage and revealed the unresolved issues listed above. Those issues still require diagnosis and follow-up verification after fixes; this must not be described as an absence of two-PC testing.

## 1. One production vehicle synchronization path

- Stop compiling legacy `src/sync/vehicle_sync.cpp` into the ASI. `EntitySync` is the production vehicle registry/follower path; the legacy source is left available for review rather than deleted.
- Introduce reliable client vehicle nomination/adoption (`VehicleRegister`, message80). A registration token and origin metadata allow adopting an existing local car instead of blindly spawning another copy.
- Include authoritative velocity, health, engine health, colors and siren in vehicle create/state lifecycle data.
- Retain player-used vehicles and promote associated ordinary NPC occupants in-place. Moving outside the ambient overlap is no longer itself a reason to destroy that player vehicle.
- Carry an ownership epoch in create, owner-change and state messages. Reject wrong-owner/wrong-epoch states, including stale states from an earlier tenure of the same owner. Update the headless bot to follow these epoch rules.
- Prefer the confirmed human driver as vehicle simulator. NPC AI remains host-owned; eligible empty vehicles can migrate for collision/streaming locality. This is **not** a new whole-map host-only simulation.

## 2. Reliable seat arbitration

New engine-independent `SeatLedger` and message81 implement host decisions for Request/Commit/Release/State/Denied:

- One claim per player, unique seat occupancy, request/revision ordering and bounded reservation lifetime.
- A confirmed passenger can request the vacant wheel in the same car without acquiring a second vehicle.
- Repeated requests do not renew a lease indefinitely; stale release/commit/state cannot eject a newer occupant.
- The local entry controller reconciles native entry/exit with the reliable claim and verifies the actual seat. Remote puppets use bounded native entry/exit/seat-change behavior rather than treating every unreliable snapshot as a warp command.
- Ordinary ambient NPCs artificially marked mission-owned for retention are distinguished from genuinely script-owned/story NPCs. Humans and story actors remain protected; the whole car is protected during ambient cleanup if any occupant must be preserved.
- If removing an ordinary occupant fails, release/cancel the reservation and report denial rather than committing a blocked seat.

## 3. Native crash guards and private player groups

- Centralize the empty-passenger check in `GetCharInCarPassengerSeat`. On the supported CE build, the raw native can convert a null occupant through the pool reference path into a bogus handle; a subsequent existence check is not sufficient protection. Validate vehicle, seat range and seat-free status **before** calling it.
- Assign each remote player slot a real private engine ped group. Vehicle-entry code expects a valid group; remote-style player construction did not supply one.
- Do not attach partners to the protagonist's mission group. Reconcile stale/reused group handles and restore slot/group association across reuse with the helper in `game/player_group.h`.
- Unseat a parked remote slot before moving it underground, so parking does not teleport a shared car and its passenger.

## 4. Authoritative ordinary-NPC damage

- Add reliable message82 with source serials and observed health revisions for ordinary NPC hits/death, including a vehicle source for run-over attribution.
- Validate and deduplicate events on the host. Capture local damage before follower posing can overwrite the evidence; propagate authoritative death independently of unreliable motion snapshots.
- Separate ordinary ambient logical HP from a native health buffer. A mirrored native impact and the driver's reliable event should not both subtract the same logical hit.
- Preserve script/native health semantics for story NPCs rather than treating all mission actors as buffered ambient NPCs.
- Legacy Damage20 is vehicle-only in the patched flow. This is **not a proof that every possible legacy/native HP path is exactly-once**.

## 5. Corpses and occupied dead seats

- Preserve vehicle/seat metadata when a ped dies, including when a guarded native passenger getter hides a dead occupant.
- Resolve a tracked occupant only when the ped is still actually linked to that car; stale metadata alone does not occupy a seat.
- Use verified `REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION` for an ordinary seated corpse, then check both its actual car link and the remaining occupant before accepting the player's seat.
- Update metadata only after success, use a side position rather than the car center, and never assign a dead NPC a wander task.
- Do not apply world-space corpse-follow impulses to seated peds. Settled bodies no longer receive a vertical positional spring that makes them rise; moving-body following uses source vertical velocity without adding the old upward correction.
- Bone-level ragdoll replication and initial-snapshot rebinding of a corpse directly into its former seat remain incomplete.

## 6. Shared ambient population and police registration

- Enumerate allocated CPeds through a fail-closed CE-specific read-only pool helper. Grouped police are not reliably discoverable through the previous random-character search alone.
- Preserve story/police classification in create data. Host-owned NPC AI and COP ped type are maintained in copies.
- Bound ordinary shared population to32 cars/64 peds with police reserve up to48/96; throttle scan/registration/deletion work. Register cars before occupants when possible and retry occupants that did not fit the scan budget.
- Remove only ordinary unshared client duplicates; protect players, mission actors, entering cars and protected occupants before deleting any part of a car.
- Keep an already tracked host population for a30-second grace after the last partner leaves. This is a limited retention change, **not a complete reconnect fix**.
- Important remaining architectural mismatch: registration/cleanup use the70m overlap while client density suppression uses a larger130–155m proximity band. Distant-zone emptiness, police pop-in and remaining duplicates are not resolved by this PR.

## 7. Personal wanted ledger, not a shared star maximum

- Add per-player wanted level/revision state and reliable message83 kinds: authoritative snapshot, owner report and addressed pending crime.
- Attribute a crime to a player ID. Do not copy the group's highest wanted level onto an innocent passenger/nearby player simply because they share a car or area.
- Require owner reports to acknowledge the current revision; repeated crimes at the same star count still advance revision. Forgetting a departed player advances state so stale reports cannot restore the old occupant's wanted.
- Ordinary snapshots do not overwrite the receiver's own native wanted. A pending addressed crime is retried until acknowledged and applied once per revision.
- Assign extra-player police interest from that player's ledger entry, not the group maximum; observe relevant extra-slot native changes. Keep mission ignore-police/max-wanted settings and suppress competing client dispatch in the shared area.
- **The ledger's isolation is tested; complete native crime attribution, dispatch and HUD correctness are not.** The reported missing client HUD stars and possible native inherited/extra-slot wanted behavior need follow-up. Police blips alone do not prove a personal wanted level.

## 8. Engine state without treating engine health as ignition

- Add `game/vehicle_engine` and wire fields for known ignition state (unavailable/off/running-or-starting) and finite normalized revs.
- Read supported CE engine state through guarded, read-only access and the native rev getter; check the supported executable/instruction fingerprint before using the private layout.
- Apply ignition only when both current/desired states are known and different. Never repeatedly force the actual local human driver's ignition from follower snapshots.
- Preserve known ignition during an owned driver-body handoff if native warping changed it.
- No raw RPM/gearbox writes are introduced. Revs are transmitted but not forcibly injected; exact engine sound, throttle and RPM parity are not claimed.

## 9. Native shot observation and bounded replica firing

- Add a CE-only MinHook observer for `CWeapon::Fire` with a20-byte instruction fingerprint. Preserve original arguments and behavior for the actual source actor.
- Capture the supplied world endpoint or muzzle-frame direction before internal scatter. Merge observed native shot counts with ammo consumption using **max**, not addition; rebinding an actor must not interpret the previous actor's ammo as new shots.
- Treat the observed endpoint as pre-scatter aim, **not an authoritative collision impact**. Glass, scatter, interpolation and world differences still change actual hits.
- For registered seated replicas, put explicit `FirePedWeapon` calls and native animation callbacks through one shared source-shot budget. Cap backlog at5, expire it after1500ms, and do not refresh it merely from aim updates.
- Consume attempts without refunding a false native result, because some native paths can perform an effect and still return false.
- Make cumulative shot counters monotonic with uint16 wrap handling. An old interpolated snapshot must not rewind the baseline and replay a shot on the next new snapshot.
- New native drive-by pose is deliberately limited to an expected **and actual passenger**, never a replica driver or adopted NPC. The complex task has a vehicle-bound fallback that is not proven to be pose-only; it must not become a second driver controller alongside CarFollower.
- Replica drivers retain explicit budgeted shots, but full driver gun animation remains missing. NPC aiming/held-driveby still uses older heuristics. Slot idle pads also mean autonomous native task triggering cannot be assumed; explicit firing is retained.
- Clear budgets/bindings at appropriate weapon/death/despawn transitions without clearing a corpse's death/ragdoll task. Repeated-reconnect shooting failure is still a reported open issue.

## 10. Sequenced and bounded cutscene lifecycle

- Append a nonzero sequence to named cutscene start/end. Ignore stale/reordered starts and require the matching end; do not let an old end stop a new scene.
- Use an engine-independent PlaybackWatch rather than interpreting stale HAS_LOADED/clock/skipped state as proof that the new scene started or finished.
- Bound loading/no-clock progress and overall playback; account for pause and clock wrap. Require observed playback before normal completion.
- Separate client Becoming/Playing/Stopping/Restoring states with bounded transitions/retries. Release only this module's camera/fade/control ownership; suspend owned scene-camera resources before taking cutscene ownership.
- A watchdog cleans up client replay; it does not forcibly STOP/CLEAR the host's mission as a substitute for solving mission scripting.
- These are lifecycle safeguards, **not a verified Roman mission fix**. Later host-side infinite loading is explicitly still open, and mission implementation is deferred.

## 11. Model-swap quiet windows and controlled-double seat return

- Enforce400ms quiet both after a known reposition and after a previous player-model swap. `change_player_model` observes position immediately, so same-tick abort-return followed by deferred restore cannot bypass the next-tick observer.
- Observe car-attachment changes even below the movement-distance threshold; add explicit reposition notification for known detach/warp/return actions. Cancelling a pending marker must not erase the actual post-swap quiet interval.
- Spawn an on-foot stand-in beside a car, not inside its shared body. Use the same `capture_ped` identity in both entity player callbacks, seat protection and target mapping.
- Transfer only the local actual hero <-> owned stand-in through an existing confirmed exact car/seat claim. Validate live bodies, a foot destination, actual occupant, successful detach and an empty seat; verify the destination after warp. Do not change the ledger or evict another occupant.
- On successful return keep the native seat: do not apply the stand-in's root coordinates to a seated hero. On failure use a side foot fallback only after verifying that the actual hero detached from any current car; otherwise preserve its present position instead of teleporting the entire car.
- Normal model restoration first detaches the cinematic actor from its story/shared car. Deferred gameplay skin restoration waits for the resumed driver to exit naturally, without a late old-position teleport.
- Do not apply foot movement/freeze tasks to a seated stand-in. Include the controlled stand-in when safely freeing players from a vehicle that is being deleted.
- Capture death/native targeting from the controlled body rather than borrowing the cinematic protagonist's player-index status. Keep logical session downed state, which may predate the replay.
- A plain-NPC stand-in is still **not a full driving/shooting controller during another player's movie**.

## 12. Vehicle follower control release and time-scaled damping

- Track a steering lease. Release this follower's native steering override once on handoff/snap/mode change/destruction, then reset measurements/gain/steer. Do not write zero steering every subsequent frame of real local driving.
- Use one local-driver predicate covering both the actual hero and controlled stand-in. Delayed make_live/make_follower and collect_hits must not overwrite that seated driver's native pose, HP/engine HP, freeze or collision with an old snapshot while commit/ownership is in flight.
- Replace fixed per-render-frame damping with `1 - (1 - alpha60)^(dt*60)` for orientation/gain/steer. Use normalized shortest-arc SLERP for orientation and actual clock dt for yaw derivatives.
- Do not add a second impulse for duplicate same-millisecond timestamps; remove the artificial4ms minimum at very high FPS; reset old feedback after a long gap; reject invalid quaternion/position/velocity before native force/rotation writes.
- Retain bounded force dt and large-error snaps for stability. This is not a deterministic physics rewrite: low-FPS/hitch behavior, collisions, adaptive force response and snap lateral/vertical fidelity remain limitations.

## 13. Build, settings and compatibility changes

- **Breaking protocol6 ->9** relative to upstream main. Everyone in a session needs the matching build. Extend informational ModVersion to32 bytes and validate extended codecs strictly, including trailing-byte rejection.
- Add configurable `IVCOOP_VERSION_SUFFIX`, default ` + DPatch 5`, and the new sources/test targets to CMake. No game deployment is needed for review builds; set `IVCOOP_DEPLOY=OFF`.
- Default ambient sync on. The existing DPatch migration marker remains `AppliedVersion=2`: a first DPatch migration enables ambient/world sync without replacing the whole INI; subsequent user choices remain respected. This automatic opt-in is a user-visible policy choice for upstream review, not a claim of production readiness.
- Include focused policy/codec tests and a standard-library PE/PDB/ZIP verifier. The CTest ENet label still has its older `v8` name; that label is not a statement that the wire protocol is8.

## Validation and review commands

### User gameplay testing on two PCs

The user and a friend played the patch on two separate PCs and reported the concrete gameplay failures documented in this PR. This is actual multiplayer gameplay testing, not just a build or unit test. It does not establish that every implemented change works; it establishes that the listed failures remain observable in play. In the Roman scenario, the client loaded while the host remained stuck loading.

### Assistant-run build and policy checks

The assistant did not independently run two GTA instances or perform a separate two-PC gameplay session. Its checks are separate from, and do not replace or negate, the user's gameplay testing.

Completed during development:

- Win32 RelWithDebInfo ASI builds with VS2022. During PR preparation the ASI, headless bot and all six CMake test executables compiled successfully; no extra network/game test run was started.
- Focused policy/codec checks for private groups/passenger guarding, seat arbitration and epochs, NPC hit serials, wanted revision isolation, shot-counter/budget expiry, virtual-clock cutscene lifecycle, model quiet, and vehicle damping policies.
- The current vehicle policy regression checked15/30/60/144/240FPS damping, q/-q, invalid rotations, timestamp/hitch handling and one-time lease release. This is pure math/policy coverage, not an actual vehicle simulator.
- Local release PE32 x86, version branding, ASI/PDB GUID+age pairing, UTF-8 manifest, ZIP CRC/entries/exact bytes were checked. Compiled artifacts are intentionally not committed here.

**Not claimed:** a full passing ENet integration suite on protocol9, an additional independent two-PC session performed by the assistant, a Roman mission pass, elimination of all police duplicates, full native personal-wanted correctness, all drive-by animations, or a full host-only city. The user's two-PC gameplay testing is explicitly acknowledged above; the draft status reflects its unresolved findings, not a lack of user testing.

Suggested review build (does not install into GTA):

```powershell
cmake -S . -B build-pr -G "Visual Studio 17 2022" -A Win32 -DIVCOOP_DEPLOY=OFF -DBUILD_TESTING=ON
cmake --build build-pr --config RelWithDebInfo --target iv-coop iv-coop-bot passenger-native-test player-group-test npc-damage-test cutscene-policy-test vehicle-seats-test net-session-test --parallel 4
# Short policy checks; the network integration test is intentionally a separate choice.
ctest --test-dir build-pr -C RelWithDebInfo -E enet-session --output-on-failure
# Optional release-layout verification (protocol argument labels the report; build uses protocol.h):
python tools/verify_dpatch2.py <staging-root> <optional-zip> --version "0.9.1 + DPatch 5" --protocol 9
```

## Explicit follow-up work / merge cautions

1. Host Esc/menu currently pauses gameplay and can disconnect the client. Keep menu access but decouple session servicing/world progress from pause; restore single-player behavior after leaving. Not implemented here.
2. Initial-ready/reconnect barriers, client-origin retained-car rebinding, clean session/actor/weapon resets, late scene snapshots and initial corpse-seat binding. A30-second grace does not complete these.
3. Police native dispatch/wanted HUD and innocent-passenger attribution, early spawn and removal of local duplicates. Match registration/cleanup/thinning geometry before treating the area as a single population.
4. Driver shooting presentation, passenger window-breaking on entry, and actual NPC weapon direction/counters rather than heuristics. Avoid enabling a second car controller to obtain an animation.
5. Measure actual tick/send/receive/apply rates, snapshot age, loss/jitter and ownership/snap frequency before changing network rates. The user's perceived5TPS is not measured telemetry.
6. Investigate host streaming/collision support around multiple distant players before promising host-only whole-world simulation. Candidate architecture: one authoritative registry/population with zones around every player; if required, delegate only explicitly owned distant physics, not a second independently generated city. A provisional30Hz occupied-vehicle/player target is a future tuning proposal, not part of this patch.
7. Pause mission work until the underlying mutual synchronization is stable. Preserve both older client-loading and newer host-loading Roman reports without conflating them.

Review as an experimental roll-up; do not merge on the strength of a successful compile alone.
