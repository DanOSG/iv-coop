#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
namespace ivc::sync {
inline float frame_blend(float at60,float dt) {
  return 1.0f-std::pow(1.0f-at60,std::max(0.0f,dt)*60.0f);
}
struct FollowStep { float clock_dt=1.0f/60,force_dt=1.0f/60; bool advance=true,reset_history=false; };
inline FollowStep follow_step(std::uint32_t elapsed_ms,bool first) {
  if (first) return {};
  if (!elapsed_ms) return {0,0,false,false};
  const auto dt=elapsed_ms/1000.0f;
  return {std::min(dt,0.25f),std::min(dt,0.05f),true,elapsed_ms>250};
}
// After a blocked follower backs off, periodically test a short bounded push.
// A zero-force state must not latch forever after the obstacle has gone away.
inline bool blocked_retry_allowed(float blocked_seconds) {
  if (!std::isfinite(blocked_seconds)) return false;
  if (blocked_seconds <= 0.75f) return true;
  return std::fmod(blocked_seconds - 0.75f, 0.65f) >= 0.5f;
}
// No freeze: merely omit redundant force/rotation setters for an already
// aligned, motionless body. Native contacts/driver input still wake it normally.
inline bool follower_at_rest(float error,float dz,float target_speed,float local_speed,float rotation_dot) {
  return std::isfinite(error)&&std::isfinite(dz)&&std::isfinite(target_speed)&&std::isfinite(local_speed)&&
    std::isfinite(rotation_dot) && error>=0 && error<0.02f && std::fabs(dz)<0.05f &&
    target_speed>=0 && target_speed<0.02f && local_speed>=0 && local_speed<0.02f &&
    std::fabs(rotation_dot)>0.999999f;
}
struct SteeringLease {
  bool active=false;
  void mark() { active=true; }
  bool release() { const bool owned=active; active=false; return owned; }
};
using FollowRotation=std::array<float,4>;
inline bool normalize_rotation(FollowRotation& q) {
  float norm=0;
  for (const auto v:q) { if (!std::isfinite(v)) return false; norm+=v*v; }
  if (!std::isfinite(norm) || norm<1e-8f) return false;
  const auto scale=1.0f/std::sqrt(norm);
  for (auto& v:q) v*=scale;
  return true;
}
inline std::optional<FollowRotation> follow_rotation(FollowRotation a,FollowRotation b,float dt) {
  if (!normalize_rotation(a) || !normalize_rotation(b) || !std::isfinite(dt)) return std::nullopt;
  float dot=0;
  for (unsigned i=0;i<4;++i) dot+=a[i]*b[i];
  if (dot<0) { for (auto& v:b) v=-v; dot=-dot; }
  dot=std::clamp(dot,0.0f,1.0f);
  const auto alpha=frame_blend(0.15f,dt);
  float x=1-alpha,y=alpha;
  if (dot<0.9995f) {
    const auto angle=std::acos(dot),denom=std::sin(angle);
    x=std::sin((1-alpha)*angle)/denom; y=std::sin(alpha*angle)/denom;
  }
  FollowRotation out{};
  for (unsigned i=0;i<4;++i) out[i]=a[i]*x+b[i]*y;
  if (!normalize_rotation(out)) return std::nullopt;
  return out;
}
} // namespace ivc::sync
