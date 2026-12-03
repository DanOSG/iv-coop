#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
namespace ivc::sync {
// Source steer is ACTUAL wheel angle in radians. Native desired input1080 is
// normalized and is multiplied by handling+84 before becoming actual1088.
inline std::optional<float> desired_vehicle_steer(float actual,float max_angle,bool bike=false) {
  if (!std::isfinite(actual) || !std::isfinite(max_angle) || max_angle<0.01f || max_angle>3.142f) return {};
  const float input=std::clamp(actual/max_angle,-1.0f,1.0f);
  // Bike input is signed-squared before handling lock (CECD94..CECDD1).
  return bike ? std::copysign(std::sqrt(std::fabs(input)),input) : input;
}
inline bool input_lease_fresh(std::uint32_t now,std::uint32_t armed) {return now-armed<=300;}
inline bool input_driver_allowed(std::uintptr_t recorded,std::uintptr_t current,
    std::uintptr_t hero,std::uintptr_t controlled) {
  return recorded==current && (!current || (current!=hero && current!=controlled));
}
}
