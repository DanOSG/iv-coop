#pragma once
// Networked-entity messages (M4), carried on the session's game-message lane.
//
//   EntityCreate  host -> all, reliable   : a new networked entity exists
//   EntityDelete  host -> all, reliable
//   EntityOwner   host -> all, reliable   : its sim owner changed
//   EntityState   sim owner -> all, unreliable: pose/velocity/health stream
//
// Every entity's *script owner* is the host (its copy is what story scripts read and
// write). Its *sim owner* is the player whose copy runs physics/AI, normally the nearest.

#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "net/bytes.h"
#include "net/protocol.h"
#include "sync/snapshot_buffer.h"
#include "sync/police_vehicle_policy.h"
#include "sync/vehicle_control_state.h"

namespace ivc::sync {

enum class GameMsg : std::uint8_t {
  EntityCreate = net::kFirstGameMsg, // 16
  EntityDelete = 17,
  EntityOwner = 18,
  EntityState = 19,
  Damage = 20, // attacker -> all, reliable: the target's owner applies it (M5)
  VehicleRegister = 80, // client -> host, reliable: adopt an existing local car, never spawn a second copy
};

// Damage dealt by the sender to a player or a networked entity, as detected on the
// sender's copy of the target. Only the target's owner applies it.
enum class DamageTarget : std::uint8_t { Player = 0, Entity = 1 };
struct Damage {
  DamageTarget kind = DamageTarget::Player;
  std::uint32_t target = 0; // player id or entity id
  std::uint16_t amount = 0;
  std::uint32_t weapon = 0;
  static constexpr std::uint8_t kVehicleFatal=1;
  std::uint32_t epoch=0,serial=0;
  float engine_amount=0;
  std::uint8_t flags=0;
  std::uint16_t observed_body=0;
  float observed_engine=0; // post-contact ceiling for idempotent ownership handoff
};
inline bool handoff_damage_window(std::uint32_t reported,std::uint32_t previous,std::uint32_t current,std::uint32_t elapsed) {
  return reported && reported==previous && reported<current && elapsed<=3000;
}


enum class EntityType : std::uint8_t { Ped = 1, Vehicle = 2, Object = 3 };

struct EntityState {
  std::uint32_t time_ms = 0;
  std::uint16_t seq = 0;
  std::uint32_t id = 0;
  float x = 0, y = 0, z = 0;
  float vx = 0, vy = 0, vz = 0;
  float qx = 0, qy = 0, qz = 0, qw = 1; // vehicles/objects: full orientation; peds: yaw only
  std::uint16_t health = 200;
  std::uint32_t health_revision = 0;
  std::uint32_t epoch = 1; // reject old-owner packets, including an earlier tenure of the same owner
  float engine_health = 1000.0f;
  std::uint8_t engine_state = 0; // 0 unavailable; 1 off; 2 running/starting
  float engine_rpm = 0;
  VehicleControls controls;
  std::array<std::int32_t, 4> colour{};
  std::uint8_t siren = 0;

  // Peds: what they're doing, so a joiner's copy does the same (walk/run, gun, shots at the same target,
  // crouch, ragdoll, fire, seat).
  std::uint32_t weapon = 0;
  std::uint16_t shots = 0;           // cumulative rounds fired (wraps); copies fire the difference
  std::uint8_t flags = 0;            // kShooting | kRagdoll | kOnFire | kDucking
  float ax = 0, ay = 0, az = 0;      // aim point (world)
  std::uint8_t target = 0xFF;        // the player it's shooting at (copies aim at their copy of them)
  std::uint32_t vehicle = 0;         // networked vehicle it sits in (0: on foot)
  std::int8_t seat = -1;             // -1 driver, 0.. passenger seats
  static constexpr std::uint8_t kShooting = 1, kRagdoll = 2, kOnFire = 4, kDucking = 8;

  static EntityState lerp(const EntityState& a, const EntityState& b, float k) {
    EntityState o = b;
    o.controls=VehicleControls::lerp(a.controls,b.controls,k);
    o.engine_rpm=a.engine_rpm+(b.engine_rpm-a.engine_rpm)*k;
    o.x = a.x + (b.x - a.x) * k, o.y = a.y + (b.y - a.y) * k, o.z = a.z + (b.z - a.z) * k;
    // The physical follower consumes velocity too. Taking b's future velocity
    // wholesale made its feed-forward jump at packet cadence despite a smooth pose.
    o.vx = a.vx + (b.vx - a.vx) * k, o.vy = a.vy + (b.vy - a.vy) * k, o.vz = a.vz + (b.vz - a.vz) * k;
    // Precise entities (EntitySync::kPreciseBit, an activity's physics object): a cubic Hermite through both
    // snapshots' positions and velocities, so a ball's path between frames curves the way it moved.
    if ((b.id & 0x400000) && !(b.id & 0xFF800000u) && b.time_ms != a.time_ms) {
      const float t = static_cast<float>(b.time_ms - a.time_ms) / 1000.0f;
      const float k2 = k * k, k3 = k2 * k;
      const float h00 = 2 * k3 - 3 * k2 + 1, h10 = k3 - 2 * k2 + k, h01 = -2 * k3 + 3 * k2, h11 = k3 - k2;
      o.x = h00 * a.x + h10 * t * a.vx + h01 * b.x + h11 * t * b.vx;
      o.y = h00 * a.y + h10 * t * a.vy + h01 * b.y + h11 * t * b.vy;
      o.z = h00 * a.z + h10 * t * a.vz + h01 * b.z + h11 * t * b.vz;
    }
    const float dot = a.qx * b.qx + a.qy * b.qy + a.qz * b.qz + a.qw * b.qw;
    const float s = dot < 0 ? -1.0f : 1.0f;
    o.qx = a.qx + (s * b.qx - a.qx) * k, o.qy = a.qy + (s * b.qy - a.qy) * k;
    o.qz = a.qz + (s * b.qz - a.qz) * k, o.qw = a.qw + (s * b.qw - a.qw) * k;
    const float len = std::sqrt(o.qx * o.qx + o.qy * o.qy + o.qz * o.qz + o.qw * o.qw);
    if (len > 1e-6f) o.qx /= len, o.qy /= len, o.qz /= len, o.qw /= len;
    return o;
  }
  // Police road vehicles: position and velocity follow the SAME bounded curve.
  // Ordinary traffic/peds/precise objects retain their existing interpolation.
  static EntityState lerp_police_vehicle(const EntityState& a,const EntityState& b,float k) {
    auto out=lerp(a,b,k);
    if (a.epoch!=b.epoch || a.id!=b.id || b.time_ms==a.time_ms) return out;
    if (const auto m=police_vehicle::curve({a.x,a.y,a.z},{b.x,b.y,b.z},
        {a.vx,a.vy,a.vz},{b.vx,b.vy,b.vz},static_cast<float>(b.time_ms-a.time_ms)/1000.0f,k)) {
      out.x=m->position[0];out.y=m->position[1];out.z=m->position[2];
      out.vx=m->velocity[0];out.vy=m->velocity[1];out.vz=m->velocity[2];
    }
    return out;
  }
  static EntityState extrapolate(const EntityState& s, float dt) {
    EntityState o = s;
    o.x += s.vx * dt, o.y += s.vy * dt, o.z += s.vz * dt;
    return o;
  }

  // Peds: heading (degrees, IV convention) <-> yaw quaternion about +Z.
  static void set_heading(EntityState& s, float heading_deg) {
    const float h = heading_deg * 3.14159265f / 180.0f;
    s.qx = s.qy = 0, s.qz = std::sin(h / 2), s.qw = std::cos(h / 2);
  }
  float heading() const {
    float h = std::atan2(2.0f * (qw * qz + qx * qy), 1.0f - 2.0f * (qy * qy + qz * qz)) * 180.0f / 3.14159265f;
    return h < 0 ? h + 360.0f : h;
  }
};

using EntityInterpolator = SnapshotBuffer<EntityState>;

struct EntityCreate {
  std::uint32_t id = 0;
  EntityType type = EntityType::Ped;
  std::uint32_t model = 0;
  float x = 0, y = 0, z = 0;
  float qx = 0, qy = 0, qz = 0, qw = 1;
  std::uint8_t sim_owner = 0;
  std::uint32_t epoch = 1, registration_token = 0;
  std::uint8_t origin = 255, retained = 0;
  std::uint8_t script_owned = 0, police = 0; // police: ped type6 or host-classified police road vehicle
  float vx = 0, vy = 0, vz = 0;
  std::uint16_t health = 200;
  std::uint32_t health_revision = 0;
  float engine_health = 1000.0f;
  std::uint8_t engine_state = 0; // 0 unavailable; 1 off; 2 running/starting
  float engine_rpm = 0;
  VehicleControls controls;
  std::array<std::int32_t, 4> colour{};
  std::uint8_t siren = 0;
};

// --- encoding: [type][sender (stamped by the session)][payload] ---
inline void write_controls(net::Writer& w,const VehicleControls& c) {
  w.put(c.flags);
  if (c.available()) w.put(c.gas).put(c.brake).put(c.steer).put(c.gear);
}
inline bool read_controls(net::Reader& r,VehicleControls& c) {
  r.get(c.flags);
  if (c.available()) r.get(c.gas),r.get(c.brake),r.get(c.steer),r.get(c.gear);
  return r.ok() && c.valid();
}

inline std::vector<std::uint8_t> encode_create(const EntityCreate& c) {
  net::Writer w;
  w.put(GameMsg::EntityCreate).put(std::uint8_t{0}).put(c.id).put(c.type).put(c.model).put(c.x).put(c.y).put(c.z)
      .put(c.qx).put(c.qy).put(c.qz).put(c.qw).put(c.sim_owner).put(c.epoch).put(c.registration_token)
      .put(c.origin).put(c.retained).put(c.health).put(c.engine_health).put(c.colour).put(c.siren).put(c.vx).put(c.vy).put(c.vz)
      .put(c.script_owned).put(c.police).put(c.health_revision).put(c.engine_state).put(c.engine_rpm);
  write_controls(w,c.controls);
  return std::move(w.data());
}

inline std::vector<std::uint8_t> encode_delete(std::uint32_t id) {
  net::Writer w;
  w.put(GameMsg::EntityDelete).put(std::uint8_t{0}).put(id);
  return std::move(w.data());
}

inline std::vector<std::uint8_t> encode_owner(std::uint32_t id, std::uint8_t sim_owner, std::uint32_t epoch) {
  net::Writer w;
  w.put(GameMsg::EntityOwner).put(std::uint8_t{0}).put(id).put(sim_owner).put(epoch);
  return std::move(w.data());
}

inline std::vector<std::uint8_t> encode_entity_state(const EntityState& s) {
  net::Writer w;
  w.put(GameMsg::EntityState).put(std::uint8_t{0}).put(s.id).put(s.seq).put(s.time_ms).put(s.x).put(s.y).put(s.z)
      .put(s.vx).put(s.vy).put(s.vz).put(s.qx).put(s.qy).put(s.qz).put(s.qw).put(s.health).put(s.weapon).put(s.shots)
      .put(s.flags).put(s.ax).put(s.ay).put(s.az).put(s.target).put(s.vehicle).put(s.seat)
      .put(s.epoch).put(s.engine_health).put(s.colour).put(s.siren).put(s.health_revision).put(s.engine_state).put(s.engine_rpm);
  write_controls(w,s.controls);
  return std::move(w.data());
}

inline std::vector<std::uint8_t> encode_damage(const Damage& d) {
  net::Writer w;
  w.put(GameMsg::Damage).put(std::uint8_t{0}).put(d.kind).put(d.target).put(d.amount).put(d.weapon);
  if (d.kind==DamageTarget::Entity) w.put(d.epoch).put(d.serial).put(d.engine_amount).put(d.flags).put(d.observed_body).put(d.observed_engine);
  return std::move(w.data());
}

// Decoded form of any entity/combat message.
struct EntityMsg {
  GameMsg type{};
  std::uint8_t sender = 0;
  EntityCreate create;    // EntityCreate
  std::uint32_t id = 0;   // EntityDelete / EntityOwner
  std::uint8_t owner = 0; // EntityOwner
  std::uint32_t epoch = 0;
  EntityState state;      // EntityState
  Damage damage;          // Damage
};

inline std::optional<EntityMsg> decode_entity_msg(std::span<const std::uint8_t> data) {
  net::Reader r(data);
  EntityMsg m;
  r.get(m.type), r.get(m.sender);
  switch (m.type) {
    case GameMsg::EntityCreate: {
      auto& c = m.create;
      r.get(c.id), r.get(c.type), r.get(c.model), r.get(c.x), r.get(c.y), r.get(c.z);
      r.get(c.qx), r.get(c.qy), r.get(c.qz), r.get(c.qw), r.get(c.sim_owner), r.get(c.epoch), r.get(c.registration_token);
      r.get(c.origin), r.get(c.retained), r.get(c.health), r.get(c.engine_health), r.get(c.colour), r.get(c.siren);
      r.get(c.vx), r.get(c.vy), r.get(c.vz), r.get(c.script_owned), r.get(c.police), r.get(c.health_revision), r.get(c.engine_state), r.get(c.engine_rpm);
      if (!read_controls(r,c.controls) || (c.type!=EntityType::Vehicle && c.controls.available())) return std::nullopt;
      if (c.type < EntityType::Ped || c.type > EntityType::Object || c.sim_owner >= net::kMaxPlayers || !c.id || !c.epoch ||
          (c.origin != 255 && c.origin >= net::kMaxPlayers) || c.retained > 1 || c.script_owned > 1 || c.police > 1 ||
          !std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z) || !std::isfinite(c.engine_health) ||
          c.engine_state > 2 || !std::isfinite(c.engine_rpm) || c.engine_rpm < 0 || c.engine_rpm > 2 ||
          !std::isfinite(c.vx) || !std::isfinite(c.vy) || !std::isfinite(c.vz) ||
          !std::isfinite(c.qx) || !std::isfinite(c.qy) || !std::isfinite(c.qz) || !std::isfinite(c.qw)) return std::nullopt;
      break;
    }
    case GameMsg::EntityDelete:
      r.get(m.id);
      break;
    case GameMsg::EntityOwner:
      r.get(m.id), r.get(m.owner), r.get(m.epoch);
      if (!m.id || !m.epoch || m.owner >= net::kMaxPlayers) return std::nullopt;
      break;
    case GameMsg::EntityState: {
      auto& s = m.state;
      r.get(s.id), r.get(s.seq), r.get(s.time_ms), r.get(s.x), r.get(s.y), r.get(s.z), r.get(s.vx), r.get(s.vy);
      r.get(s.vz), r.get(s.qx), r.get(s.qy), r.get(s.qz), r.get(s.qw), r.get(s.health);
      r.get(s.weapon), r.get(s.shots), r.get(s.flags), r.get(s.ax), r.get(s.ay), r.get(s.az), r.get(s.target);
      r.get(s.vehicle), r.get(s.seat), r.get(s.epoch), r.get(s.engine_health), r.get(s.colour), r.get(s.siren), r.get(s.health_revision), r.get(s.engine_state), r.get(s.engine_rpm);
      if (!read_controls(r,s.controls)) return std::nullopt;
      if (!s.id || !s.epoch || s.seat < -1 || s.seat >= 8 || (s.target != 255 && s.target >= net::kMaxPlayers) ||
          !std::isfinite(s.ax) || !std::isfinite(s.ay) || !std::isfinite(s.az) ||
          !std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z) ||
          !std::isfinite(s.vx) || !std::isfinite(s.vy) || !std::isfinite(s.vz) ||
          !std::isfinite(s.qx) || !std::isfinite(s.qy) || !std::isfinite(s.qz) || !std::isfinite(s.qw) ||
          !std::isfinite(s.engine_health) || s.engine_state > 2 || !std::isfinite(s.engine_rpm) ||
          s.engine_rpm < 0 || s.engine_rpm > 2) return std::nullopt;
      break;
    }
    case GameMsg::Damage:
      r.get(m.damage.kind), r.get(m.damage.target), r.get(m.damage.amount), r.get(m.damage.weapon);
      if (m.damage.kind==DamageTarget::Entity) {
        auto& d=m.damage;
        r.get(d.epoch),r.get(d.serial),r.get(d.engine_amount),r.get(d.flags),r.get(d.observed_body),r.get(d.observed_engine);
        if(!std::isfinite(d.observed_engine) || d.observed_engine < -4000 || d.observed_engine>65535) return std::nullopt;
        if (!d.target || !d.epoch || !d.serial || !std::isfinite(d.engine_amount) || d.engine_amount<0 || d.engine_amount>65535 ||
            (d.flags&~Damage::kVehicleFatal) || (!d.amount && !d.engine_amount && !d.flags)) return std::nullopt;
      } else if (m.damage.kind!=DamageTarget::Player || m.damage.target>=net::kMaxPlayers || !m.damage.amount) return std::nullopt;
      break;
    default:
      return std::nullopt;
  }
  if (!r.ok() || r.remaining()) return std::nullopt;
  return m;
}

} // namespace ivc::sync
