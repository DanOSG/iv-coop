#include "sync/vehicle_sync.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include "core/log.h"

namespace ivc::sync {
namespace n = natives;
namespace {

constexpr float kSnapDist = 10.0f; // m of error before a stand-in car is teleported instead of steered

std::uint8_t owner_of(std::uint32_t vehicle_id) { return static_cast<std::uint8_t>(vehicle_id >> 24); }

// Seat the local player occupies in `v`: -1 driver, 0.. passenger, or nullopt if not found.
std::optional<std::int8_t> seat_of(n::Vehicle v, n::Ped ped) {
  if (n::GetDriverOfCar(v) == ped) return static_cast<std::int8_t>(n::kDriverSeat);
  const std::uint32_t max = n::GetMaximumNumberOfPassengers(v);
  for (std::uint32_t i = 0; i < max && i < 8; ++i)
    if (n::GetCharInCarPassengerSeat(v, i) == ped) return static_cast<std::int8_t>(i);
  return std::nullopt;
}

} // namespace

std::uint32_t VehicleSync::local_id_for(n::Vehicle v, std::uint8_t my_id) {
  if (local_ids_owner_ != my_id) { // new session / new player id: ids minted earlier are void
    local_ids_.clear();
    local_ids_owner_ = my_id;
  }
  if (auto it = local_ids_.find(v); it != local_ids_.end()) return it->second;
  const std::uint32_t id = (static_cast<std::uint32_t>(my_id) << 24) | (next_counter_++ & 0xFFFFFF);
  local_ids_.emplace(v, id);
  return id;
}

std::optional<VehicleState> VehicleSync::capture_local(n::Ped me, std::uint8_t my_id, PlayerState& s,
                                                       std::uint32_t now_ms, const PuppetLookup& puppet_of) {
  s.vehicle_id = kNoVehicle;
  s.seat = n::kDriverSeat;
  if (!s.in_vehicle) {
    // Getting in (GET_CAR_CHAR_IS_USING names the car being entered): say which car and seat now, so copies of us
    // climb in at the same time. The seat is a guess: the driver's if it's free, else the first free passenger seat.
    n::Vehicle v = 0;
    n::invoke(0x1B067237, me, &v); // GET_CAR_CHAR_IS_USING
    if (!v || !n::DoesVehicleExist(v)) return std::nullopt;
    s.flags |= PlayerState::kEntering;
    if (n::GetDriverOfCar(v)) {
      const std::uint32_t max = n::GetMaximumNumberOfPassengers(v);
      for (std::uint32_t i = 0; i < max && i < 8; ++i)
        if (n::IsCarPassengerSeatFree(v, i)) {
          s.seat = static_cast<std::int8_t>(i);
          break;
        }
    }
    for (const auto& [id, r] : remotes_)
      if (r.handle == v) {
        s.vehicle_id = id;
        return std::nullopt;
      }
    s.vehicle_id = local_id_for(v, my_id);
    return std::nullopt;
  }

  const n::Vehicle v = n::StoreCarCharIsInNoSave(me);
  if (!v || !n::DoesVehicleExist(v)) return std::nullopt;
  const auto seat = seat_of(v, me);
  if (!seat) return std::nullopt;
  s.seat = *seat;

  // Riding in someone else's stand-in car: name it by their id; it's theirs to simulate.
  for (const auto& [id, r] : remotes_) {
    if (r.handle == v) {
      s.vehicle_id = id;
      return std::nullopt;
    }
  }

  // One of our cars (or a world car we're in): we own it if we drive, or if no player
  // drives and no lower-id player rides along.
  const n::Ped driver = n::GetDriverOfCar(v);
  bool own = *seat == n::kDriverSeat;
  if (!own) {
    own = !(driver && puppet_of(driver)); // a remote player is driving: theirs
    const std::uint32_t max = n::GetMaximumNumberOfPassengers(v);
    for (std::uint32_t i = 0; own && i < max && i < 8; ++i) {
      const n::Ped p = n::GetCharInCarPassengerSeat(v, i);
      if (auto pid = p ? puppet_of(p) : std::nullopt; pid && *pid < my_id) own = false;
    }
  }
  s.vehicle_id = local_id_for(v, my_id);
  if (!own) return std::nullopt;

  VehicleState out;
  out.time_ms = now_ms;
  out.seq = ++seq_;
  out.vehicle_id = s.vehicle_id;
  out.model = n::GetCarModel(v);
  const n::Vector3 p = n::GetCarCoordinates(v);
  out.x = p.x, out.y = p.y, out.z = p.z;
  const n::Vector4 q = n::GetVehicleQuaternion(v);
  out.qx = q.x, out.qy = q.y, out.qz = q.z, out.qw = q.w;
  const n::Vector3 vel = n::GetCarSpeedVector(v);
  out.vx = vel.x, out.vy = vel.y, out.vz = vel.z;
  // Signed forward speed: the game reports magnitude; the sign comes from whether we're
  // moving along or against the car's heading.
  const float h = n::GetCarHeading(v) * std::numbers::pi_v<float> / 180.0f;
  const float along = vel.x * -std::sin(h) + vel.y * std::cos(h);
  out.speed = along < 0 ? -n::GetCarSpeed(v) : n::GetCarSpeed(v);
  std::int32_t c1 = 0, c2 = 0, c3 = 0, c4 = 0;
  n::GetCarColours(v, c1, c2);
  n::GetExtraCarColours(v, c3, c4);
  out.colour[0] = static_cast<std::int8_t>(c1), out.colour[1] = static_cast<std::int8_t>(c2);
  out.colour[2] = static_cast<std::int8_t>(c3), out.colour[3] = static_cast<std::int8_t>(c4);
  out.health = static_cast<std::uint16_t>(std::min<std::uint32_t>(n::GetCarHealth(v), 0xFFFF));
  out.engine_health = n::GetEngineHealth(v);
  out.siren = n::IsCarSirenOn(v);
  return out;
}

void VehicleSync::push_remote(const net::VehicleUpdate& u) {
  if (owner_of(u.state.vehicle_id) == local_ids_owner_ && local_ids_owner_ != 0xFF) {
    // State for one of *our* ids: only happens if ownership moved to another player while
    // our id stays in use. Not handled yet (M4 migration); ignore rather than fight.
    return;
  }
  auto [it, inserted] = remotes_.try_emplace(u.state.vehicle_id);
  Remote& r = it->second;
  if (inserted) {
    r.owner = u.id;
    r.interp.delay_ms = interp_delay_ms;
  }
  r.interp.push(u.state, u.arrival_ms);
}

// Kinematic: place the car exactly on the interpolated pose every frame, and give it the
// owner's forward speed so wheels turn and the physics step carries it smoothly to the
// next frame's pose. Exact, but passes through anything local (walls, local traffic).
void VehicleSync::drive_kinematic(Remote& r, const VehicleState& t) {
  const n::Vector3 cur = n::GetCarCoordinates(r.handle);
  r.follow.error_m = std::hypot(t.x - cur.x, t.y - cur.y);
  if (r.follow.error_m > kSnapDist) ++r.follow.snaps;
  n::SetCarCoordinatesNoOffset(r.handle, {t.x, t.y, t.z});
  n::SetVehicleQuaternion(r.handle, {t.qx, t.qy, t.qz, t.qw});
  n::SetCarForwardSpeed(r.handle, t.speed);
}

void VehicleSync::drive(Remote& r, const VehicleState& t, std::uint32_t now_ms) {
  if (physics_follow) {
    r.follow.force_type = force_type;
    r.follow.drive(r.handle, {t.x, t.y, t.z, t.qx, t.qy, t.qz, t.qw, t.vx, t.vy, t.vz, t.speed}, now_ms);
  } else {
    drive_kinematic(r, t);
  }

  if (std::memcmp(r.colour, t.colour, 4) != 0) {
    n::ChangeCarColour(r.handle, t.colour[0], t.colour[1]);
    n::SetExtraCarColours(r.handle, t.colour[2], t.colour[3]);
    std::memcpy(r.colour, t.colour, 4);
  }
  if (r.siren != t.siren) {
    n::SwitchCarSiren(r.handle, t.siren != 0);
    r.siren = t.siren;
  }
  // Damage visuals follow the owner's numbers (smoke/fire); real damage sync comes later.
  if (std::abs(static_cast<int>(n::GetCarHealth(r.handle)) - t.health) > 25) n::SetCarHealth(r.handle, t.health);
  if (std::abs(n::GetEngineHealth(r.handle) - t.engine_health) > 25.0f) n::SetEngineHealth(r.handle, t.engine_health);
}

void VehicleSync::despawn(Remote& r, n::Ped me) {
  if (r.adopted) { // an entity's copy: entity sync takes it back, it isn't ours to delete
    if (release) release(r.adopted);
    r.adopted = 0, r.handle = 0;
    return;
  }
  if (r.handle && n::DoesVehicleExist(r.handle)) {
    if (me && n::IsCharInCar(me, r.handle)) {
      n::WarpCharFromCarToCoord(me, n::GetCarCoordinates(r.handle)); // never delete a car we sit in
    }
    n::DeleteCar(r.handle);
  }
  r.handle = 0;
}

void VehicleSync::update_remote(std::uint32_t now_ms, n::Ped me) {
  for (auto it = remotes_.begin(); it != remotes_.end();) {
    Remote& r = it->second;
    if (now_ms - r.interp.last_arrival_ms() > timeout_ms) {
      log::info("Vehicle 0x{:08X} (owner {}) timed out; removing stand-in", it->first, r.owner);
      despawn(r, me);
      it = remotes_.erase(it);
      continue;
    }
    if (auto t = r.interp.sample(now_ms)) {
      if (r.handle && !n::DoesVehicleExist(r.handle)) { // the game (or entity sync) removed it
        if (r.adopted && release) release(r.adopted);
        r.handle = 0, r.adopted = 0;
      }
      if (!r.handle || r.model != t->model) {
        if (r.handle) despawn(r, me);
        if (const auto a = adopt ? adopt(t->model, {t->x, t->y, t->z}) : std::nullopt) {
          r.handle = a->handle, r.adopted = a->entity_id, r.model = t->model;
          std::memset(r.colour, -1, 4);
          log::info("Vehicle 0x{:08X} (owner {}): driving story entity {}'s copy, handle {}", it->first, r.owner,
                    a->entity_id, r.handle);
        }
      }
      if (!r.handle || r.model != t->model) {
        n::RequestModel(t->model);
        if (n::HasModelLoaded(t->model)) {
          r.handle = n::CreateCar(t->model, {t->x, t->y, t->z});
          n::MarkModelAsNoLongerNeeded(t->model);
          if (r.handle) {
            r.model = t->model;
            std::memset(r.colour, -1, 4);
            n::SetCarCanBeDamaged(r.handle, true); // our hits show here and go to the owner (detect_hits)
            n::SetCarEngineOn(r.handle, true, true);
            log::info("Vehicle 0x{:08X} (owner {}): stand-in spawned, handle {} model 0x{:08X}", it->first, r.owner,
                      r.handle, t->model);
          }
        }
      }
      if (r.handle) {
        if (!r.adopted) detect_hits(it->first, r, me);
        drive(r, *t, now_ms);
        r.health_seen = n::GetCarHealth(r.handle);
      }
    }
    ++it;
  }
}

namespace {
constexpr std::uint32_t kTyres[] = {0, 1, 4, 5}; // wheels every car has (as sync/vehicle_props)
std::uint8_t read_tyres(n::Vehicle v) {
  std::uint8_t m = 0;
  for (const std::uint32_t t : kTyres)
    if (n::invoke<bool>(0x1DF623F9, v, t)) m |= static_cast<std::uint8_t>(1u << t); // IS_CAR_TYRE_BURST
  return m;
}
std::uint8_t read_windows(n::Vehicle v) {
  std::uint8_t m = 0;
  for (std::uint32_t i = 0; i < 4; ++i)
    if (!n::invoke<bool>(0x1D0B131A, v, i)) m |= static_cast<std::uint8_t>(1u << i); // IS_VEH_WINDOW_INTACT
  return m;
}
void apply_breaks(n::Vehicle v, std::uint8_t tyres, std::uint8_t windows) {
  for (const std::uint32_t t : kTyres)
    if ((tyres >> t) & 1u) n::invoke(0x690D344F, v, t); // BURST_CAR_TYRE
  for (std::uint32_t i = 0; i < 4; ++i)
    if ((windows >> i) & 1u) n::invoke(0x2CDF628C, v, static_cast<std::int32_t>(i)); // SMASH_CAR_WINDOW
}
} // namespace

void VehicleSync::detect_hits(std::uint32_t id, Remote& r, n::Ped me) {
  if (!me || !n::HasCarBeenDamagedByChar(r.handle, me)) return;
  n::ClearCarLastDamageEntity(r.handle);
  const std::uint8_t tyres = read_tyres(r.handle) & ~r.tyres, windows = read_windows(r.handle) & ~r.windows;
  // Health: gunfire only. Our own car bumping theirs damages the real one on the owner's machine already.
  std::uint32_t lost = 0;
  const std::uint32_t health = n::GetCarHealth(r.handle);
  const n::Vehicle mine = n::IsCharInAnyCar(me) ? n::StoreCarCharIsInNoSave(me) : 0;
  const bool ramming = mine && [&] {
    const n::Vector3 a = n::GetCarCoordinates(mine), b = n::GetCarCoordinates(r.handle);
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) < 7.0f;
  }();
  if (!ramming && r.health_seen > health) lost = r.health_seen - health;
  if (!tyres && !windows && !lost) return;
  r.tyres |= tyres, r.windows |= windows;
  std::vector<std::uint8_t> p(10);
  p[0] = kHitMsg;
  std::memcpy(&p[2], &id, 4);
  p[6] = tyres, p[7] = windows;
  const auto l = static_cast<std::uint16_t>(std::min<std::uint32_t>(lost, 0xFFFF));
  std::memcpy(&p[8], &l, 2);
  hits_.push_back(std::move(p));
}

void VehicleSync::on_hit(const net::GameMessage& m) {
  if (m.data.size() < 10) return;
  std::uint32_t id = 0;
  std::uint16_t lost = 0;
  std::memcpy(&id, &m.data[2], 4);
  std::memcpy(&lost, &m.data[8], 2);
  lost = std::min<std::uint16_t>(lost, 1000); // a car's full health, whatever a packet says
  const std::uint8_t tyres = m.data[6], windows = m.data[7];
  if (auto it = remotes_.find(id); it != remotes_.end()) { // someone else's car: our stand-in shows it too
    Remote& r = it->second;
    r.tyres |= tyres, r.windows |= windows;
    if (r.handle && n::DoesVehicleExist(r.handle)) apply_breaks(r.handle, tyres, windows);
    return;
  }
  for (const auto& [v, local] : local_ids_) { // ours: the real car takes it
    if (local != id || !n::DoesVehicleExist(v)) continue;
    apply_breaks(v, tyres, windows);
    if (lost) {
      const std::uint32_t h = n::GetCarHealth(v);
      n::SetCarHealth(v, h > lost ? h - lost : 1);
    }
    log::info("Vehicle 0x{:08X}: hit by player #{} (tyres 0x{:X}, windows 0x{:X}, -{} health)", id, m.from, tyres,
              windows, lost);
    return;
  }
}

n::Vehicle VehicleSync::handle_for(std::uint32_t vehicle_id) const {
  if (vehicle_id == kNoVehicle) return 0;
  if (auto it = remotes_.find(vehicle_id); it != remotes_.end()) return it->second.handle;
  for (const auto& [handle, id] : local_ids_)
    if (id == vehicle_id) return n::DoesVehicleExist(handle) ? handle : 0;
  return 0;
}

void VehicleSync::drop_owner(std::uint8_t player_id) {
  for (auto it = remotes_.begin(); it != remotes_.end();) {
    if (it->second.owner == player_id) {
      despawn(it->second, 0);
      it = remotes_.erase(it);
    } else {
      ++it;
    }
  }
}

void VehicleSync::clear() {
  for (auto& [id, r] : remotes_) despawn(r, 0);
  remotes_.clear();
  local_ids_.clear();
  local_ids_owner_ = 0xFF;
}

std::vector<RemoteVehicleStatus> VehicleSync::status() const {
  std::vector<RemoteVehicleStatus> out;
  for (const auto& [id, r] : remotes_)
    out.push_back({id, r.owner, r.handle != 0, r.follow.error_m, r.follow.snaps, r.follow.gain(), r.follow.blocked(), r.follow.steer()});
  return out;
}

} // namespace ivc::sync
