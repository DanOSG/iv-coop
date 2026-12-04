#pragma once
// Vehicle replication (M3). Ownership rule: a vehicle's simulation is owned by the player
// driving it; with no player driving (e.g. a story character drives), by the lowest-id
// player inside. The owner sends VehicleState; everyone else shows a stand-in car driven
// kinematically from the interpolated state.
//
// Vehicle network ids are assigned by the owner: (owner player id << 24) | counter.
// A remote player's PlayerState names the vehicle id and seat they occupy, which may be
// one of *our* cars (e.g. riding as our passenger) or a remote stand-in.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <span>
#include <vector>

#include "game/natives.h"
#include "net/session.h"
#include "sync/player_state.h"
#include "sync/car_follower.h"
#include "sync/vehicle_state.h"

namespace ivc::sync {

struct RemoteVehicleStatus {
  std::uint32_t vehicle_id;
  std::uint8_t owner;
  bool spawned;
  float error_m;
  std::uint32_t snaps;
  float gain; // physics-follow: learned velocity change per requested m/s (1 = impulse)
  bool blocked;
  float steer;
};

class VehicleSync {
 public:
  std::uint32_t interp_delay_ms = 100;
  std::uint32_t timeout_ms = 3000; // drop a remote car this long after its last update
  // Physics-follow: stand-ins stay physical (react to traffic/walls) and are steered with
  // APPLY_FORCE_TO_CAR. Off = kinematic (placed exactly on the pose every frame).
  bool physics_follow = true;
  std::uint32_t force_type = 1;

  // A remote player's car that is a networked story entity here already (a mission car the host drives) is driven as
  // that copy instead of a second car spawned under it (issue #4). `adopt` finds such a copy (handle and entity id)
  // for a model at a position; `release` hands it back to entity sync when the player leaves it. Supplied by the
  // player sync; unset = always spawn a stand-in.
  struct Adopted {
    natives::Vehicle handle;
    std::uint32_t entity_id;
  };
  std::function<std::optional<Adopted>(std::uint32_t model, const natives::Vector3& at)> adopt;
  std::function<void(std::uint32_t entity_id)> release;

  // Returns the player id whose puppet is `ped`, if any (supplied by the player sync).
  using PuppetLookup = std::function<std::optional<std::uint8_t>(natives::Ped)>;

  // Fills `s.vehicle_id/seat` for the local player and, if we own that vehicle, returns
  // its state to send. Game thread, script context.
  std::optional<VehicleState> capture_local(natives::Ped me, std::uint8_t my_id, PlayerState& s,
                                            std::uint32_t now_ms, const PuppetLookup& puppet_of);

  void push_remote(const net::VehicleUpdate& u);
  // Spawns/drives/removes stand-in cars. Call once per frame after push_remote.
  void update_remote(std::uint32_t now_ms, natives::Ped me);

  // Hits on partners' cars (issue #5). Stand-ins can be damaged here, and what our own player does to one (burst tyres,
  // smashed windows, and health lost to gunfire rather than a crash) is reported to everyone: the owner applies it to
  // the real car, the others to their stand-ins. Each machine reports only its own player's hits, so nothing counts
  // twice. Message (type 81): [type][sender][vehicle id u32][tyres u8][windows u8][health lost u16].
  static constexpr std::uint8_t kHitMsg = 81;
  static bool is_hit_msg(std::span<const std::uint8_t> d) { return !d.empty() && d[0] == kHitMsg; }
  // Game thread, after update_remote: the hits our player made this frame, ready to send.
  std::vector<std::vector<std::uint8_t>> take_hits() { return std::exchange(hits_, {}); }
  void on_hit(const net::GameMessage& m);

  // Local handle for a vehicle id (ours or a remote stand-in), or 0 if not (yet) present.
  natives::Vehicle handle_for(std::uint32_t vehicle_id) const;

  void drop_owner(std::uint8_t player_id); // owner left the session
  void clear();                            // session ended

  std::vector<RemoteVehicleStatus> status() const;

 private:
  struct Remote {
    std::uint8_t owner = 0;
    VehicleInterpolator interp;
    natives::Vehicle handle = 0;
    std::uint32_t model = 0;
    std::int8_t colour[4] = {-1, -1, -1, -1};
    std::uint8_t siren = 0;
    CarFollower follow; // also holds error_m/snaps in kinematic mode
    std::uint32_t adopted = 0; // the entity whose copy `handle` is (see adopt), 0 for our own stand-in
    std::uint8_t tyres = 0, windows = 0; // burst / smashed as we last knew it (reported or received)
    std::uint32_t health_seen = 0;       // the stand-in's health after last frame's update
  };

  void detect_hits(std::uint32_t id, Remote& r, natives::Ped me);

  std::uint32_t local_id_for(natives::Vehicle v, std::uint8_t my_id);
  void drive(Remote& r, const VehicleState& t, std::uint32_t now_ms);
  void drive_kinematic(Remote& r, const VehicleState& t);
  void despawn(Remote& r, natives::Ped me);

  std::map<natives::Vehicle, std::uint32_t> local_ids_; // our cars -> network id
  std::uint8_t local_ids_owner_ = 0xFF;                 // player id the ids were minted under
  std::uint32_t next_counter_ = 1;
  std::map<std::uint32_t, Remote> remotes_;
  std::uint16_t seq_ = 0;
  std::vector<std::vector<std::uint8_t>> hits_;
};

} // namespace ivc::sync
