#pragma once
#include <algorithm>
#include <cmath>
namespace ivc::sync {
inline constexpr float replica_still_speed(bool adopted) {return adopted ? 0.5f : 0.1f;}
inline bool replica_standing(float vx,float vy,bool adopted) {return std::hypot(vx,vy)<replica_still_speed(adopted);}
inline float player_lookahead_m(float speed,bool aiming) {
  return aiming ? std::clamp(speed*0.6f,2.5f,4.0f) : std::clamp(speed*0.25f,1.0f,1.8f);
}
inline float player_motor_start(float speed,float nominal) {return std::clamp(speed/nominal,0.05f,1.5f);}
// Feedback uses OBSERVED root displacement, not a guessed model gait speed.
// This changes animation/task speed, NOT coordinates, collision or velocity.
inline float player_motor_step(float ratio,float speed,float along_error,float observed,float dt) {
  if (!std::isfinite(ratio) || ratio<0.05f || ratio>1.5f || !std::isfinite(speed) || !std::isfinite(along_error) ||
      !std::isfinite(observed) || !std::isfinite(dt)) return 1;
  if (dt<=0 || dt>0.5f || std::fabs(observed)>20) return ratio;
  dt=std::min(dt,0.1f);
  if (observed<0.15f && along_error>0.8f) // contact/turning: no integral wind-up
    return ratio>1 ? std::max(1.0f,ratio-(ratio-1)*dt*4) : ratio;
  const float wanted=std::max(0.1f,speed+std::clamp(along_error*0.8f,-1.2f,1.2f));
  return std::clamp(ratio+(wanted-observed)*dt*0.8f,0.05f,1.5f);
}
}
