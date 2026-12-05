#pragma once
// Networked entities (M4): script owner (always the host) vs sim owner (nearest player).
//
// Every machine holds a local copy of each networked entity:
//   - on the sim owner it is *live*: physics and AI run normally, and its state is
//     streamed out;
//   - everywhere else it is a *follower*: frozen and posed from the interpolated stream.
// The host's copy is the one story scripts see. When a client simulates the entity, the
// host's copy is a follower, frozen and placed on the synced pose, so it is correct for
// scripts even where the host has no collision streamed.
//
// The host decides sim ownership: nearest player, with hysteresis, re-evaluated twice a
// second, and reassigned immediately when an owner leaves. Migration hands the new owner
// the last synced pose; its copy wakes up from there.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "game/natives.h"
#include "net/session.h"
#include "sync/car_follower.h"
#include "sync/entity_protocol.h"
#include "sync/puppet.h"

namespace ivc::sync {

struct PlayerPos {
  std::uint8_t id;
  natives::Vector3 pos;
};

struct EntityStatus {
  std::uint32_t id;
  EntityType type;
  std::uint8_t sim_owner;
  bool spawned;
  bool live; // our copy is authoritative
  float x, y, z;
  std::uint32_t migrations;
};

class EntitySync {
 public:
  std::uint32_t send_hz = 15;
  std::uint32_t ambient_send_hz = 10; // ambient (M5b) entities stream slower: there can be dozens
  // Our local ped for a player id (us or their copy), for copies aiming at the player a mission ped shoots.
  std::function<natives::Ped(std::uint8_t)> player_ped;
  std::uint32_t interp_delay_ms = 100;
  float handover_margin_m = 25.0f; // another player must be this much closer to take over

  // --- host only ---
  // Makes an existing local entity networked (we become its sim owner). Returns its id.
  // `pinned`: the host always simulates it (mission entities, until script task
  // forwarding exists, since their AI is driven by the host's mission script).
  // `precise`: an activity's physics object (pool balls, pins, darts, the golf ball): see kPreciseBit.
  std::optional<std::uint32_t> host_register(natives::Handle handle, EntityType type, std::uint32_t model,
                                             net::Session& net, bool pinned = false, bool ambient = false,
                                             bool precise = false);
  // Ambient ids carry kAmbientBit, so every machine knows which entities are ambient (lower send rate).
  static constexpr std::uint32_t kAmbientBit = 0x800000;
  static bool is_ambient(std::uint32_t id) { return (id & kAmbientBit) != 0; }
  // Precise ids (kPreciseBit, host entities only) are the activities' physics objects. The host simulates them (they
  // are pinned) and no copy ever runs physics: the host sends at 60 Hz while one moves and its exact resting pose
  // (reliably, twice) when it stops; copies follow with velocity-aware (Hermite) blending, a shorter delay and no
  // extrapolation past the newest snapshot (a ball never overshoots a cushion), so a shot ends exactly where it
  // ended on the host. The engine's physics isn't deterministic across machines; one simulation, replayed, is.
  static constexpr std::uint32_t kPreciseBit = 0x400000;
  static bool is_precise(std::uint32_t id) { return (id & kPreciseBit) != 0 && (id & (kAmbientBit | 0xFF000000u)) == 0; }
  // Takes an entity off the network (clients delete their copies) and leaves the host with a plain,
  // live local entity (woken up if a client was simulating it). Returns its host handle (0 if none).
  natives::Handle host_release(std::uint32_t id, net::Session& net);
  // A script deleted/released one of our networked entities: remove it from the network
  // (clients delete their copies). The host's local entity is left to the script.
  void host_unregister_handle(natives::Handle handle, net::Session& net);
  // Networked id of one of the host's local entities (for blips), if it is networked.
  std::optional<std::uint32_t> id_for_handle(natives::Handle handle) const;
  // Our local copy of a networked entity (0 if unknown or not spawned yet).
  natives::Handle handle_for_id(std::uint32_t id) const;
  // A vehicle entity we follow (not simulate) whose copy has `model` and is within `radius` m of `at`: the car a remote
  // player is driving, when it is a story entity (sync/vehicle_sync adopts it rather than spawning a second one).
  std::optional<std::uint32_t> follower_vehicle_near(std::uint32_t model, const natives::Vector3& at, float radius) const;
  // The ped driver of a follower copy (null for other entities, or before it exists).
  Puppet* driver_for_id(std::uint32_t id);
  void host_delete_all(net::Session& net); // removes every networked entity everywhere
  void on_player_joined(std::uint8_t id, net::Session& net); // late joiner: resend creates/owners
  void on_player_left(std::uint8_t id);                       // its entities get reassigned next evaluation

  // --- everyone ---
  void on_message(const net::GameMessage& m, std::uint8_t my_id);
  void tick(std::uint32_t now_ms, std::uint8_t my_id, bool hosting, const std::vector<PlayerPos>& players,
            net::Session& net);
  // Session ended: clients delete their copies; the host keeps its entities as plain
  // local ones (unfrozen, live).
  void clear(bool was_host);

  std::vector<EntityStatus> status() const;

  // --- attachments (sync/attach_sync) ---
  // An attached child is moved by its parent: its own state stream is paused (not sent, not posed) until
  // it is detached, when the timeline restarts and the stream re-places it.
  void set_attached(std::uint32_t id, bool attached);
  bool is_attached(std::uint32_t id) const;

  // --- combat (M5) ---
  // Damage our player did to follower copies since the last call (copies sit on a
  // refilled health buffer, so local hits never kill them; the sim owner decides).
  std::vector<Damage> collect_hits(natives::Ped attacker);
  // Damage reported against an entity: applied only if we are its sim owner.
  void apply_damage(std::uint32_t id, std::uint16_t amount, std::uint8_t my_id);

 private:
  struct Entity {
    std::uint32_t id = 0;
    EntityType type = EntityType::Ped;
    std::uint32_t model = 0;
    std::uint8_t sim_owner = 0;
    natives::Handle handle = 0;
    bool live = false; // current mode of our local copy
    EntityInterpolator interp;
    EntityState last{}; // latest pose we know (ours if live, else latest received)
    std::uint16_t seq = 0;
    std::uint32_t last_send_ms = 0;
    std::uint32_t migrations = 0;
    bool shown_dead = false; // follower: owner reported death, we killed our copy
    bool pinned = false;     // host-only: never migrate (host always simulates)
    bool attached = false;   // attached to a parent: no stream in or out
    bool moving = false;     // precise entities: moving at the last send (a stop sends the rest pose)
    std::uint8_t rest_sends = 0;
    CarFollower car;         // vehicle followers: physics-follow (wheels roll, collisions)
    // Ped followers: driven like a partner's copy (walk/run to the stream, gun, shots, ragdoll, seat).
    std::unique_ptr<Puppet> driver;
    // Ped owner: rounds fired so far (from ammo, or the shooting flag where ammo doesn't drop).
    std::uint32_t own_weapon = 0, own_ammo = 0, own_last_shot_ms = 0;
    std::uint16_t own_shots = 0;
  };

  void apply_create(const EntityCreate& c, std::uint8_t my_id);
  void set_owner(Entity& e, std::uint8_t owner, std::uint8_t my_id);
  bool ensure_spawned(Entity& e, std::uint8_t my_id);
  void make_live(Entity& e);
  void make_follower(Entity& e);
  EntityState read_local(Entity& e, std::uint32_t now_ms);
  void read_ped_behaviour(Entity& e, EntityState& s, std::uint32_t now_ms);
  void pose_follower(Entity& e, const EntityState& s, std::uint32_t now_ms);
  void evaluate_ownership(const std::vector<PlayerPos>& players, std::uint8_t my_id, net::Session& net);
  void destroy_copy(Entity& e);

  std::map<std::uint32_t, Entity> ents_;
  std::uint32_t next_id_ = 1;
  std::uint32_t next_ambient_id_ = 0;
  std::uint32_t last_eval_ms_ = 0;
  std::vector<PlayerPos> players_; // this frame's (for the target a mission ped is shooting at)
};

} // namespace ivc::sync
