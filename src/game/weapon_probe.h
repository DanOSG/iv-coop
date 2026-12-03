#pragma once
#include <cstdint>
#include "game/natives.h"
namespace ivc::weapon_probe {
struct Snapshot {
  std::uint32_t shots = 0, last_shot_ms = 0;
  natives::Vector3 origin{}, target{};
  bool ray = false, available = false;
};
// CE-only observer of the local actor's successful CWeapon::Fire: own shots,
// health and ammo are untouched. Replica-only filtering is opt-in below.
// watch(0) clears the local actor binding during despawn.
Snapshot watch(natives::Ped ped);
bool recent_source_shot(std::uint32_t max_age_ms=300);
// Replica-only drive-by: native task owns the pose, but may emit bullets ONLY
// against this bounded source-shot budget. False: do not start an autonomous task.
bool queue_replica(natives::Ped ped, const natives::Vector3& target, std::uint16_t shots);
void discard_replica_shots(natives::Ped ped);
void clear_replica(natives::Ped ped);
} // namespace ivc::weapon_probe
