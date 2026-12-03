#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace ivc::sync {
// Playback of the AUTHORITATIVE sampled trajectory, not another NPC AI/force
// simulation that stalls until a 10m snap. Network packets may be sparse;
// advance this at render/script cadence after SnapshotBuffer interpolation.
struct TrafficPlayback {
  std::array<float,3> position{};
  std::uint32_t time=0,rebases=0;
  float previous_speed=0;
  bool initialized=false;
  std::optional<std::array<float,3>> advance(std::array<float,3> target,float speed,std::uint32_t now) {
    if (!std::isfinite(speed) || speed<0) return {};
    for (auto v:target) if (!std::isfinite(v)) return {};
    const auto elapsed=now-time;
    const auto dx=target[0]-position[0],dy=target[1]-position[1],dz=target[2]-position[2];
    const auto distance=std::hypot(dx,dy,dz);
    // Initial placement / true source discontinuity / prolonged application stall.
    // Not the ordinary blocked-car recovery path used by the physics controller.
    if (!initialized || elapsed>500 || distance>80.0f) {
      if (initialized) ++rebases;
      position=target;time=now;previous_speed=speed;initialized=true;return position;
    }
    if (!elapsed) return position;
    const float dt=std::min(elapsed,100u)*0.001f;
    const float limit=(std::max(speed,previous_speed)+5.0f)*dt;
    const float k=distance>limit && distance>0 ? limit/distance : 1.0f;
    for (unsigned i=0;i<3;++i) position[i]+=(target[i]-position[i])*k;
    time=now;previous_speed=speed;return position;
  }
};
}
