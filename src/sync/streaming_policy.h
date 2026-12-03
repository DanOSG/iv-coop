#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ivc::sync::streaming {
// Network interest, not a graphics/LOD override. Only existing host entities.
// Stream moving cars before they enter the nearby interactive zone. Never
// force the game to generate cars outside the host's loaded population.
inline constexpr float vehicle_enter_m = 320.0f, vehicle_leave_m = 400.0f;
inline constexpr float ped_enter_m = 50.0f, ped_leave_m = 75.0f;
inline constexpr float near_m = 40.0f, mid_m = 80.0f;
inline constexpr std::uint32_t police_slots=8, max_peds=32;
// A driver stopped at a light is still traffic. Unoccupied parked cars use
// explicit interaction registration instead of permanent ambient replication.
inline bool traffic_candidate(bool road,bool live_driver) {return road && live_driver;}
inline constexpr std::uint32_t pool_reserve = 16, render_reserve = 512;
inline bool select_car(bool police,bool siren,float speed) {return police && (siren || (std::isfinite(speed)&&speed>1.0f));}
inline bool select_ped(bool police,bool selected_crew) {return police || selected_crew;}
inline std::uint32_t pose_rate(bool physical_car,bool ped,std::uint32_t rate,std::uint32_t realtime,bool police=false) {
  return std::max(1u,(physical_car || (ped && police)) ? std::min(realtime,20u) : std::min(rate,ped ? 10u : 5u));
}
inline bool interested(float nearest_recipient_m, bool vehicle, bool already_shared) {
  const auto radius = vehicle ? (already_shared ? vehicle_leave_m : vehicle_enter_m)
                              : (already_shared ? ped_leave_m : ped_enter_m);
  return std::isfinite(nearest_recipient_m) && nearest_recipient_m <= radius;
}
inline std::uint32_t rate(float distance_m, bool protected_entity, std::uint32_t realtime_hz) {
  if (protected_entity) return std::min(realtime_hz,20u); // police pursuit stays precise
  if (distance_m <= near_m) return std::min(realtime_hz,10u);
  return std::min(realtime_hz, distance_m <= mid_m ? 5u : 2u);
}
inline std::uint32_t delay(float distance_m, bool protected_entity, std::uint32_t realtime_ms) {
  if (protected_entity || distance_m <= near_m) return std::max(realtime_ms,100u);
  return std::max(realtime_ms, distance_m <= mid_m ? 200u : 500u);
}
inline float slew_delay(float current, float target, std::uint32_t elapsed_ms) {
  const float step = std::min(elapsed_ms,100u)*0.25f;
  return current + std::clamp(target-current,-step,step);
}
inline bool visual_mode(float local_distance, bool was_visual, bool local_occupant) {
  return !local_occupant && local_distance>(was_visual ? 200.0f : 250.0f);
}
inline std::uint32_t spawn_slots(std::uint32_t free, bool ordinary) {
  return ordinary ? (free > pool_reserve ? free-pool_reserve : 0) : free;
}
} // namespace ivc::sync::streaming
