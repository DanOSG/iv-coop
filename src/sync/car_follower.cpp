#include "sync/car_follower.h"
#include "sync/vehicle_follow_policy.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace ivc::sync {
namespace n = natives;
namespace {
constexpr float kSnapDist = 10.0f; // m of error before the car is teleported instead of steered
} // namespace

float forward_speed(const CarPose& p) {
  // The car's forward axis (+Y) rotated by its orientation.
  const float fx = 2.0f * (p.qx * p.qy - p.qw * p.qz);
  const float fy = 1.0f - 2.0f * (p.qx * p.qx + p.qz * p.qz);
  const float fz = 2.0f * (p.qy * p.qz + p.qw * p.qx);
  return p.vx * fx + p.vy * fy + p.vz * fz;
}

void CarFollower::reset() {
  traffic_={};traffic_mode_=false;
  have_last_ = false;
  have_yaw_ = false;
  blocked_s_ = 0;
  gain_=1.0f, steer_=0, last_target_yaw_=0;
  last_vel_={}, last_request_={};
  last_drive_ms_=0, have_time_=false;
}
void CarFollower::release(n::Vehicle car) {
  if (steering_.release() && car && n::DoesVehicleExist(car)) n::SetVehicleSteerBias(car,0.0f);
  reset();
}

void CarFollower::snap(n::Vehicle car, const CarPose& t) {
  release(car); // old yaw derivative/steering must not survive the discontinuity
  n::SetCarCoordinatesNoOffset(car, {t.x, t.y, t.z});
  n::SetVehicleQuaternion(car, {t.qx, t.qy, t.qz, t.qw});
  n::SetCarForwardSpeed(car, t.speed);
  have_last_ = false; // the teleport invalidates the velocity measurement
  blocked_s_ = 0;
  ++snaps;
}

void CarFollower::drive_traffic(n::Vehicle car,const CarPose& t,std::uint32_t now_ms) {
  FollowRotation q{t.qx,t.qy,t.qz,t.qw};
  if (!normalize_rotation(q)) return;
  if (!traffic_mode_) {release(car);traffic_mode_=true;}
  const auto p=traffic_.advance({t.x,t.y,t.z},std::hypot(t.vx,t.vy,t.vz),now_ms);
  if (!p) return;
  const auto cur=n::GetCarCoordinates(car);
  error_m=std::hypot(t.x-cur.x,t.y-cur.y);
  // Do not disable collision or run another ambient driving task on this peer.
  // World damage is measured before playback; the sim owner supplies trajectory.
  if (std::hypot((*p)[0]-cur.x,(*p)[1]-cur.y,(*p)[2]-cur.z)>0.002f)
    n::SetCarCoordinatesNoOffset(car,{(*p)[0],(*p)[1],(*p)[2]});
  n::SetVehicleQuaternion(car,{q[0],q[1],q[2],q[3]});
  CarPose normalized=t;normalized.qx=q[0];normalized.qy=q[1];normalized.qz=q[2];normalized.qw=q[3];
  n::SetCarForwardSpeed(car,forward_speed(normalized));
  steer_=t.have_source_steer ? t.source_steer : 0;
}

void CarFollower::drive(n::Vehicle car, const CarPose& t, std::uint32_t now_ms) {
  if (traffic_mode_) release(car);
  auto q=FollowRotation{t.qx,t.qy,t.qz,t.qw};
  if (!normalize_rotation(q) || !std::isfinite(t.x) || !std::isfinite(t.y) || !std::isfinite(t.z) ||
      !std::isfinite(t.vx) || !std::isfinite(t.vy) || !std::isfinite(t.vz) || !std::isfinite(t.speed)) {
    release(car); return;
  }
  const auto step=follow_step(now_ms-last_drive_ms_,!have_time_);
  if (!step.advance) return; // same timestamp: no second impulse or fake yaw derivative
  if (step.reset_history) release(car);
  last_drive_ms_=now_ms, have_time_=true;
  const n::Vector3 cur=n::GetCarCoordinates(car);
  if (!std::isfinite(cur.x) || !std::isfinite(cur.y) || !std::isfinite(cur.z)) { release(car); return; }
  error_m=std::hypot(t.x-cur.x,t.y-cur.y);
  CarPose normalized=t;
  normalized.qx=q[0],normalized.qy=q[1],normalized.qz=q[2],normalized.qw=q[3];
  normalized.speed=forward_speed(normalized);
  drive_physics(car,normalized,step.force_dt,step.clock_dt);
}

// Each frame we request the velocity change that brings the car onto the owner's track
// (their velocity plus a pull toward their position) through APPLY_FORCE_TO_CAR with mass
// scaling. Which force type is an impulse isn't known statically, so the controller
// measures how much velocity change it actually got per m/s requested (horizontal only,
// gravity-free) and scales its requests by that.
void CarFollower::drive_physics(n::Vehicle car, const CarPose& t, float dt,float clock_dt) {
  constexpr float kPull = 2.0f;      // 1/s: position error -> corrective velocity
  constexpr float kMaxPull = 8.0f;   // m/s cap on the corrective part
  // Authority: a car-like 2 g. Enough to hold a fast circle, but weak enough that walls
  // and other cars win the contact, so the car stops/deflects instead of being bulldozed
  // through (it then snaps once it's kSnapDist behind).
  constexpr float kMaxAccel = 20.0f; // m/s^2
  constexpr float kSnapDz = 4.0f;

  const n::Vector3 cur = n::GetCarCoordinates(car);
  if (!std::isfinite(cur.x) || !std::isfinite(cur.y) || !std::isfinite(cur.z)) { release(car); return; }
  if (error_m > kSnapDist || std::fabs(t.z - cur.z) > kSnapDz) {
    snap(car, t);
    return;
  }
  const n::Vector3 vel = n::GetCarSpeedVector(car);
  if (!std::isfinite(vel.x) || !std::isfinite(vel.y) || !std::isfinite(vel.z)) { release(car); return; }

  const auto native_q=n::GetVehicleQuaternion(car);
  FollowRotation current_q{native_q.x,native_q.y,native_q.z,native_q.w};
  if (normalize_rotation(current_q)) {
    const float dot=current_q[0]*t.qx+current_q[1]*t.qy+current_q[2]*t.qz+current_q[3]*t.qw;
    if (follower_at_rest(error_m,t.z-cur.z,std::hypot(t.vx,t.vy,t.vz),std::hypot(vel.x,vel.y,vel.z),dot)) {
      have_last_=have_yaw_=false;blocked_s_=0;
      if (steering_.release()) n::SetVehicleSteerBias(car,0.0f);
      return; // don't wake a parked car with zero impulses/equal rotation every frame
    }
  }

  // Learn the gain from last frame's request (horizontal, only when the request was big
  // enough to measure over noise from friction, collisions and the engine).
  if (have_last_ && blocked_s_ <= 0.75f) {
    const float rx = last_request_.x, ry = last_request_.y;
    const float req2 = rx * rx + ry * ry;
    if (req2 > 0.01f) { // requests are per-frame sized (<= 2 g * dt), so a low floor
      const float got = ((vel.x - last_vel_.x) * rx + (vel.y - last_vel_.y) * ry) / req2;
      if (got > 0.001f && got < 3.0f) gain_ += (got - gain_) * frame_blend(0.1f,clock_dt);
    }
  }

  // Prefer the actual owner's wheel angle, including stationary steering.
  // Yaw-rate inference remains only a fail-closed fallback without CE inputs.
  const float yaw = std::atan2(2.0f * (t.qw * t.qz + t.qx * t.qy), 1.0f - 2.0f * (t.qy * t.qy + t.qz * t.qz));
  if (t.have_source_steer) steer_=t.source_steer;
  else if (have_yaw_) {
    float dyaw = yaw - last_target_yaw_;
    if (dyaw > std::numbers::pi_v<float>) dyaw -= 2 * std::numbers::pi_v<float>;
    if (dyaw < -std::numbers::pi_v<float>) dyaw += 2 * std::numbers::pi_v<float>;
    const float rate = dyaw / clock_dt;
    constexpr float kWheelbase = 2.7f, kMaxSteer = 0.6f; // m, rad
    const float speed = std::max(std::fabs(t.speed), 2.0f);
    const float target_steer = std::clamp(std::atan(kWheelbase * rate / speed) / kMaxSteer, -1.0f, 1.0f);
    steer_ += (target_steer - steer_) * frame_blend(0.2f,clock_dt); // yaw rate from 30 Hz snapshots is jumpy
  }
  have_yaw_ = true;
  last_target_yaw_ = yaw;
  n::SetVehicleSteerBias(car,t.have_source_steer ? 0.0f : steer_); // actual angle is applied after seat binding
  steering_.mark();

  // Horizontal only: gravity and suspension keep the car on the road; height mismatches
  // beyond kSnapDz are fixed by snapping.
  const float ex = t.x - cur.x, ey = t.y - cur.y;
  const float pull = std::hypot(ex, ey) * kPull;
  const float pull_scale = pull > kMaxPull ? kMaxPull / pull : 1.0f;
  const float dvx = t.vx + ex * kPull * pull_scale - vel.x;
  const float dvy = t.vy + ey * kPull * pull_scale - vel.y;
  const float dv = std::hypot(dvx, dvy);
  const float max_dv = kMaxAccel * dt;
  const float dv_scale = dv > max_dv ? max_dv / dv : 1.0f;
  const n::Vector3 want{dvx * dv_scale, dvy * dv_scale, 0.0f};

  // Blocked: back off against walls/traffic, but don't latch zero-force forever.
  // Brief bounded retries let an unblocked car move again without requiring a
  //10m teleport; no forced orientation during those contact-recovery probes.
  constexpr float kBlockedErr = 3.0f, kBlockedAfter = 0.75f;
  const float err = std::hypot(ex, ey);
  const float toward = err > 0.01f ? (vel.x * ex + vel.y * ey) / err : 0.0f;
  if (err > kBlockedErr && toward < 1.5f)
    blocked_s_ += clock_dt;
  else
    blocked_s_ = 0; // positive progress clears the latch immediately
  const bool contact_recovery = blocked_s_ > kBlockedAfter;
  if (contact_recovery) {
    have_last_ = false; // never calibrate the force gain against a collision
    if (!blocked_retry_allowed(blocked_s_)) return;
  }

  const float g = std::max(gain_, 0.005f);
  n::ApplyForceToCar(car, force_type, {want.x / g, want.y / g, want.z / g});
  last_vel_ = vel;
  last_request_ = want;
  have_last_ = true;

  if (contact_recovery) return; // bounded push only; don't rotate through an obstacle
  // Short-arc SLERP with time-scaled damping, not a fraction per rendered frame.
  // No per-frame forward-speed setter: it fights lateral/vertical suspension motion.
  if (const auto out=follow_rotation(current_q,{t.qx,t.qy,t.qz,t.qw},clock_dt))
    n::SetVehicleQuaternion(car,{(*out)[0],(*out)[1],(*out)[2],(*out)[3]});
}

} // namespace ivc::sync
