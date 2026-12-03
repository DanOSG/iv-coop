#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "sync/snapshot_buffer.h"

namespace ivc::sync {

inline constexpr std::uint32_t kNoVehicle = 0;

// Player snapshot. Grows as sync covers more (pad state, aim, weapon).
// Wire encoding lives in net/protocol.h.
struct PlayerState {
  std::uint32_t time_ms = 0; // sender clock when captured
  std::uint16_t seq = 0;
  float x = 0, y = 0, z = 0;
  float vx = 0, vy = 0, vz = 0;
  float heading = 0; // degrees, 0..360
  std::uint32_t model = 0;
  std::uint8_t in_vehicle = 0;
  // Which networked vehicle the player is in (kNoVehicle if on foot) and which seat:
  // -1 driver, 0.. passenger seats.
  std::uint32_t vehicle_id = kNoVehicle;
  std::int8_t seat = -1;
  std::uint8_t render_gait = 0; // LOCAL only: 1 walk/2 run/3 sprint; occupies former padding, not encoded

  // Combat (M5).
  std::uint16_t health = 200;
  std::uint16_t armour = 0;
  std::uint32_t weapon = 0;  // weapon type in hand (0 = unarmed)
  std::uint16_t shots = 0;   // cumulative shots fired (wraps); receivers fire the difference
  float ax = 0, ay = 0, az = 0; // aim point (world)
  std::uint8_t flags = 0;    // kAiming | kDead | kDowned | kRagdoll | kOnFire
  std::uint8_t wanted = 0;   // wanted level 0-6

  static constexpr std::uint8_t kAiming = 1;
  static constexpr std::uint8_t kDead = 2;
  static constexpr std::uint8_t kDowned = 4; // down, waiting for a revive (sync/downed)
  static constexpr std::uint8_t kRagdoll = 8; // knocked over (vehicle, explosion, fall...): copies ragdoll too
  static constexpr std::uint8_t kOnFire = 16;
  static constexpr std::uint8_t kDriveby = 32; // native in-car gun pose (not guessed from wanted/heading)
  static constexpr std::uint8_t kDucking = 64; // actual native stance, not inferred from speed

  // Outfit (M6d): drawable + texture variation for each of the 11 ped components.
  std::uint8_t drawable[11] = {};
  std::uint8_t texture[11] = {};

  bool valid() const {
    const auto position=[](float v){return std::isfinite(v) && std::fabs(v)<=1000000;};
    const auto velocity=[](float v){return std::isfinite(v) && std::fabs(v)<=5000;};
    return position(x)&&position(y)&&position(z)&&position(ax)&&position(ay)&&position(az) &&
      velocity(vx)&&velocity(vy)&&velocity(vz)&&std::isfinite(heading)&&std::fabs(heading)<=3600 &&
      in_vehicle<=1 && seat>=-1 && seat<8 && wanted<=6 && !(flags&0x80);
  }
  static bool same_motion(const PlayerState& a,const PlayerState& b) {
    return a.model==b.model && a.in_vehicle==b.in_vehicle && a.vehicle_id==b.vehicle_id && a.seat==b.seat &&
      !((a.flags^b.flags)&(kDead|kDowned|kRagdoll));
  }
  static void timeline_velocity(const PlayerState& a,const PlayerState& b,PlayerState& out) {
    const auto ms=b.time_ms-a.time_ms;
    if (!same_motion(a,b) || !ms || ms>250) return;
    const float dt=static_cast<float>(ms)/1000;
    const float dx=(b.x-a.x)/dt,dy=(b.y-a.y)/dt,dz=(b.z-a.z)/dt;
    const float limit=std::max(12.0f,2*std::max(std::hypot(a.vx,a.vy,a.vz),std::hypot(b.vx,b.vy,b.vz))+1);
    // The position curve lives on the sender WALL clock. Its derivative, not
    // a future/native-game-time velocity, must drive the rendered task. Reject
    // teleport-sized chords rather than interpreting them as a running speed.
    if (std::isfinite(dx)&&std::isfinite(dy)&&std::isfinite(dz)&&std::hypot(dx,dy,dz)<=limit)
      out.vx=dx,out.vy=dy,out.vz=dz;
  }
  static float lerp_angle(float a, float b, float k) {
    float d = std::fmod(b - a + 540.0f, 360.0f) - 180.0f;
    return std::fmod(a + d * k + 360.0f, 360.0f);
  }
  static std::uint8_t native_gait(const PlayerState& s) {
    const float speed=std::hypot(s.vx,s.vy);return speed<2.5f ? 1 : speed<5.5f ? 2 : 3;
  }
  static PlayerState lerp(const PlayerState& a, const PlayerState& b, float k) {
    if (k>=1) {auto o=b;o.render_gait=native_gait(b);timeline_velocity(a,b,o);return o;}
    if (k<=0) return a;
    // Never blend across body/seat/life transitions or publish future shots,
    // death, stance, weapon or vehicle state before its timeline timestamp.
    if (!same_motion(a,b)) return a;
    PlayerState o = a;
    o.time_ms=a.time_ms+static_cast<std::uint32_t>(static_cast<float>(b.time_ms-a.time_ms)*k);
    o.x = a.x + (b.x - a.x) * k;
    o.y = a.y + (b.y - a.y) * k;
    o.z = a.z + (b.z - a.z) * k;
    o.vx=a.vx+(b.vx-a.vx)*k;o.vy=a.vy+(b.vy-a.vy)*k;o.vz=a.vz+(b.vz-a.vz)*k;
    o.render_gait=native_gait(o); // preserve native gait before translating velocity to the pose clock
    timeline_velocity(a,b,o);
    if (a.weapon==b.weapon) {o.ax=a.ax+(b.ax-a.ax)*k;o.ay=a.ay+(b.ay-a.ay)*k;o.az=a.az+(b.az-a.az)*k;}
    o.heading = lerp_angle(a.heading, b.heading, k);
    return o;
  }
  static PlayerState extrapolate(const PlayerState& s, float dt) {
    PlayerState o = s;
    o.x += s.vx * dt, o.y += s.vy * dt, o.z += s.vz * dt;
    return o;
  }
  static PlayerState extrapolate(const PlayerState& s,float dt,bool exhausted) {
    auto o=extrapolate(s,dt);
    if (exhausted) o.vx=o.vy=o.vz=0; // held endpoint must not command endless running
    return o;
  }
  static PlayerState extrapolate(const PlayerState& previous,const PlayerState& last,float dt,bool exhausted) {
    auto motion=last;motion.render_gait=native_gait(last);timeline_velocity(previous,last,motion);
    return extrapolate(motion,dt,exhausted);
  }
};

using Interpolator = SnapshotBuffer<PlayerState>;

} // namespace ivc::sync
