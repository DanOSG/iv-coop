#pragma once
// DPatch 2 shared population: host-authoritative NPCs, moving and parked cars,
// including NPC passengers, in the overlap of 70m zones around host and partner.
// Clients suppress independent generation while close and safely remove ordinary
// duplicates in the overlap. Mission/player/entering cars are protected.
// A player-used car and its NPC occupants are promoted in-place to the persistent
// entity registry, never despawned merely because the shared population zone moves.
// Bounded to 32 cars / 64 NPCs; not whole-map or deterministic physics replication.
// Gated by the host's Ambient sync setting (enabled on first DPatch 2 migration).

#include <cstdint>
#include <vector>

#include "net/session.h"
#include "sync/entity_sync.h"

namespace ivc::sync::ambient {

// Game thread, every frame (after the session's player positions are known).
void tick(std::uint32_t now_ms, bool in_session, bool hosting, bool enabled, std::uint8_t my_id,
          const std::vector<PlayerPos>& players, EntitySync& ents, net::Session& net);

// How many ambient entities the host currently shares (for logs / overlay).
std::size_t shared_count();

} // namespace ivc::sync::ambient
