#pragma once
// A player slot's ped group (see player_slots.cpp, issue #2). From PR #7 by dyeness; engine-independent, so it can be
// tested without the game.
#include <cstdint>

namespace ivc::player_slots {

inline constexpr std::uint32_t kNoPedGroup = 0xFFFFFFFFu;

// The engine's vehicle-entry query assumes every player ped has a group. Each slot
// owns at most one group; keep it through parking and reattach after a model swap.
// Never use the local player's story group, or steal another ped's group/leadership.
// Api supplies the script-native operations; all calls run on the game thread.
template <class Api>
bool ensure_ped_group(std::int32_t ped, std::uint32_t& owned_group, Api& api) {
  const auto valid = [&api](std::uint32_t group) {
    return group != kNoPedGroup && api.exists(group);
  };
  const std::uint32_t current = api.group_of(ped);
  if (valid(current)) return true; // respect an existing engine/script assignment

  if (valid(owned_group)) {
    const std::int32_t leader = api.leader_of(owned_group);
    if (leader && leader != ped && api.ped_exists(leader))
      owned_group = kNoPedGroup; // no longer ours to reassign
  } else {
    owned_group = kNoPedGroup;
  }
  if (owned_group == kNoPedGroup) owned_group = api.create();
  if (!valid(owned_group)) {
    owned_group = kNoPedGroup;
    return false; // no group capacity: don't expose an incompletely set up player
  }
  api.set_leader(owned_group, ped);
  return api.group_of(ped) == owned_group && api.leader_of(owned_group) == ped;
}

} // namespace ivc::player_slots
