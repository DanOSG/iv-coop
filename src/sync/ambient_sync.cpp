#include "sync/ambient_sync.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "core/log.h"
#include "game/population_pool.h"
#include "sync/police_sync.h"

namespace ivc::sync::ambient {
namespace n = natives;
namespace {

// DPatch 2: bounded host-authoritative shared population, not a second local city.
constexpr float kRegisterM = 70.0f;
constexpr float kReleaseM = 110.0f;
constexpr float kPartnerMaxM = 140.0f;
constexpr std::size_t kMaxPeds = 64, kMaxCars = 32;
constexpr std::uint32_t kScanMs = 150;
constexpr int kMaxNewPerScan = 16;
constexpr int kPedTries = 32, kCarTries = 24;

// Stop independent generation near the host. Existing ordinary local entities in
// the shared overlap are removed safely, including on-screen duplicates.
constexpr float kThinOnM = 130.0f, kThinOffM = 155.0f;
constexpr float kThinDensity = 0.0f;
constexpr int kMaxDeletesPerScan = 16;

constexpr std::uint32_t kGetRandomCharInAreaOffsetNoSave = 0x6ED17CF8, kGetRandomCarInSphereNoSave = 0x0A7E36E5,
                        kIsPedAMissionPed = 0x05801768, kIsCarAMissionCar = 0x7A422E14,
                        kIsThisPedAPlayer = 0x37C85316, kIsCarDead = 0x2AAB340A,
                        kMarkCarNoLongerNeeded = 0x20C76FD1,
                        kMarkCharNoLongerNeeded = 0x0B774604, kSetPedDensity = 0x540F2DF7,
                        kSetCarDensity = 0x0AA73A12, kSetRandomCarDensity = 0x073505E0,
                        kSetParkedCarDensity = 0x010C7044;

struct Tracked {
  EntityType type;
  n::Handle handle;
};

std::map<std::uint32_t, Tracked> g_tracked; // host: ambient entities we registered
std::uint32_t g_last_scan = 0;
bool g_thinning = false;
constexpr std::uint32_t kReconnectGraceMs = 30000;
std::uint32_t g_last_partner_seen = 0;
bool g_had_partner = false, g_reconnect_grace = false;

float dist(const n::Vector3& a, const n::Vector3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

n::Ped random_ped(const n::Vector3& c, float half) {
  n::Ped p = 0;
  n::invoke(kGetRandomCharInAreaOffsetNoSave, c.x, c.y, c.z, half, half, half, &p);
  return p;
}
n::Vehicle random_car(const n::Vector3& c, float radius) {
  n::Vehicle v = 0;
  n::invoke(kGetRandomCarInSphereNoSave, c.x, c.y, c.z, radius, 0u, false, &v);
  return v;
}

struct Ctx {
  EntitySync& ents;
  const std::vector<PlayerPos>& players;
  std::set<n::Handle> player_peds; // our copy of every player (us, extra player peds, puppets)
  std::set<n::Vehicle> player_cars;
};

Ctx make_ctx(EntitySync& ents, const std::vector<PlayerPos>& players) {
  Ctx c{ents, players, {}, {}};
  for (const PlayerPos& p : players) {
    const n::Ped ped = ents.player_ped ? ents.player_ped(p.id) : 0;
    if (!ped || !n::DoesCharExist(ped)) continue;
    c.player_peds.insert(ped);
    if (n::IsCharInAnyCar(ped)) c.player_cars.insert(n::StoreCarCharIsInNoSave(ped));
    if (n::invoke<bool>(0x5C8C2E39 /* IS_CHAR_GETTING_IN_TO_A_CAR */, ped)) {
      n::Vehicle entering = 0;
      n::invoke(0x1B067237 /* GET_CAR_CHAR_IS_USING */, ped, &entering);
      if (entering) c.player_cars.insert(entering);
    }
  }
  return c;
}

// An ordinary city ped that nothing else owns.
bool free_ped(const Ctx& c, n::Ped p) {
  if (!p || !n::DoesCharExist(p) || n::IsCharDead(p)) return false;
  if (c.player_peds.contains(p) || n::invoke<bool>(kIsThisPedAPlayer, p) || n::invoke<bool>(kIsPedAMissionPed, p)) return false;
  return !c.ents.id_for_handle(p, EntityType::Ped);
}
bool free_car(const Ctx& c, n::Vehicle v) {
  if (!v || !n::DoesVehicleExist(v) || n::invoke<bool>(kIsCarDead, v)) return false;
  if (c.player_cars.contains(v) || n::invoke<bool>(kIsCarAMissionCar, v)) return false;
  return !c.ents.id_for_handle(v, EntityType::Vehicle);
}

void release(Ctx& c, net::Session& net, std::uint32_t id, const Tracked& t, const char* why) {
  n::Handle h = c.ents.host_release(id, net);
  if (!h) return;
  if (t.type == EntityType::Ped)
    n::invoke(kMarkCharNoLongerNeeded, &h); // the engine may clean it up again
  else
    n::invoke(kMarkCarNoLongerNeeded, &h);
  log::info("Ambient {} released ({})", id, why);
}

void release_all(Ctx& c, net::Session& net) {
  for (const auto& [id, t] : g_tracked) release(c, net, id, t, "ambient sync off");
  g_tracked.clear();
}

void set_density(float f) {
  n::invoke(kSetPedDensity, f);
  n::invoke(kSetCarDensity, f);
  n::invoke(kSetRandomCarDensity, f);
  n::invoke(kSetParkedCarDensity, f);
}

// ---------------------------------------------------------------- host

std::size_t count_of(EntityType t) {
  std::size_t k = 0;
  for (const auto& [id, tr] : g_tracked) k += tr.type == t;
  return k;
}

bool track(Ctx& c, net::Session& net, n::Handle h, EntityType type, std::uint32_t model) {
  if (const auto id = c.ents.host_register(h, type, model, net, /*pinned=*/false, /*ambient=*/true)) {
    g_tracked[*id] = {type, h};
    return true;
  }
  return false;
}

bool shareable_occupants(const Ctx& c, n::Vehicle car) {
  auto allowed = [&](n::Ped ped) { return !ped || free_ped(c, ped) || c.ents.id_for_handle(ped, EntityType::Ped).has_value(); };
  if (!allowed(n::GetDriverOfCar(car))) return false;
  const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
  for (std::uint32_t i = 0; i < count; ++i)
    if (!allowed(n::GetCharInCarPassengerSeat(car, i))) return false;
  return true;
}

void track_occupants(Ctx& c, net::Session& net, n::Vehicle car, int& added) {
  auto add = [&](n::Ped ped) {
    if (added >= kMaxNewPerScan || count_of(EntityType::Ped) >= kMaxPeds || !free_ped(c, ped)) return;
    if (const auto model = n::GetCharModel(ped); model && track(c, net, ped, EntityType::Ped, model)) ++added;
  };
  add(n::GetDriverOfCar(car));
  const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
  for (std::uint32_t i = 0; i < count; ++i) add(n::GetCharInCarPassengerSeat(car, i));
}

void host_scan(Ctx& c, std::uint8_t my_id, net::Session& net) {
  const PlayerPos* host = nullptr;
  for (const PlayerPos& p : c.players)
    if (p.id == my_id) host = &p;
  if (!host) return;

  // Release what is no longer near two players (or vanished from the world).
  std::map<std::uint32_t, EntityStatus> st;
  for (const EntityStatus& s : c.ents.status()) st[s.id] = s;
  for (auto it = g_tracked.begin(); it != g_tracked.end();) {
    if (c.ents.retained_entity(it->first)) {
      log::info("Ambient {} promoted to persistent player vehicle/occupant", it->first);
      it = g_tracked.erase(it); // registry keeps the SAME entity, not a despawn/respawn
      continue;
    }
    const auto s = st.find(it->first);
    const char* why = nullptr;
    if (s == st.end() || !c.ents.handle_for_id(it->first)) {
      why = "gone";
    } else {
      int near_players = 0;
      for (const PlayerPos& p : c.players) near_players += dist({s->second.x, s->second.y, s->second.z}, p.pos) < kReleaseM;
      if (near_players < 2 && !g_reconnect_grace) why = "no longer near two players";
    }
    if (why) {
      if (s != st.end()) release(c, net, it->first, it->second, why);
      else log::info("Ambient {} dropped (entity gone)", it->first);
      it = g_tracked.erase(it);
    } else {
      ++it;
    }
  }

  // Register new ones in the overlap of the host and each nearby partner.
  int added = 0;
  for (const PlayerPos& partner : c.players) {
    if (partner.id == my_id || added >= kMaxNewPerScan) continue;
    if (dist(host->pos, partner.pos) > kPartnerMaxM) continue;
    const n::Vector3 mid{(host->pos.x + partner.pos.x) / 2, (host->pos.y + partner.pos.y) / 2,
                         (host->pos.z + partner.pos.z) / 2};
    auto in_zone = [&](const n::Vector3& p) {
      if (dist(p, host->pos) > kRegisterM) return false;
      for (const PlayerPos& q : c.players)
        if (q.id != my_id && dist(p, q.pos) <= kRegisterM) return true;
      return false;
    };
    // Native random searches reject grouped peds, so police squads never reached
    // the old registry. Enumerate allocated peds on the script thread instead,
    // prioritising police and preserving every script-owned/player occupant.
    const auto peds = population::peds();
    for (int police_pass = 1; police_pass >= 0; --police_pass) for (const auto ped : peds) {
      if (added >= kMaxNewPerScan) break;
      if (!free_ped(c, ped) || !in_zone(n::GetCharCoordinates(ped))) continue;
      std::uint32_t type = 0;
      n::invoke(0x18F477E1 /* GET_PED_TYPE */, ped, &type);
      if ((type == 6) != (police_pass != 0)) continue;
      const auto limit = type == 6 ? kMaxPeds + 32 : kMaxPeds;
      if (count_of(EntityType::Ped) >= limit) continue;
      if (n::IsCharInAnyCar(ped)) {
        const auto car = n::StoreCarCharIsInNoSave(ped);
        if (!c.ents.id_for_handle(car, EntityType::Vehicle)) {
          if (!car || !n::DoesVehicleExist(car) || !shareable_occupants(c, car) ||
              count_of(EntityType::Vehicle) >= kMaxCars + (type == 6 ? 16 : 0)) continue;
          if (!free_car(c, car)) continue; // unknown mission cars are protected too
          if (!track(c, net, car, EntityType::Vehicle, n::GetCarModel(car))) continue;
          ++added;
        }
      }
      if (added < kMaxNewPerScan && track(c, net, ped, EntityType::Ped, n::GetCharModel(ped))) ++added;
    }
    for (int i = 0; i < kCarTries && added < kMaxNewPerScan; ++i) {
      const n::Vehicle v = random_car(mid, kRegisterM + 20.0f);
      if (!free_car(c, v) || !in_zone(n::GetCarCoordinates(v))) continue;
      if (count_of(EntityType::Vehicle) >= kMaxCars || !shareable_occupants(c, v)) continue;
      // Parked cars are shared too. Register the car before all of its NPC occupants.
      const auto model = n::GetCarModel(v);
      if (!model || !track(c, net, v, EntityType::Vehicle, model)) continue;
      ++added;
      track_occupants(c, net, v, added);
    }
    for (int i = 0; i < kPedTries && added < kMaxNewPerScan; ++i) {
      const n::Ped p = random_ped(mid, kRegisterM + 20.0f);
      if (!free_ped(c, p) || n::IsCharInAnyCar(p) || count_of(EntityType::Ped) >= kMaxPeds) continue;
      if (!in_zone(n::GetCharCoordinates(p))) continue;
      const std::uint32_t model = n::GetCharModel(p);
      if (!model) continue;
      if (track(c, net, p, EntityType::Ped, model)) ++added;
    }
  }
  // Retry occupants that did not fit the previous frame's registration budget.
  std::vector<n::Vehicle> cars;
  for (const auto& [id, t] : g_tracked)
    if (t.type == EntityType::Vehicle && n::DoesVehicleExist(t.handle)) cars.push_back(t.handle);
  for (const auto car : cars) track_occupants(c, net, car, added);
  if (added)
    log::info("Ambient: shared {} more ({} peds, {} cars)", added, count_of(EntityType::Ped), count_of(EntityType::Vehicle));
}

// ---------------------------------------------------------------- joiner

void joiner_thin(Ctx& c, const n::Vector3& host_pos, const n::Vector3& me) {
  auto in_zone = [&](const n::Vector3& p) { return dist(p, host_pos) <= kRegisterM && dist(p, me) <= kRegisterM; };
  const n::Vector3 mid{(host_pos.x + me.x) / 2, (host_pos.y + me.y) / 2, (host_pos.z + me.z) / 2};
  int deleted = 0;
  // Police squads are grouped and invisible to random-character searches on
  // the client too. Remove only ordinary, unshared actors; one protected
  // occupant protects the WHOLE car before any deletion takes place.
  for (auto ped : population::peds()) {
    if (deleted >= kMaxDeletesPerScan) break;
    if (!free_ped(c, ped) || !in_zone(n::GetCharCoordinates(ped))) continue;
    if (n::IsCharInAnyCar(ped)) {
      auto car = n::StoreCarCharIsInNoSave(ped);
      if (!free_car(c, car)) continue;
      std::vector<n::Ped> occupants;
      if (const auto p = n::GetDriverOfCar(car)) occupants.push_back(p);
      const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
      for (std::uint32_t seat = 0; seat < count; ++seat)
        if (const auto p = n::GetCharInCarPassengerSeat(car, seat)) occupants.push_back(p);
      if (!std::all_of(occupants.begin(), occupants.end(), [&](auto p) { return free_ped(c, p); })) continue;
      for (auto p : occupants) n::DeleteChar(p);
      n::DeleteCar(car);
    } else n::DeleteChar(ped);
    ++deleted;
  }
  for (int i = 0; i < kCarTries && deleted < kMaxDeletesPerScan; ++i) {
    n::Vehicle v = random_car(mid, kRegisterM + 20.0f);
    if (!free_car(c, v) || !in_zone(n::GetCarCoordinates(v))) continue;
    std::vector<n::Ped> occupants;
    if (const auto p = n::GetDriverOfCar(v)) occupants.push_back(p);
    const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(v), 8);
    for (std::uint32_t s = 0; s < count; ++s)
      if (const auto p = n::GetCharInCarPassengerSeat(v, s)) occupants.push_back(p);
    // Any human, networked ped or mission ped protects the WHOLE car. Never
    // delete a driver first and only then discover a passenger we must preserve.
    if (!std::all_of(occupants.begin(), occupants.end(), [&](n::Ped p) { return free_ped(c, p); })) continue;
    for (auto p : occupants) n::DeleteChar(p);
    n::DeleteCar(v);
    ++deleted;
  }
  for (int i = 0; i < kPedTries && deleted < kMaxDeletesPerScan; ++i) {
    n::Ped p = random_ped(mid, kRegisterM + 20.0f);
    if (!free_ped(c, p) || n::IsCharInAnyCar(p) || !in_zone(n::GetCharCoordinates(p))) continue;
    n::DeleteChar(p);
    ++deleted;
  }
}

} // namespace

std::size_t shared_count() { return g_tracked.size(); }

void tick(std::uint32_t now_ms, bool in_session, bool hosting, bool enabled, std::uint8_t my_id,
          const std::vector<PlayerPos>& players, EntitySync& ents, net::Session& net) {
  if (!in_session) { // EntitySync::clear() has dealt with the entities
    g_tracked.clear();
    g_had_partner = g_reconnect_grace = false;
    g_last_partner_seen = 0;
    police::tick(false, false, false, false, net);
    if (g_thinning) set_density(1.0f), g_thinning = false;
    g_last_scan = 0;
    return;
  }
  Ctx c = make_ctx(ents, players);
  if (hosting) {
    police::tick(true, true, enabled, true, net);
    if (g_thinning) set_density(1.0f), g_thinning = false;
    if (!enabled) {
      if (!g_tracked.empty()) release_all(c, net);
      g_had_partner = g_reconnect_grace = false;
      return;
    }
    const bool partner_present = std::any_of(players.begin(), players.end(),
        [&](const PlayerPos& p) { return p.id != my_id; });
    if (partner_present) g_had_partner = true, g_last_partner_seen = now_ms;
    const bool hold = !partner_present && g_had_partner && now_ms - g_last_partner_seen < kReconnectGraceMs;
    if (hold != g_reconnect_grace) {
      g_reconnect_grace = hold;
      log::info("Population: reconnect grace {} ({} tracked entities)", hold ? "holding" : "ended", g_tracked.size());
    }
    if (now_ms - g_last_scan >= kScanMs) {
      g_last_scan = now_ms;
      host_scan(c, my_id, net);
    }
    return;
  }

  // Joiner.
  const PlayerPos *host = nullptr, *me = nullptr;
  for (const PlayerPos& p : players) {
    if (p.id == net::kHostId) host = &p;
    if (p.id == my_id) me = &p;
  }
  const float d = host && me ? dist(host->pos, me->pos) : 1e9f;
  const bool want = enabled && d < (g_thinning ? kThinOffM : kThinOnM);
  if (want != g_thinning) {
    g_thinning = want;
    if (!want) set_density(1.0f);
    log::info("DPatch population: {} independent client generation near host", want ? "suppressed" : "restored");
  }
  police::tick(true, false, enabled, want, net);
  if (!want) return;
  // Reapply each frame: a population/script update must not re-enable a second city.
  set_density(kThinDensity);
  if (now_ms - g_last_scan >= kScanMs) {
    g_last_scan = now_ms;
    joiner_thin(c, host->pos, me->pos);
  }
}

} // namespace ivc::sync::ambient
