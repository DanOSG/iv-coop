#pragma once
#include <cstdint>
#include "game/natives.h"
#include "sync/vehicle_control_state.h"
namespace ivc::vehicle_engine {
struct Snapshot {
  std::uint8_t state = 0; // 0 unavailable; 1 off; 2 running/starting
  float rpm = 0;         // native normalized revs, not an engine-health proxy
  sync::VehicleControls controls;
};
// CE-only, fail-closed reads; input access additionally checks native field signatures.
Snapshot read(natives::Vehicle car);
// Follower only. Never interferes with the actual local human driver's ignition.
void apply(natives::Vehicle car, std::uint8_t state);
// Follower only: verified CE transient pedals/wheel angle/gear/revs, preserving
// unrelated flag bits. Caller must also exclude its capture stand-in driver.
// source_age_ms is local packet age, not a timestamp from a different clock.
void apply_controls(natives::Vehicle car,const Snapshot& snapshot,natives::Ped controlled_body=0,std::uint32_t source_age_ms=0);
// Revoke cached post-native control lease on delete/ownership change.
void release_controls(natives::Vehicle car);
} // namespace ivc::vehicle_engine
