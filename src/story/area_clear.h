#pragma once
// Area clears (M6): a story script's CLEAR_AREA / CLEAR_AREA_OF_CARS / CLEAR_AREA_OF_COPS / CLEAR_AREA_OF_OBJECTS on
// the host also clears that area on every partner's machine, so the road the mission emptied is empty for them too.
//
// The partner can't just run the native: it would also wipe the networked copies of mission entities, the players'
// puppets and the cars they sit in. So the partner clears only what it owns: its own non-networked, non-mission
// peds and cars (found with the random-in-area natives, a few per frame), never a player, puppet, networked copy or
// a car with a player aboard. Objects have no safe enumeration, so CLEAR_AREA_OF_OBJECTS runs the real native, and
// only when no networked object lies in (or near) the area; otherwise it is skipped and logged.
// Cops are recognised by model (the police ped and car models), best effort.
//
// Message type 87: [87][sender][kind u8][x f][y f][z f][radius f]; host -> all, not kept for late joiners (a clear
// is an event, not state). An older peer ignores the unknown type.

#include <cstdint>
#include <span>
#include <vector>

#include "net/session.h"
#include "sync/entity_sync.h"

namespace ivc::story::area_clear {

constexpr std::uint8_t kMsg = 87;

inline bool is_msg(std::span<const std::uint8_t> d) { return !d.empty() && d[0] == kMsg; }

// Capture hooks; call before native_hooks::install().
void register_hooks();
// Game thread, every frame. Host: send captured clears. Partner: run the received ones.
void tick(bool in_session, bool hosting, sync::EntitySync& ents, const std::vector<sync::PlayerPos>& players,
          net::Session& net);
void on_message(const net::GameMessage& m);
void clear();

} // namespace ivc::story::area_clear
