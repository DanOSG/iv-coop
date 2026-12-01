#pragma once
#include <cstdint>
#include "game/natives.h"
namespace ivc::vehicle_engine {
struct Snapshot {
  std::uint8_t state = 0; // 0 unavailable; 1 off; 2 running/starting
  float rpm = 0;         // native normalized revs, not an engine-health proxy
};
// CE-only, fail-closed read. No raw writes to engine/gearbox memory.
Snapshot read(natives::Vehicle car);
// Follower only. Never interferes with the actual local human driver's ignition.
void apply(natives::Vehicle car, std::uint8_t state);
} // namespace ivc::vehicle_engine
