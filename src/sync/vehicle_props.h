#pragma once
// Vehicle state sync for networked vehicles: what a vehicle looks like and what has happened to it,
// so every player's copy matches.
//
//   - Appearance: colours, extra colours, livery, extras, dirt. The host reads the real values off its
//     vehicle once it exists (scripts and the game pick them at random) and sends them again if they
//     change; late joiners get them with the rest of the host's state.
//   - Script calls: the host's story scripts opening/shutting/breaking doors, locking, smashing windows,
//     bursting/fixing tyres, FIX_CAR, siren, lights, hazard/indicators, taxi lights, livery, colours,
//     visibility, extras are captured and mirrored on every other copy.
//   - Damage: siren, taxi light, burst tyres, smashed windows and damaged doors are read off the
//     sim owner's copy. Reliable follower break deltas are merged by that owner,
//     even when HP stayed unchanged. Binary side glass only, not crack geometry.
//
// Type55: kind0 host appearance, kind2 host op; kind1 owner state and kind3
// local break report include epoch/declared owner/serial/repair generation.
// Host late-join replay preserves the original state owner/epoch/serial/time.

#include <cstdint>
#include <span>

#include "net/session.h"
#include "sync/entity_sync.h"

namespace ivc::vehicle_props {

constexpr std::uint8_t kMsg = 55;

inline bool is_msg(std::span<const std::uint8_t> d) { return !d.empty() && d[0] == kMsg; }

// Capture hooks; call before native_hooks::install().
void register_hooks();
// Game-thread cue from native property callbacks or observed HP/engine damage.
// Coalesced by exact native handle; no full native inspection in the callback.
void notify_changed(natives::Vehicle vehicle,bool appearance=false);
// Game thread, every frame.
void tick(bool in_session, bool hosting, sync::EntitySync& ents, net::Session& net);
// Measure follower break outcomes before entity reconciliation/native replay.
void collect_damage(bool active,sync::EntitySync& ents,net::Session& net);
void on_message(const net::GameMessage& m,sync::EntitySync& ents,net::Session& net);
// Host: someone joined; resend everything we know.
void host_on_player_joined(net::Session& net);
void clear();

} // namespace ivc::vehicle_props
