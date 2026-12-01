#include "sync/entity_sync.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/log.h"
#include "game/vehicle_engine.h"
#include "sync/police_sync.h"
#include "sync/local_player.h"

namespace ivc::sync {
namespace n = natives;
namespace {

constexpr std::uint32_t kEvalIntervalMs = 500;
constexpr std::uint32_t kPedBuffer = 2000;   // follower ped health buffer

bool locally_driven(n::Vehicle car) {
  if (!car) return false; // caller has already checked that this vehicle exists
  const auto driver=n::GetDriverOfCar(car);
  return driver && (driver==n::GetPlayerChar(n::GetPlayerId()) || driver==capture_ped());
}
void evict_players(n::Vehicle car) {
  const auto pos = n::GetCarCoordinates(car);
  auto out = [&](n::Ped ped, int slot) {
    if (!ped || !n::DoesCharExist(ped)) return;
    if (ped!=capture_ped() && !n::invoke<bool>(0x37C85316 /* IS_THIS_PED_A_PLAYER */, ped)) return;
    auto at = n::GetOffsetFromCharInWorldCoords(ped, {3.0f + 0.4f * slot, 1.0f, 0.5f});
    float ground = pos.z;
    n::invoke(0x6D902EE3 /* GET_GROUND_Z_FOR_3D_COORD */, at.x, at.y, at.z + 2.0f, &ground);
    if (std::fabs(ground - at.z) < 3.0f) at.z = ground + 0.5f;
    n::WarpCharFromCarToCoord(ped, at);
    log::info("DPatch: safely unseated player ped {} before deleting car {}", ped, car);
  };
  out(n::GetDriverOfCar(car), 0);
  const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
  for (std::uint32_t i = 0; i < count; ++i) out(n::GetCharInCarPassengerSeat(car, i), static_cast<int>(i + 1));
}

bool exists(EntityType t, n::Handle h) {
  if (!h) return false;
  switch (t) {
    case EntityType::Ped: return n::DoesCharExist(h);
    case EntityType::Vehicle: return n::DoesVehicleExist(h);
    default: return n::DoesObjectExist(h);
  }
}

const char* type_name(EntityType t) {
  return t == EntityType::Ped ? "ped" : t == EntityType::Vehicle ? "vehicle" : "object";
}

constexpr std::uint32_t kGetCurrentCharWeapon = 0x5AB8289F, kIsCharShooting = 0x324D1594,
                        kIsPedInCombat = 0x020106D6, kIsCharDucking = 0x495D6021, kIsCharOnFire = 0x358E21C5,
                        kGetMaxPassengers = 0x554014F1, kGetCharInPassengerSeat = 0x5E756B51;

float dist(const EntityState& s, const n::Vector3& p) { return std::hypot(s.x - p.x, s.y - p.y, s.z - p.z); }

} // namespace

// ---------------------------------------------------------------- host API

std::optional<std::uint32_t> EntitySync::host_register(n::Handle handle, EntityType type, std::uint32_t model,
                                                       net::Session& net, bool pinned, bool ambient, bool precise) {
  if (!exists(type, handle)) return std::nullopt;
  if (auto existing = id_for_handle(handle, type)) {
    if (pinned && !ents_.at(*existing).pinned) {
      auto& entity = ents_.at(*existing);
      restore_native_health(entity);
      entity.pinned = true;
      net.send_game(encode_create(describe(entity)), true);
    }
    return existing;
  }
  // Host-minted (top byte 0 = host); ambient ids live in the upper half of the 24 bits.
  const std::uint32_t id = ambient ? (kAmbientBit | (next_ambient_id_++ & (kAmbientBit - 1)))
                                    : ((next_id_++ & (kPreciseBit - 1)) | (precise ? kPreciseBit : 0));
  Entity& e = ents_[id];
  if (ambient) e.interp.delay_ms = interp_delay_ms + 50; // slower stream: a deeper jitter buffer
  e.id = id, e.type = type, e.model = model, e.sim_owner = net::kHostId, e.handle = handle, e.live = true;
  e.pinned = pinned;
  if (type == EntityType::Ped) {
    std::uint32_t ped_type = 0;
    n::invoke(0x18F477E1 /* GET_PED_TYPE */, handle, &ped_type);
    e.police = ped_type == 6;
  }
  e.last = read_local(e, net::steady_ms());
  e.logical_health = e.last.health;
  if (type == EntityType::Ped && ambient && !pinned && e.logical_health) {
    // Real authority HP is separate from the native collision buffer. Mirrored
    // remote cars/bullets must NOT subtract HP again after the client's report.
    e.buffered_health = true;
    n::SetCharMaxHealth(handle, kPedBuffer);
    n::SetCharHealth(handle, kPedBuffer);
  }
  // Pin ambient handles against the engine's local population garbage collector;
  // host_release returns them to population ownership on leaving the shared zone.
  if (ambient && type == EntityType::Vehicle) n::invoke(0x210A33B2 /* SET_CAR_AS_MISSION_CAR */, handle);
  if (ambient && type == EntityType::Ped) n::invoke(0x60EC0540 /* SET_CHAR_AS_MISSION_CHAR */, handle);

  net.send_game(encode_create(describe(e)), true);
  log::info("Entity {} registered: {} model 0x{:08X} handle {}", id, type_name(type), model,
            handle);
  return id;
}

EntityCreate EntitySync::describe(const Entity& e) const {
  EntityCreate c;
  c.id = e.id, c.type = e.type, c.model = e.model, c.sim_owner = e.sim_owner;
  c.x = e.last.x, c.y = e.last.y, c.z = e.last.z;
  c.qx = e.last.qx, c.qy = e.last.qy, c.qz = e.last.qz, c.qw = e.last.qw;
  c.epoch = e.epoch, c.registration_token = e.registration_token, c.origin = e.origin, c.retained = e.retained;
  c.health = e.last.health, c.engine_health = e.last.engine_health, c.colour = e.last.colour, c.siren = e.last.siren;
  c.engine_state = e.last.engine_state, c.engine_rpm = e.last.engine_rpm;
  c.vx = e.last.vx, c.vy = e.last.vy, c.vz = e.last.vz;
  c.script_owned = e.pinned, c.police = e.police;
  c.health_revision = e.health_revision;
  return c;
}

std::optional<std::uint32_t> EntitySync::register_vehicle(n::Vehicle car, std::uint8_t my_id, bool hosting, net::Session& net) {
  if (!car || !n::DoesVehicleExist(car)) return std::nullopt;
  if (auto id = id_for_handle(car, EntityType::Vehicle)) {
    if (hosting) host_retain_vehicle(*id);
    return id;
  }
  const std::uint32_t model = n::GetCarModel(car);
  if (hosting) {
    if (auto id = host_register(car, EntityType::Vehicle, model, net)) {
      host_retain_vehicle(*id);
      return id;
    }
    return std::nullopt;
  }
  // Retry the same token once/second: the host may not have had our player pose
  // when the first proposal arrived. Retries never allocate a second network id.
  const auto now = net::steady_ms();
  std::uint32_t token = 0;
  for (auto& [t, p] : pending_vehicles_) {
    if (p.handle != car || p.model != model) continue;
    if (now - p.sent_ms < 1000) return std::nullopt;
    token = t, p.sent_ms = now;
    break;
  }
  if (!token) {
    if (pending_vehicles_.size() >= 16) return std::nullopt;
    token = ++next_vehicle_token_;
    pending_vehicles_.emplace(token, PendingVehicle{car, model, now});
  }
  Entity temp;
  temp.id = token, temp.type = EntityType::Vehicle, temp.model = model, temp.handle = car;
  temp.sim_owner = my_id, temp.origin = my_id, temp.registration_token = token, temp.retained = true;
  temp.last = read_local(temp, net::steady_ms());
  auto data = encode_create(describe(temp));
  data[0] = static_cast<std::uint8_t>(GameMsg::VehicleRegister);
  net.send_game(std::move(data), true);
  log::info("DPatch: nominate vehicle token {} handle {} model 0x{:08X}", token, car, model);
  return std::nullopt;
}

void EntitySync::receive_vehicle_registration(const net::GameMessage& m, net::Session& net) {
  if (m.from == net::kHostId || m.from >= net::kMaxPlayers) return;
  auto data = m.data;
  data[0] = static_cast<std::uint8_t>(GameMsg::EntityCreate);
  const auto decoded = decode_entity_msg(data);
  if (!decoded) return;
  const auto& c = decoded->create;
  if (c.type != EntityType::Vehicle || !c.registration_token || c.id != c.registration_token ||
      !n::IsModelInCdimage(c.model) || !n::invoke<bool>(0x62BC0AEE /* IS_THIS_MODEL_A_VEHICLE */, c.model)) return;
  const auto key = std::make_pair(m.from, c.registration_token);
  if (const auto known = registered_tokens_.find(key); known != registered_tokens_.end()) {
    if (const auto e = ents_.find(known->second); e != ents_.end()) net.send_game(encode_create(describe(e->second)), true);
    return;
  }
  // A proposal must be close to the sender's last authenticated player stream.
  bool near = false;
  for (const auto& p : players_)
    if (p.id == m.from && std::hypot(c.x - p.pos.x, c.y - p.pos.y, c.z - p.pos.z) < 40.0f) near = true;
  std::size_t count = 0;
  for (const auto& [id, e] : ents_) count += e.origin == m.from && e.retained;
  if (!near || count >= 32 || ents_.size() >= 512 || registered_tokens_.size() >= 2048) return;
  const std::uint32_t id = next_id_++ & (kPreciseBit - 1);
  EntityCreate accepted = c;
  accepted.id = id, accepted.origin = m.from, accepted.sim_owner = m.from;
  accepted.epoch = 1, accepted.retained = 1;
  apply_create(accepted, net::kHostId);
  registered_tokens_[key] = id;
  net.send_game(encode_create(accepted), true);
  log::info("DPatch: registered client #{} vehicle token {} as entity {}", m.from, c.registration_token, id);
}

bool EntitySync::retained_entity(std::uint32_t id) const {
  const auto it = ents_.find(id);
  return it != ents_.end() && it->second.retained;
}

bool EntitySync::retained_vehicle(std::uint32_t id) const {
  const auto it = ents_.find(id);
  return it != ents_.end() && it->second.type == EntityType::Vehicle && it->second.retained;
}

std::optional<std::uint8_t> EntitySync::owner_of(std::uint32_t id) const {
  const auto it = ents_.find(id);
  return it == ents_.end() ? std::nullopt : std::optional{it->second.sim_owner};
}

void EntitySync::host_retain_vehicle(std::uint32_t id) {
  if (auto it = ents_.find(id); it != ents_.end() && it->second.type == EntityType::Vehicle) {
    it->second.retained = true;
    it->second.last_use_ms = net::steady_ms();
    if (it->second.handle && n::DoesVehicleExist(it->second.handle))
      n::invoke(0x210A33B2 /* SET_CAR_AS_MISSION_CAR */, it->second.handle);
    for (auto& [ped_id, e] : ents_) {
      if (e.type == EntityType::Ped && e.last.vehicle == id) {
        e.retained = true;
        e.last_use_ms = net::steady_ms();
      }
    }
  }
}

bool EntitySync::host_vehicle_owner(std::uint32_t id, std::uint8_t owner, net::Session& net) {
  const auto it = ents_.find(id);
  if (it == ents_.end() || it->second.type != EntityType::Vehicle || owner >= net::kMaxPlayers) return false;
  auto& e = it->second;
  host_retain_vehicle(id);
  if (e.sim_owner != owner) {
    // A reliable create/update contains the handoff pose AND the new epoch. Unlike
    // a restamped EntityState it is explicitly authenticated as a host decision.
    set_owner(e, owner, net::kHostId, e.epoch + 1);
    net.send_game(encode_create(describe(e)), true);
  }
  return true;
}

n::Handle EntitySync::host_release(std::uint32_t id, net::Session& net) {
  const auto it = ents_.find(id);
  if (it == ents_.end()) return 0;
  Entity& e = it->second;
  if (e.retained || e.pinned) return 0;
  const n::Handle h = exists(e.type, e.handle) ? e.handle : 0;
  retired_.insert(id);
  net.send_game(encode_delete(id), true);
  if (h && !e.live) make_live(e); // the sim owner's copies go away; ours takes over from the last pose
  restore_native_health(e);
  e.driver.reset();
  ents_.erase(it);
  return h;
}

void EntitySync::host_delete_all(net::Session& net) {
  for (auto& [id, e] : ents_) {
    net.send_game(encode_delete(id), true);
    destroy_copy(e);
  }
  log::info("Deleted {} networked entities", ents_.size());
  ents_.clear();
}

void EntitySync::host_unregister_handle(n::Handle handle, net::Session& net) {
  for (auto it = ents_.begin(); it != ents_.end(); ++it) {
    if (it->second.handle == handle) {
      if (it->second.retained && it->second.type == EntityType::Vehicle) {
        it->second.pinned = false;
        return; // a story release must not delete the partners' shared car
      }
      retired_.insert(it->first);
      net.send_game(encode_delete(it->first), true);
      log::info("Entity {} unregistered (script released handle {})", it->first, handle);
      restore_native_health(it->second);
      ents_.erase(it); // the host's local entity stays with the script that owns it
      return;
    }
  }
}

std::optional<std::uint32_t> EntitySync::id_for_handle(n::Handle handle, std::optional<EntityType> type) const {
  for (const auto& [id, e] : ents_)
    if (e.handle == handle && (!type || e.type == *type)) return id;
  return std::nullopt;
}

n::Handle EntitySync::handle_for_id(std::uint32_t id) const {
  const auto it = ents_.find(id);
  return it != ents_.end() && exists(it->second.type, it->second.handle) ? it->second.handle : 0;
}

n::Vehicle EntitySync::vehicle_handle(std::uint32_t id) const {
  const auto it = ents_.find(id);
  return it != ents_.end() && it->second.type == EntityType::Vehicle && n::DoesVehicleExist(it->second.handle)
      ? it->second.handle : 0;
}

Puppet* EntitySync::driver_for_id(std::uint32_t id) {
  const auto it = ents_.find(id);
  return it != ents_.end() && !it->second.live ? it->second.driver.get() : nullptr;
}

void EntitySync::on_player_joined(std::uint8_t player, net::Session& net) {
  // Broadcast is fine: creates are idempotent on clients that already have the entity.
  for (const auto& [id, e] : ents_) {
    net.send_game(encode_create(describe(e)), true);
  }
  if (!ents_.empty()) log::info("Sent {} entities to late joiner #{}", ents_.size(), player);
}

void EntitySync::set_attached(std::uint32_t id, bool attached) {
  const auto it = ents_.find(id);
  if (it == ents_.end()) return;
  Entity& e = it->second;
  const bool was = e.attached;
  e.attached = attached;
  if (was && !attached) {
    e.interp.clear(); // the stream re-places it from its next state
    e.last_send_ms = 0;
  }
  // A frozen follower object would not travel with its parent.
  if (e.type == EntityType::Object && !e.live && exists(e.type, e.handle)) n::FreezeObjectPosition(e.handle, !attached);
}

void EntitySync::on_player_left(std::uint8_t player) {
  hit_serials_.forget(player);
  // Their entities keep their last pose; evaluate_ownership() reassigns them on the next
  // pass because the owner is no longer among the players.
  for (auto it = registered_tokens_.begin(); it != registered_tokens_.end();)
    if (it->first.first == player) it = registered_tokens_.erase(it); else ++it;
  last_eval_ms_ = 0;
}

// ---------------------------------------------------------------- messages

void EntitySync::apply_create(const EntityCreate& c, std::uint8_t my_id) {
  if (retired_.contains(c.id)) return;
  auto [it, inserted] = ents_.try_emplace(c.id);
  Entity& e = it->second;
  if (!inserted && (e.type != c.type || e.model != c.model)) return;
  e.retained = e.retained || c.retained != 0;
  e.pinned = e.pinned || c.script_owned != 0;
  e.police = c.police != 0;
  if (inserted || c.epoch > e.epoch) {
    e.last.id = c.id, e.last.x = c.x, e.last.y = c.y, e.last.z = c.z;
    e.last.qx = c.qx, e.last.qy = c.qy, e.last.qz = c.qz, e.last.qw = c.qw;
    e.last.health = c.health, e.last.engine_health = c.engine_health, e.last.colour = c.colour, e.last.siren = c.siren;
    e.last.engine_state = c.engine_state, e.last.engine_rpm = c.engine_rpm;
    e.health_revision = e.last.health_revision = c.health_revision;
    e.logical_health = c.health;
    e.last.epoch = c.epoch;
    e.last.vx = c.vx, e.last.vy = c.vy, e.last.vz = c.vz;
  }
  if (inserted) {
    e.id = c.id, e.type = c.type, e.model = c.model, e.sim_owner = c.sim_owner, e.epoch = c.epoch;
    e.registration_token = c.registration_token, e.origin = c.origin;
    e.interp.delay_ms = is_precise(c.id) ? std::max<std::uint32_t>(interp_delay_ms / 2, 40)
                                         : interp_delay_ms + (is_ambient(c.id) ? 50 : 0);
    if (is_precise(c.id)) e.interp.max_extrapolate_ms = 0;
    // Bind the originating client's real car before any spawn pass can create a duplicate.
    if (c.origin == my_id && c.registration_token) {
      if (const auto p = pending_vehicles_.find(c.registration_token); p != pending_vehicles_.end()) {
        if (p->second.model == c.model && n::DoesVehicleExist(p->second.handle) &&
            n::GetCarModel(p->second.handle) == c.model) {
          e.handle = p->second.handle;
          e.live = c.sim_owner == my_id;
          log::info("DPatch: adopted vehicle token {} handle {} as entity {}", c.registration_token, e.handle, c.id);
        }
        pending_vehicles_.erase(p);
      }
    }
    log::info("Entity {} created by host ({} model 0x{:08X}), sim owner #{} epoch {}", c.id,
              type_name(c.type), c.model, c.sim_owner, c.epoch);
  } else {
    set_owner(e, c.sim_owner, my_id, c.epoch);
  }
}

void EntitySync::on_message(const net::GameMessage& m, std::uint8_t my_id, bool hosting, net::Session& net) {
  if (!m.data.empty() && m.data[0] == kNpcHitMessage) {
    if (hosting) receive_npc_hit(m, net);
    return;
  }
  if (!m.data.empty() && m.data[0] == static_cast<std::uint8_t>(GameMsg::VehicleRegister)) {
    if (hosting) receive_vehicle_registration(m, net);
    return;
  }
  const auto msg = decode_entity_msg(m.data);
  if (!msg) return;
  switch (msg->type) {
    case GameMsg::EntityCreate:
      if (m.from == net::kHostId) apply_create(msg->create, my_id);
      break;
    case GameMsg::EntityDelete:
      if (m.from == net::kHostId) {
        retired_.insert(msg->id);
        if (auto it = ents_.find(msg->id); it != ents_.end()) {
          destroy_copy(it->second);
          ents_.erase(it);
        }
      }
      break;
    case GameMsg::EntityOwner:
      if (m.from == net::kHostId) {
        if (auto it = ents_.find(msg->id); it != ents_.end()) set_owner(it->second, msg->owner, my_id, msg->epoch);
      }
      break;
    case GameMsg::EntityState:
      if (auto it = ents_.find(msg->state.id); it != ents_.end()) {
        Entity& e = it->second;
        // Only the current sim owner's stream counts (late packets from a previous owner
        // after a migration are dropped).
        if (m.from == e.sim_owner && msg->state.epoch == e.epoch && e.sim_owner != my_id && !e.attached) {
          if (e.received_state && static_cast<std::int16_t>(msg->state.seq - e.last.seq) <= 0) break;
          auto state = msg->state;
          if (state.health_revision != e.health_revision && !serial_newer(state.health_revision, e.health_revision)) {
            state.health = e.last.health;
            state.health_revision = e.health_revision;
          }
          e.received_state = true;
          e.health_revision = state.health_revision;
          e.interp.push(state, m.arrival_ms);
          e.last = state;
        }
      }
      break;
  }
}

// ---------------------------------------------------------------- ownership

void EntitySync::set_owner(Entity& e, std::uint8_t owner, std::uint8_t my_id, std::uint32_t epoch) {
  if (epoch <= e.epoch) return;
  log::info("Entity {}: sim owner #{} -> #{}, epoch {} -> {}", e.id, e.sim_owner, owner, e.epoch, epoch);
  e.sim_owner = owner, e.epoch = epoch;
  e.last.epoch = epoch;
  e.last_send_ms = 0, e.seq = 0;
  e.received_state = false;
  ++e.migrations;
  e.interp.clear(); // new owner, new timeline
  if (!exists(e.type, e.handle)) return; // mode is applied when it spawns
  if (owner == my_id)
    make_live(e);
  else
    make_follower(e);
}

void EntitySync::evaluate_ownership(const std::vector<PlayerPos>& players, std::uint8_t my_id, net::Session& net) {
  if (players.empty()) return;
  for (auto& [id, e] : ents_) {
    // NPC-driven cars share the host's AI authority; human claims outrank it.
    // EMPTY retained cars may use the nearby peer's physics: the host may be
    // kilometres away, with no collision/road streaming loaded at their position.
    if (e.type == EntityType::Vehicle) {
      if (const auto driver = vehicle_driver ? vehicle_driver(id) : std::nullopt) {
        host_vehicle_owner(id, *driver, net);
        continue;
      }
      const auto driver = exists(e.type, e.handle) ? n::GetDriverOfCar(e.handle) : 0;
      bool npc_driver = driver && n::DoesCharExist(driver) &&
          !n::invoke<bool>(0x37C85316 /* IS_THIS_PED_A_PLAYER */, driver);
      if (npc_driver && player_ped) for (std::uint8_t p = 0; p < net::kMaxPlayers; ++p)
        if (player_ped(p) == driver) { npc_driver = false; break; }
      if (npc_driver || e.pinned) {
        if (e.sim_owner != net::kHostId) host_vehicle_owner(id, net::kHostId, net);
        continue;
      }
    }
    if (e.type == EntityType::Ped) {
      if (e.sim_owner != net::kHostId) {
        set_owner(e, net::kHostId, my_id, e.epoch + 1);
        net.send_game(encode_create(describe(e)), true);
      }
      continue;
    }
    // Ambient AI remains host-authoritative in DPatch 2. Nearest-player migration
    // recreates AI tasks and can split a driver from its car during a handoff.
    if (is_ambient(id) && !e.retained) continue;
    if (e.pinned) {
      if (e.type == EntityType::Vehicle && e.sim_owner != net::kHostId)
        host_vehicle_owner(id, net::kHostId, net); // no player driver: the mission controls it again
      continue;
    }
    if (e.type == EntityType::Ped && e.last.vehicle && ents_.contains(e.last.vehicle)) continue;
    const PlayerPos* nearest = nullptr;
    float d_near = std::numeric_limits<float>::max();
    float d_cur = std::numeric_limits<float>::max();
    for (const auto& p : players) {
      const float d = dist(e.last, p.pos);
      if (d < d_near) d_near = d, nearest = &p;
      if (p.id == e.sim_owner) d_cur = d;
    }
    const bool owner_present = d_cur != std::numeric_limits<float>::max();
    std::uint8_t next = e.sim_owner;
    if (!owner_present)
      next = nearest->id; // owner left: hand it to whoever is nearest, now
    else if (nearest->id != e.sim_owner && d_near + handover_margin_m < d_cur)
      next = nearest->id; // clearly closer: migrate
    if (next != e.sim_owner) {
      set_owner(e, next, my_id, e.epoch + 1);
      net.send_game(encode_create(describe(e)), true);
    }
  }
}

// ---------------------------------------------------------------- local copies

bool EntitySync::ensure_spawned(Entity& e, std::uint8_t my_id) {
  if (exists(e.type, e.handle)) return true;
  if (e.handle) {
    log::warn("Entity {}: local copy {} vanished; respawning", e.id, e.handle);
    e.handle = 0;
  }
  n::RequestModel(e.model);
  if (!n::HasModelLoaded(e.model)) return false;
  const n::Vector3 at{e.last.x, e.last.y, e.last.z};
  e.handle = e.type == EntityType::Ped       ? n::CreateChar(e.police ? 6 : n::kPedTypeCivMale, e.model, at)
             : e.type == EntityType::Vehicle ? n::CreateCar(e.model, at)
                                             : n::CreateObjectNoOffset(e.model, at);
  n::MarkModelAsNoLongerNeeded(e.model);
  if (!e.handle) return false;
  if (e.type == EntityType::Vehicle) n::SetVehicleQuaternion(e.handle, {e.last.qx, e.last.qy, e.last.qz, e.last.qw});
  else if (e.type == EntityType::Object) n::SetObjectQuaternion(e.handle, {e.last.qx, e.last.qy, e.last.qz, e.last.qw});
  else n::SetCharHeading(e.handle, e.last.heading());
  if (e.sim_owner == my_id)
    make_live(e);
  else
    make_follower(e);
  log::info("Entity {}: local copy spawned (handle {}), {}", e.id, e.handle, e.live ? "live" : "follower");
  return true;
}

bool EntitySync::released_player_copy(n::Ped ped) const {
  // Only a REMOTE representation whose owner already released every seat.
  // Never move the real local human merely because their ledger is catching up.
  if (!ped || !player_ped || !player_has_seat || ped == n::GetPlayerChar(n::GetPlayerId())) return false;
  for (std::uint8_t p = 0; p < net::kMaxPlayers; ++p)
    if (player_ped(p) == ped) return !player_has_seat(p);
  return false;
}

bool EntitySync::protected_occupant(n::Ped ped) const {
  if (!ped || !n::DoesCharExist(ped) || released_player_copy(ped)) return false;
  if (n::invoke<bool>(0x37C85316 /* IS_THIS_PED_A_PLAYER */, ped)) return true;
  if (player_ped)
    for (std::uint8_t p = 0; p < 8; ++p) if (player_ped(p) == ped) return true;
  if (const auto id = id_for_handle(ped, EntityType::Ped))
    return ents_.at(*id).pinned || !is_ambient(*id);
  return n::invoke<bool>(0x05801768 /* IS_PED_A_MISSION_PED */, ped);
}

n::Ped EntitySync::seat_occupant(std::uint32_t vehicle, std::int8_t seat) const {
  const auto car = vehicle_handle(vehicle);
  if (!car || !n::DoesVehicleExist(car) || seat < -1 || seat >= 8) return 0;
  if (seat >= 0 && static_cast<std::uint32_t>(seat) >= n::GetMaximumNumberOfPassengers(car)) return 0;
  const auto occupant = seat == -1 ? n::GetDriverOfCar(car)
      : n::GetCharInCarPassengerSeat(car, static_cast<std::uint32_t>(seat));
  if (occupant) return occupant;
  // Keep the null-seat crash guard. A dead occupant hidden by seat-free can
  // instead be found by its last verified seat AND a current native car link.
  for (const auto& [id, e] : ents_)
    if (e.type == EntityType::Ped && e.last.vehicle == vehicle && e.last.seat == seat &&
        exists(e.type, e.handle) && n::IsCharInCar(e.handle, car)) return e.handle;
  return 0;
}

bool EntitySync::prepare_player_seat(std::uint32_t vehicle, std::int8_t seat, n::Ped player) {
  const auto car = vehicle_handle(vehicle);
  if (!car || !n::DoesVehicleExist(car) || seat < -1 || seat >= 8) return false;
  if (seat >= 0 && static_cast<std::uint32_t>(seat) >= n::GetMaximumNumberOfPassengers(car)) return false;
  const auto occupant = seat_occupant(vehicle, seat);
  if (!occupant || occupant == player) return true;
  if (protected_occupant(occupant)) return false;
  const bool dead = n::IsCharDead(occupant);
  auto at = n::GetCarCoordinates(car);
  const auto heading = n::GetCarHeading(car) * 3.14159265f / 180.0f;
  const auto side = seat < 0 || (seat & 1) ? -2.5f : 2.5f;
  at.x += std::cos(heading) * side, at.y += std::sin(heading) * side;
  if (dead) {
    // CE BAAB90/B72640: synchronous removal from the real vehicle seats,
    // with no alive-only task gate. Unlike WARP_FROM_CAR, no implicit +Z offset.
    n::invoke(0x3DA4533F /* REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION */, occupant, car);
    if (!n::IsCharInCar(occupant, car)) n::SetCharCoordinatesNoOffset(occupant, at);
  } else {
    n::ClearCharTasks(occupant);
    n::WarpCharFromCarToCoord(occupant, at);
  }
  const auto remaining = seat_occupant(vehicle, seat);
  if (n::IsCharInCar(occupant, car) || (remaining && remaining != player)) {
    log::warn("DPatch seat: NPC {} still linked/seat occupied in car {}; reservation refused", occupant, vehicle);
    return false;
  }
  at = n::GetCharCoordinates(occupant);
  if (const auto id = id_for_handle(occupant, EntityType::Ped)) {
    auto& e = ents_.at(*id);
    e.last.vehicle = 0;
    e.last.x = at.x, e.last.y = at.y, e.last.z = at.z;
    e.interp.clear();
    if (e.live && !dead) n::TaskWanderStandard(occupant);
  } else if (!dead && !released_player_copy(occupant)) n::TaskWanderStandard(occupant);
  log::info("DPatch seat: cleared ordinary NPC/released player copy {} from car {} seat {}", occupant, vehicle, seat);
  return true;
}

void EntitySync::make_live(Entity& e) {
  e.live = true;
  e.driver.reset();
  if (e.type == EntityType::Object) return; // the script that made it decides (it may have frozen it)
  // Wake up from the last synced pose, keeping its motion.
  const EntityState& s = e.last;
  if (e.type == EntityType::Ped) {
    n::FreezeCharPosition(e.handle, false);
    n::SetCharCollision(e.handle, true);
    const bool seated = n::IsCharInAnyCar(e.handle); // a driver stays in its car
    if (!seated) {
      n::SetCharCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
      n::SetCharHeading(e.handle, s.heading());
    }
    // Real health again (followers sit on a buffer). A dead entity stays dead.
    e.logical_health = s.health;
    e.buffered_health = is_ambient(e.id) && !e.pinned;
    n::SetCharMaxHealth(e.handle, e.buffered_health ? kPedBuffer : std::max<std::uint32_t>(200, s.health));
    if (!n::IsCharDead(e.handle)) n::SetCharHealth(e.handle, s.health ? (e.buffered_health ? kPedBuffer : s.health) : 0);
    if (seated) {
      const n::Vehicle car = n::StoreCarCharIsInNoSave(e.handle);
      if (car && n::GetDriverOfCar(car) == e.handle) n::invoke(0x1E9635A9, e.handle, car, 12.0f, 2u); // TASK_CAR_DRIVE_WANDER
    } else {
      n::TaskWanderStandard(e.handle); // M4 test behaviour; M6 replays the host script's tasks
    }
  } else {
    e.car.release(e.handle);
    // Actor/engine health, freeze and pose are already native for a local driver
    // (including the stand-in). Never overwrite them on a delayed owner grant.
    if (locally_driven(e.handle)) return;
    n::FreezeCarPosition(e.handle, false);
    n::SetCarCollision(e.handle, true);
    {
      n::SetCarCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
      n::SetVehicleQuaternion(e.handle, {s.qx, s.qy, s.qz, s.qw});
      n::SetCarForwardSpeed(e.handle, forward_speed(CarPose{s.x, s.y, s.z, s.qx, s.qy, s.qz, s.qw, s.vx, s.vy, s.vz, 0}));
    }
    n::SetCarHealth(e.handle, s.health);
    n::SetEngineHealth(e.handle, s.engine_health);
  }
}

void EntitySync::make_follower(Entity& e) {
  e.live = false;
  if (e.type == EntityType::Ped) {
    // A physical ped walking/running to the stream and doing what its owner's copy does.
    n::ClearCharTasks(e.handle);
    n::FreezeCharPosition(e.handle, false);
    n::SetCharCollision(e.handle, true);
    if (!n::IsCharDead(e.handle)) {
      n::SetCharMaxHealth(e.handle, kPedBuffer);
      n::SetCharHealth(e.handle, e.last.health ? kPedBuffer : 0);
      if (!e.last.health) e.shown_dead = true;
    }
    e.driver = std::make_unique<Puppet>();
    e.driver->adopt(e.handle);
  } else if (e.type == EntityType::Object) {
    n::FreezeObjectPosition(e.handle, !e.attached); // posed from the stream (unless its parent carries it)
  } else {
    // Stays physical: pushed along the owner's track (see pose_follower), so its wheels
    // roll and it reacts to what is around it here.
    e.car.release(e.handle);
    if (locally_driven(e.handle)) {
      e.car_shown_health=n::GetCarHealth(e.handle);
      e.car_shown_engine=n::GetEngineHealth(e.handle);
      return;
    }
    n::FreezeCarPosition(e.handle, false);
    n::SetCarCollision(e.handle, true);
    n::SetCarHealth(e.handle, e.last.health);
    n::SetEngineHealth(e.handle, e.last.engine_health);
    vehicle_engine::apply(e.handle, e.last.engine_state);
    e.car_shown_health = e.last.health;
    e.car_shown_engine = e.last.engine_health;
    e.car.reset();
  }
}

// What a ped is doing, for its copies: gun, rounds fired, shooting (and at which player: the one most in
// line with its facing - there's no native for its target), crouch, ragdoll, fire, seat.
void EntitySync::read_ped_behaviour(Entity& e, EntityState& s, std::uint32_t now_ms) {
  const n::Ped ped = e.handle;
  std::uint32_t weapon = 0;
  n::invoke(kGetCurrentCharWeapon, ped, &weapon);
  const std::uint32_t ammo = weapon ? n::GetAmmoInCharWeapon(ped, weapon) : 0;
  const bool shooting = n::invoke<bool>(kIsCharShooting, ped);
  if (weapon && weapon == e.own_weapon && ammo < e.own_ammo) {
    e.own_shots = static_cast<std::uint16_t>(e.own_shots + std::min<std::uint32_t>(e.own_ammo - ammo, 10));
    e.own_last_shot_ms = now_ms;
  } else if (shooting && now_ms - e.own_last_shot_ms > 250) { // AI with endless ammo: the shooting flag
    ++e.own_shots;
    e.own_last_shot_ms = now_ms;
  }
  e.own_weapon = weapon, e.own_ammo = ammo;
  s.weapon = weapon, s.shots = e.own_shots;

  const bool fighting = shooting || now_ms - e.own_last_shot_ms < 1500 || (weapon && n::invoke<bool>(kIsPedInCombat, ped));
  if (fighting && weapon) s.flags |= EntityState::kShooting;
  if (n::IsPedRagdoll(ped)) s.flags |= EntityState::kRagdoll;
  if (n::invoke<bool>(kIsCharOnFire, ped)) s.flags |= EntityState::kOnFire;
  if (n::invoke<bool>(kIsCharDucking, ped)) s.flags |= EntityState::kDucking;

  // Target: the player most in line with its facing (within 45 degrees, 80 m); aim at their chest.
  const float h = n::GetCharHeading(ped) * 3.14159265f / 180.0f;
  const float fx = -std::sin(h), fy = std::cos(h);
  s.ax = s.x + fx * 10.0f, s.ay = s.y + fy * 10.0f, s.az = s.z + 0.5f;
  if (s.flags & EntityState::kShooting) {
    float best = 0.707f; // cos 45
    for (const PlayerPos& p : players_) {
      if (e.police && police::wanted_for(p.id) == 0) continue; // never invent an innocent cop target
      const float dx = p.pos.x - s.x, dy = p.pos.y - s.y, d = std::hypot(dx, dy);
      if (d < 0.5f || d > 80.0f) continue;
      const float c = (dx * fx + dy * fy) / d;
      if (c > best) best = c, s.target = p.id, s.ax = p.pos.x, s.ay = p.pos.y, s.az = p.pos.z + 0.4f;
    }
  }

  if (n::IsCharInAnyCar(ped)) {
    const n::Vehicle car = n::StoreCarCharIsInNoSave(ped);
    if (const auto id = id_for_handle(car, EntityType::Vehicle)) {
      s.vehicle = *id;
      if (n::GetDriverOfCar(car) != ped) {
        std::uint32_t seats = 0;
        n::invoke(kGetMaxPassengers, car, &seats);
        for (std::uint32_t i = 0; i < seats && i < 8; ++i) {
          const auto p = n::GetCharInCarPassengerSeat(car, i);
          if (p == ped) s.seat = static_cast<std::int8_t>(i);
        }
      }
    }
  }
}

EntityState EntitySync::read_local(Entity& e, std::uint32_t now_ms) {
  EntityState s;
  s.id = e.id;
  s.epoch = e.epoch;
  s.health_revision = e.health_revision;
  s.time_ms = now_ms;
  if (e.type == EntityType::Object) {
    const n::Vector3 p = n::GetObjectCoordinates(e.handle), v = n::GetObjectVelocity(e.handle);
    const n::Vector4 q = n::GetObjectQuaternion(e.handle);
    s.x = p.x, s.y = p.y, s.z = p.z, s.vx = v.x, s.vy = v.y, s.vz = v.z;
    s.qx = q.x, s.qy = q.y, s.qz = q.z, s.qw = q.w;
    return s;
  }
  if (e.type == EntityType::Ped) {
    const n::Vector3 p = n::GetCharCoordinates(e.handle), v = n::GetCharVelocity(e.handle);
    s.x = p.x, s.y = p.y, s.z = p.z, s.vx = v.x, s.vy = v.y, s.vz = v.z;
    EntityState::set_heading(s, n::GetCharHeading(e.handle));
    // Health 0 is the "dead" signal followers act on.
    s.health = n::IsCharDead(e.handle)
                   ? 0
                   : e.buffered_health ? e.logical_health
                    : static_cast<std::uint16_t>(std::clamp<std::uint32_t>(n::GetCharHealth(e.handle), 1, 0xFFFF));
    if (s.health) read_ped_behaviour(e, s, now_ms);
    else if (n::IsCharInAnyCar(e.handle)) {
      // Death does not mean exit: a corpse may still occupy a real vehicle seat.
      const auto car = n::StoreCarCharIsInNoSave(e.handle);
      if (const auto vehicle = id_for_handle(car, EntityType::Vehicle)) {
        s.vehicle = *vehicle;
        s.seat = e.last.vehicle == *vehicle ? e.last.seat : -1;
        if (n::GetDriverOfCar(car) == e.handle) s.seat = -1;
        else for (std::uint32_t seat = 0; seat < std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8); ++seat)
          if (n::GetCharInCarPassengerSeat(car, seat) == e.handle) s.seat = static_cast<std::int8_t>(seat);
      }
    }
    if (e.impact_until_ms && static_cast<std::int32_t>(e.impact_until_ms - now_ms) > 0) s.flags |= EntityState::kRagdoll;
  } else {
    const n::Vector3 p = n::GetCarCoordinates(e.handle), v = n::GetCarSpeedVector(e.handle);
    const n::Vector4 q = n::GetVehicleQuaternion(e.handle);
    s.x = p.x, s.y = p.y, s.z = p.z, s.vx = v.x, s.vy = v.y, s.vz = v.z;
    s.qx = q.x, s.qy = q.y, s.qz = q.z, s.qw = q.w;
    s.health = static_cast<std::uint16_t>(std::min<std::uint32_t>(n::GetCarHealth(e.handle), 0xFFFF));
    s.engine_health = n::GetEngineHealth(e.handle);
    const auto engine = vehicle_engine::read(e.handle);
    s.engine_state = engine.state, s.engine_rpm = engine.rpm;
    n::GetCarColours(e.handle, s.colour[0], s.colour[1]);
    n::GetExtraCarColours(e.handle, s.colour[2], s.colour[3]);
    s.siren = n::IsCarSirenOn(e.handle);
  }
  return s;
}

void EntitySync::pose_follower(Entity& e, const EntityState& s, std::uint32_t now_ms) {
  if (e.type == EntityType::Object) {
    const n::Vector3 at = n::GetObjectCoordinates(e.handle);
    if (std::hypot(at.x - s.x, at.y - s.y, at.z - s.z) > 0.01f || std::fabs(s.vx) + std::fabs(s.vy) + std::fabs(s.vz) > 0.01f) {
      n::SetObjectCoordinates(e.handle, {s.x, s.y, s.z});
      n::SetObjectQuaternion(e.handle, {s.qx, s.qy, s.qz, s.qw});
    }
    return;
  }
  if (e.type == EntityType::Ped) {
    auto follow_body = [&] {
      // A seated ped is linked to vehicle physics. Never propel the car by
      // applying a world-space corpse correction to one of its passengers.
      if (n::IsCharInAnyCar(e.handle)) return;
      const auto at = n::GetCharCoordinates(e.handle);
      const float dx = s.x - at.x, dy = s.y - at.y, dz = s.z - at.z;
      if (s.vehicle) {
        n::SetCharCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
        return; // late-join seated corpse pending seat binding, no independent impulse
      }
      const bool resting = (e.last.health == 0 || s.health == 0) && std::hypot(s.vx, s.vy, s.vz) < 0.3f;
      if (resting) {
        // Different ragdoll bones/roots can settle at slightly different heights.
        // Let gravity finish locally; a continuous upward spring launches corpses.
        if (std::hypot(dx, dy) > 8.0f) n::SetCharCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
        return;
      }
      if (std::hypot(dx, dy, dz) > 3.0f) {
        n::SetCharCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
        n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */, e.handle, s.vx, s.vy, s.vz);
        return; // never apply a pre-teleport positional error after snapping
      }
      n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */, e.handle,
          s.vx + std::clamp(dx * 3.0f, -2.0f, 2.0f), s.vy + std::clamp(dy * 3.0f, -2.0f, 2.0f), s.vz);
    };
    if (e.last.health == 0 || s.health == 0) { // reliable latest HP wins over interpolation delay
      if (!e.shown_dead) {
        if (e.driver) e.driver->unlock_ragdoll(); // a death falls like one
        n::SetCharHealth(e.handle, 0);
        e.shown_dead = true;
      }
      follow_body();
      return;
    }
    if (!e.driver) {
      e.driver = std::make_unique<Puppet>();
      e.driver->adopt(e.handle);
    }
    // The stream as a player state: the partner-copy driver does the rest.
    PlayerState p;
    p.x = s.x, p.y = s.y, p.z = s.z, p.vx = s.vx, p.vy = s.vy, p.vz = s.vz, p.heading = s.heading();
    p.weapon = s.weapon, p.shots = s.shots, p.health = s.health;
    if (s.flags & EntityState::kShooting) p.flags |= PlayerState::kAiming;
    if (s.flags & EntityState::kRagdoll) p.flags |= PlayerState::kRagdoll;
    if (s.flags & EntityState::kOnFire) p.flags |= PlayerState::kOnFire;
    p.ax = s.ax, p.ay = s.ay, p.az = s.az;
    if (s.target != 0xFF && player_ped) // aim at our copy of the player it's shooting at (us included)
      if (const n::Ped t = player_ped(s.target); t && n::DoesCharExist(t)) {
        const n::Vector3 tp = n::GetCharCoordinates(t);
        p.ax = tp.x, p.ay = tp.y, p.az = tp.z + 0.4f;
      }
    Puppet& d = *e.driver;
    const bool player_claim = s.vehicle && player_seat_claimed && player_seat_claimed(s.vehicle, s.seat);
    const n::Vehicle car = s.vehicle && !player_claim ? vehicle_handle(s.vehicle) : 0;
    if (car) {
      d.sit_in(car, s.seat);
    } else {
      if (d.in_vehicle()) d.leave_vehicle({s.x, s.y, s.z});
      d.mirror_body((s.flags & EntityState::kRagdoll) != 0, (s.flags & EntityState::kOnFire) != 0, now_ms);
      d.drive(p, now_ms);
      if (s.flags & EntityState::kRagdoll) follow_body();
    }
    d.apply_combat(p, now_ms);
    const bool ducking = (s.flags & EntityState::kDucking) != 0;
    if (ducking != n::invoke<bool>(kIsCharDucking, e.handle)) n::invoke(0x64302F16, e.handle, ducking); // SET_CHAR_DUCKING
  } else {
    if (locally_driven(e.handle)) {
      // Native entry can finish before the reliable commit/owner epoch returns.
      // Never fight the real driver's controls during that round-trip window.
      e.car.release(e.handle);
      return;
    }
    CarPose t{s.x, s.y, s.z, s.qx, s.qy, s.qz, s.qw, s.vx, s.vy, s.vz, 0.0f};
    t.speed = forward_speed(t);
    e.car.force_type = vehicle_force_type;
    if (vehicle_physics_follow) {
      e.car.drive(e.handle, t, now_ms);
    } else {
      e.car.release(e.handle);
      n::SetCarCoordinatesNoOffset(e.handle, {s.x, s.y, s.z});
      n::SetVehicleQuaternion(e.handle, {s.qx, s.qy, s.qz, s.qw});
      n::SetCarForwardSpeed(e.handle, t.speed);
    }
    // Health is applied by collect_hits AFTER measuring local damage. Applying it
    // here first would erase this frame's collision/bullet damage before reporting.
    n::ChangeCarColour(e.handle, s.colour[0], s.colour[1]);
    n::SetExtraCarColours(e.handle, s.colour[2], s.colour[3]);
    n::SwitchCarSiren(e.handle, s.siren != 0);
    vehicle_engine::apply(e.handle, s.engine_state);
  }
}

void EntitySync::destroy_copy(Entity& e) {
  if (e.type==EntityType::Vehicle) e.car.release(e.handle);
  e.driver.reset();
  if (exists(e.type, e.handle)) {
    if (e.type == EntityType::Ped)
      n::DeleteChar(e.handle);
    else if (e.type == EntityType::Vehicle) {
      evict_players(e.handle);
      n::DeleteCar(e.handle);
    }
    else
      n::DeleteObject(e.handle);
  }
  e.handle = 0;
}

// ---------------------------------------------------------------- per frame

void EntitySync::tick(std::uint32_t now_ms, std::uint8_t my_id, bool hosting, const std::vector<PlayerPos>& players,
                      net::Session& net) {
  players_ = players;
  for (auto it = pending_vehicles_.begin(); it != pending_vehicles_.end();)
    if (!n::DoesVehicleExist(it->second.handle) || n::GetCarModel(it->second.handle) != it->second.model)
      it = pending_vehicles_.erase(it);
    else ++it;
  if (hosting && now_ms - last_eval_ms_ >= kEvalIntervalMs) {
    last_eval_ms_ = now_ms;
    evaluate_ownership(players, my_id, net);
  }

  // Host: a pinned (script-created) entity whose handle vanished was removed by the game or
  // its script without a release we saw. Respawning it would create a duplicate the script
  // doesn't know about, so remove it from the network instead.
  if (hosting) {
    for (auto it = ents_.begin(); it != ents_.end();) {
      Entity& e = it->second;
      if (e.retained) {
        const bool used = vehicle_in_use && vehicle_in_use(e.id);
        bool near = false;
        for (const auto& p : players) near = near || dist(e.last, p.pos) < 150.0f;
        if (used || near) e.last_use_ms = now_ms;
        if (!e.last_use_ms) e.last_use_ms = now_ms;
      }
      const bool script_gone = e.pinned && e.handle && !exists(e.type, e.handle);
      const bool abandoned = e.retained && !e.pinned && now_ms - e.last_use_ms > 120000;
      if (script_gone || abandoned) {
        log::info("DPatch: deleting entity {} ({})", it->first, script_gone ? "script removed it" : "unused and distant for 120s");
        retired_.insert(it->first);
        net.send_game(encode_delete(it->first), true);
        if (abandoned) destroy_copy(e);
        it = ents_.erase(it);
      } else {
        ++it;
      }
    }
  }

  const std::uint32_t interval = 1000 / std::max<std::uint32_t>(send_hz, 1);
  const std::uint32_t ambient_interval = 1000 / std::max<std::uint32_t>(ambient_send_hz, 1);
  for (auto& [id, e] : ents_) {
    if (!ensure_spawned(e, my_id)) continue;
    if (e.sim_owner == my_id) {
      if (!e.live) make_live(e);
      const EntityState before = e.last;
      e.last = read_local(e, now_ms);
      if (e.type == EntityType::Ped && before.health != e.last.health) {
        e.logical_health = e.last.health;
        ++e.health_revision;
        e.last.health_revision = e.health_revision;
        e.last.seq = ++e.seq;
        net.send_game(encode_entity_state(e.last), true);
        e.last_send_ms = now_ms;
      }
      if (e.attached) continue;
      if (is_precise(id)) {
        // 60 Hz while it moves; on stopping, the exact rest pose, reliably and twice; then a 2 Hz keep-alive.
        const float speed = std::fabs(e.last.vx) + std::fabs(e.last.vy) + std::fabs(e.last.vz);
        const float turned = std::fabs(e.last.qx - before.qx) + std::fabs(e.last.qy - before.qy) +
                             std::fabs(e.last.qz - before.qz) + std::fabs(e.last.qw - before.qw);
        const bool moving = speed > 0.02f || turned > 0.0005f;
        if (e.moving && !moving) e.rest_sends = 2;
        e.moving = moving;
        const bool rest = e.rest_sends > 0;
        if ((moving && now_ms - e.last_send_ms >= 16) || rest || now_ms - e.last_send_ms >= 500) { // 60 Hz cap
          e.last_send_ms = now_ms;
          e.last.seq = ++e.seq;
          if (rest) --e.rest_sends;
          net.send_game(encode_entity_state(e.last), rest);
        }
        continue;
      }
      if (now_ms - e.last_send_ms >= (is_ambient(id) && !e.retained ? ambient_interval : interval)) {
        e.last_send_ms = now_ms;
        e.last.seq = ++e.seq;
        net.send_game(encode_entity_state(e.last), false);
      }
    } else {
      if (e.live) make_follower(e);
      if (e.attached) continue;
      if (auto s = e.interp.sample(now_ms)) pose_follower(e, *s, now_ms);
    }
  }
}

void EntitySync::clear(bool was_host) {
  for (auto& [id, e] : ents_) {
    const bool keep_local = was_host || (e.live && e.type != EntityType::Object);
    if (keep_local) {
      if (exists(e.type, e.handle)) {
        if (!e.live) make_live(e); // return it to ordinary local simulation
        restore_native_health(e);
        if (!e.pinned) {
          auto h = e.handle;
          if (e.type == EntityType::Vehicle) n::invoke(0x20C76FD1 /* MARK_CAR_AS_NO_LONGER_NEEDED */, &h);
          if (e.type == EntityType::Ped) n::invoke(0x0B774604 /* MARK_CHAR_AS_NO_LONGER_NEEDED */, &h);
        }
      }
    } else {
      destroy_copy(e);
    }
  }
  ents_.clear();
  pending_vehicles_.clear();
  hit_serials_.clear();
  registered_tokens_.clear();
  retired_.clear();
  players_.clear();
  last_eval_ms_ = 0;
}

void EntitySync::restore_native_health(Entity& e) {
  if (!e.buffered_health) return;
  if (exists(EntityType::Ped, e.handle) && !n::IsCharDead(e.handle)) {
    n::SetCharMaxHealth(e.handle, std::max<std::uint32_t>(200, e.logical_health));
    n::SetCharHealth(e.handle, e.logical_health);
  }
  e.buffered_health = false;
}

void EntitySync::publish_npc_health(Entity& e, net::Session& net) {
  e.last = read_local(e, net::steady_ms());
  e.last.seq = ++e.seq;
  net.send_game(encode_entity_state(e.last), true); // HP/death never depend on an unreliable snapshot
  e.last_send_ms = e.last.time_ms;
}

void EntitySync::apply_npc_hit(Entity& e, const NpcHit& hit, net::Session& net) {
  if (!exists(EntityType::Ped, e.handle)) return;
  const auto before = e.buffered_health ? e.logical_health : static_cast<std::uint16_t>(
      n::IsCharDead(e.handle) ? 0 : std::min<std::uint32_t>(n::GetCharHealth(e.handle), 65535));
  if (!before) return;
  const auto after = npc_health_after_hit(before, hit.amount, (hit.flags & NpcHit::kFatal) != 0);
  e.logical_health = after;
  ++e.health_revision;
  if (!after) n::SetCharHealth(e.handle, 0);
  else {
    if (e.buffered_health) n::SetCharHealth(e.handle, kPedBuffer);
    else n::SetCharHealth(e.handle, after); // script-owned NPC retains real native HP
    if (hit.flags & NpcHit::kVehicle) {
      e.impact_until_ms = net::steady_ms() + 1200;
      n::invoke(0x2F2F51E9 /* UNLOCK_RAGDOLL */, e.handle, true);
      n::invoke(0x1A0F56C5 /* SWITCH_PED_TO_RAGDOLL */, e.handle, 0, 1500, 1, 1, 1, 0);
      n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */, e.handle, hit.vx, hit.vy, hit.vz);
    }
    if ((hit.flags & NpcHit::kFire) && !n::invoke<bool>(kIsCharOnFire, e.handle))
      n::invoke(0x5FB31295 /* START_CHAR_FIRE */, e.handle);
  }
  publish_npc_health(e, net);
  log::info("NPC hit entity {}: HP {} -> {}, revision {}, cause {}", e.id, before, after, e.health_revision,
            hit.flags & NpcHit::kVehicle ? "vehicle" : "weapon");
}

void EntitySync::receive_npc_hit(const net::GameMessage& m, net::Session& net) {
  const auto hit = decode_npc_hit(m.data);
  if (!hit || !hit_serials_.accept(m.from, hit->serial)) return;
  const auto it = ents_.find(hit->entity);
  if (it == ents_.end() || it->second.type != EntityType::Ped || it->second.sim_owner != net::kHostId ||
      hit->epoch != it->second.epoch || serial_newer(hit->observed_revision, it->second.health_revision) ||
      !exists(EntityType::Ped, it->second.handle)) return;
  const auto actor = std::find_if(players_.begin(), players_.end(), [&](const auto& p) { return p.id == m.from; });
  // Deliberately generous: a legitimate locally observed hit wins over pose lag,
  // but a packet cannot damage an arbitrary actor on the other side of the map.
  if (actor == players_.end() || dist(it->second.last, actor->pos) > 200.0f) return;
  const auto before = it->second.last.health;
  apply_npc_hit(it->second, *hit, net);
  if (!it->second.pinned && it->second.last.health < before)
    police::npc_crime(m.from, it->second.police, it->second.last.health == 0, net);
}

std::vector<Damage> EntitySync::collect_hits(n::Ped attacker, std::uint8_t my_id, bool hosting, net::Session& net) {
  std::vector<Damage> hits;
  if (!attacker || !n::DoesCharExist(attacker)) return hits;
  n::Vehicle own_car = n::IsCharInAnyCar(attacker) ? n::StoreCarCharIsInNoSave(attacker) : 0;
  if (own_car && n::GetDriverOfCar(own_car) != attacker) own_car = 0;
  std::uint32_t weapon = 0;
  n::invoke(kGetCurrentCharWeapon, attacker, &weapon);
  struct Source { std::uint8_t player = 255; bool vehicle = false; };
  auto source = [&](n::Ped victim) -> Source {
    if (own_car && n::invoke<bool>(0x30A65021 /* HAS_CHAR_BEEN_DAMAGED_BY_CAR */, victim, own_car)) return {my_id, true};
    for (const auto& [car_id, car] : ents_) {
      (void)car_id;
      if (car.type == EntityType::Vehicle && exists(car.type, car.handle) &&
          n::invoke<bool>(0x30A65021, victim, car.handle)) return {car.sim_owner, true};
    }
    if (n::HasCharBeenDamagedByChar(victim, attacker)) return {my_id, false};
    if (player_ped) for (std::uint8_t p = 0; p < net::kMaxPlayers; ++p) {
      const auto ped = player_ped(p);
      if (p != my_id && ped && n::DoesCharExist(ped) && n::HasCharBeenDamagedByChar(victim, ped)) return {p, false};
    }
    return {};
  };
  for (auto& [id, e] : ents_) {
    if (e.shown_dead || e.type == EntityType::Object || !exists(e.type, e.handle)) continue;
    if (e.type == EntityType::Ped) {
      if (e.live && !e.buffered_health) continue; // don't replace story-script HP semantics
      if ((e.live && !e.logical_health) || (!e.live && !e.last.health)) continue;
      const bool dead = n::IsCharDead(e.handle);
      const auto h = n::GetCharHealth(e.handle);
      const auto lost = dead ? (e.live ? e.logical_health : e.last.health) : h < kPedBuffer ? kPedBuffer - h : 0;
      const auto by = lost ? source(e.handle) : Source{};
      if (dead && !e.live && by.player != my_id && !e.local_death_reported) {
        // A non-authoritative mirror died from someone else's local physics.
        // It must not stay a corpse forever while the real owner is alive.
        e.driver.reset();
        n::DeleteChar(e.handle);
        e.handle = 0;
        continue;
      }
      if (lost && (!e.live ? by.player == my_id : by.player == my_id || by.player == 255 || dead)) {
        NpcHit hit;
        hit.entity = id, hit.epoch = e.epoch, hit.observed_revision = e.last.health_revision;
        hit.amount = static_cast<std::uint16_t>(std::min<std::uint32_t>(lost, 65535));
        hit.weapon = by.vehicle ? 254u : weapon;
        if (by.vehicle) hit.flags |= NpcHit::kVehicle;
        if (dead) hit.flags |= NpcHit::kFatal;
        if (n::invoke<bool>(kIsCharOnFire, e.handle)) hit.flags |= NpcHit::kFire;
        const auto velocity = n::GetCharVelocity(e.handle);
        hit.vx = std::clamp(velocity.x, -80.0f, 80.0f);
        hit.vy = std::clamp(velocity.y, -80.0f, 80.0f);
        hit.vz = std::clamp(velocity.z, -80.0f, 80.0f);
        if (hosting && e.live) apply_npc_hit(e, hit, net);
        else if (!e.local_death_reported) {
          if (!++next_hit_serial_) ++next_hit_serial_;
          hit.serial = next_hit_serial_;
          net.send_game(encode_npc_hit(hit), true);
          e.local_death_reported = dead;
        }
      }
      // A host-side physical collision from a REMOTE car is only a mirror.
      // The real driver's reliable report supplies HP: don't apply both impacts.
      if (lost && !dead && (!e.live || e.logical_health)) n::SetCharHealth(e.handle, kPedBuffer);
      n::ClearCharLastDamageEntity(e.handle);
      continue;
    }
    if (e.live) continue;
    if (locally_driven(e.handle)) {
      e.car.release(e.handle);
      e.car_shown_health=n::GetCarHealth(e.handle);
      e.car_shown_engine=n::GetEngineHealth(e.handle);
      continue; // don't erase the real driver's damage/engine state while waiting for commit
    }
    const auto h = n::GetCarHealth(e.handle);
    auto lost = h < e.car_shown_health ? e.car_shown_health - h : 0;
    const auto engine = n::GetEngineHealth(e.handle);
    if (std::isfinite(engine)) lost = std::max(lost, static_cast<std::uint32_t>(
        std::clamp(e.car_shown_engine - engine, 0.0f, 65535.0f)));
    const bool by_attacker = n::HasCarBeenDamagedByChar(e.handle, attacker);
    n::SetCarHealth(e.handle, e.last.health);
    n::SetEngineHealth(e.handle, e.last.engine_health);
    e.car_shown_health = e.last.health, e.car_shown_engine = e.last.engine_health;
    n::ClearCarLastDamageEntity(e.handle);
    if (lost && by_attacker) hits.push_back({DamageTarget::Entity, id,
        static_cast<std::uint16_t>(std::min<std::uint32_t>(lost, 65535)), weapon});
  }
  return hits;
}

void EntitySync::apply_damage(std::uint32_t id, std::uint16_t amount, std::uint8_t my_id) {
  auto it = ents_.find(id);
  if (it == ents_.end()) return;
  Entity& e = it->second;
  if (e.sim_owner != my_id || e.type != EntityType::Vehicle || !exists(e.type, e.handle)) return;
  const std::uint32_t h = n::GetCarHealth(e.handle);
  n::SetCarHealth(e.handle, h > amount ? h - amount : 0);
  log::info("Entity {}: took {} damage (owner-applied)", id, amount);
}

std::vector<EntityStatus> EntitySync::status() const {
  std::vector<EntityStatus> out;
  for (const auto& [id, e] : ents_)
    out.push_back({id, e.type, e.sim_owner, e.handle != 0, e.live, e.last.x, e.last.y, e.last.z, e.migrations,
                   e.car.error_m, e.car.gain(), e.car.steer(), e.car.snaps, e.car.blocked()});
  return out;
}

} // namespace ivc::sync
