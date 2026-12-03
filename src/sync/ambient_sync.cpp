#include "sync/ambient_sync.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "core/log.h"
#include "game/population_pool.h"
#include "sync/police_sync.h"
#include "sync/police_vehicle_native.h"
#include "sync/session_settings.h"
#include "sync/discovery_commit.h"
#include "sync/streaming_policy.h"

namespace ivc::sync::ambient {
namespace n = natives;
namespace {

// Existing host entities, recipient-centred union rather than a70m overlap.
constexpr float kRegisterM = streaming::vehicle_enter_m;
constexpr std::size_t kMaxPeds = streaming::max_peds;
constexpr std::uint32_t kScanMs = 250;
constexpr int kMaxNewPerScan = 4;
constexpr int kCarTries = 24;

constexpr std::uint32_t kGetRandomCarInSphereNoSave = 0x0A7E36E5,
                        kIsPedAMissionPed = 0x05801768, kIsCarAMissionCar = 0x7A422E14,
                        kIsThisPedAPlayer = 0x37C85316, kIsCarDead = 0x2AAB340A;

struct Tracked {
  EntityType type;
  n::Handle handle;
  bool police=false;
  bool pedestrian=false; // admitted as an ordinary walker, not a crew member
};

std::map<std::uint32_t, Tracked> g_tracked; // host: ambient entities we registered
std::uint32_t g_last_scan = 0;
PedDiscoveryCommit<256> g_ped_discovery;
std::uint64_t g_host_frame=0, g_discovered=0, g_committed=0, g_vanished=0, g_model_changed=0, g_ineligible=0, g_outside=0;
std::uint32_t g_discovery_report=0;
constexpr std::uint32_t kReconnectGraceMs = 30000;
std::uint32_t g_last_partner_seen = 0;
bool g_had_partner = false, g_reconnect_grace = false;

float dist(const n::Vector3& a, const n::Vector3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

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
  // capture_ped may be a cinematic stand-in: also protect the actual native hero.
  const auto native_me = n::GetPlayerChar(n::GetPlayerId());
  if (native_me && n::DoesCharExist(native_me)) {
    c.player_peds.insert(native_me);
    if (n::IsCharInAnyCar(native_me)) c.player_cars.insert(n::StoreCarCharIsInNoSave(native_me));
  }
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
bool free_ped(const Ctx& c, n::Ped p, bool include_dead = false) {
  if (!p || !n::DoesCharExist(p) || (!include_dead && n::IsCharDead(p))) return false;
  if (c.player_peds.contains(p) || n::invoke<bool>(kIsThisPedAPlayer, p) || n::invoke<bool>(kIsPedAMissionPed, p)) return false;
  return !c.ents.id_for_handle(p, EntityType::Ped);
}
bool free_car(const Ctx& c, n::Vehicle v) {
  if (!v || !n::DoesVehicleExist(v) || n::invoke<bool>(kIsCarDead, v)) return false;
  if (c.player_cars.contains(v) || c.ents.vehicle_registration_pending(v) ||
      n::invoke<bool>(kIsCarAMissionCar, v)) return false;
  return !c.ents.id_for_handle(v, EntityType::Vehicle);
}

bool police_ped(n::Ped ped) {
  if (!ped || !n::DoesCharExist(ped)) return false;
  std::uint32_t type=0;n::invoke(0x18F477E1,ped,&type);return type==6;
}
bool selected_ped(const Ctx& c,n::Ped ped) {
  if (!ped || !n::DoesCharExist(ped)) return false;
  if (police_ped(ped)) return true;
  if (!n::IsCharInAnyCar(ped)) return true; // bounded ordinary foot cohort, rechecked before publication
  const auto car=c.ents.id_for_handle(n::StoreCarCharIsInNoSave(ped),EntityType::Vehicle);
  return streaming::select_ped(false,car && g_tracked.contains(*car)); // crew of <=8 selected police cars only
}
bool selected_car(n::Vehicle car,bool& police) {
  if (!car || !n::DoesVehicleExist(car)) return false;
  const auto model=n::GetCarModel(car);
  PoliceVehicleNativeApi api;
  if (!api.road_model(model)) return false;
  police=police_road_vehicle(car,model);
  if (police) return streaming::select_car(true,n::IsCarSirenOn(car),n::GetCarSpeed(car));
  const auto driver=api.driver(car);
  return streaming::traffic_candidate(true,driver && api.ped_exists(driver) && !n::IsCharDead(driver));
}

void release(Ctx& c, net::Session& net, std::uint32_t id, const Tracked&, const char* why) {
  // We borrowed ambient population; we never owned its mission cleanup entry.
  // Restore host HP and release NETWORK interest, not native AI/handle ownership.
  if (c.ents.host_release(id,net)) log::info("Ambient {} released ({})",id,why);
}

void release_all(Ctx& c, net::Session& net) {
  for (const auto& [id, t] : g_tracked) release(c, net, id, t, "ambient sync off");
  g_tracked.clear();
}


// ---------------------------------------------------------------- host

std::size_t count_of(EntityType t) {
  std::size_t k = 0;
  for (const auto& [id, tr] : g_tracked) k += tr.type == t;
  return k;
}

bool track(Ctx& c, net::Session& net, n::Handle h, EntityType type, std::uint32_t model,bool police=false) {
  if (type==EntityType::Ped) {
    const bool added=g_ped_discovery.observe(h,model,g_host_frame);
    if (added) ++g_discovered;
    return added;
  }
  if (const auto id = c.ents.host_register(h, type, model, net, /*pinned=*/false, /*ambient=*/true)) {
    g_tracked[*id] = {type,h,police};
    return true;
  }
  return false;
}

void commit_ped_discovery(Ctx& c,std::uint8_t my_id,net::Session& net) {
  g_ped_discovery.flush(g_host_frame,[&](const auto& p) {
    // Never rebind a recycled pool slot by pointer/model. Recheck the ORIGINAL
    // generation-bearing handle before any native mutation or public ID exists.
    if (!n::DoesCharExist(p.handle)) {++g_vanished;return true;}
    if (n::GetCharModel(p.handle)!=p.model) {++g_model_changed;return true;}
    if (!free_ped(c,p.handle) || !selected_ped(c,p.handle)) {++g_ineligible;return true;}
    const bool seated=n::IsCharInAnyCar(p.handle);
    const auto at=n::GetCharCoordinates(p.handle);
    float nearest=1e9f;
    for (const auto& player:c.players) if (player.id!=my_id) nearest=std::min(nearest,dist(at,player.pos));
    const bool linked=seated && c.ents.id_for_handle(n::StoreCarCharIsInNoSave(p.handle),EntityType::Vehicle).has_value();
    // Occupants follow their ALREADY shared car (including its 600/800m
    // hysteresis/retained story lifetime), not the shorter foot-ped radius.
    if (!linked && !streaming::interested(nearest,seated,false)) {++g_outside;return true;}
    if (seated && !linked) return false;
    if (count_of(EntityType::Ped)>=kMaxPeds) return false; // LIVE backpressure, not deletion
    const bool cop=police_ped(p.handle),walker=!seated && !cop;
    if(walker && std::count_if(g_tracked.begin(),g_tracked.end(),[](const auto& t){return t.second.pedestrian;})>=8) return true;
    if (const auto id=c.ents.host_register(p.handle,EntityType::Ped,p.model,net,false,true)) {
      g_tracked[*id]={EntityType::Ped,p.handle,cop,walker}; ++g_committed;return true;
    }
    return false;
  });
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
  auto recipient_distance = [&](const n::Vector3& at) {
    float nearest=1e9f;
    for (const auto& p:c.players) if (p.id!=my_id) nearest=std::min(nearest,dist(at,p.pos));
    return nearest;
  };
  std::map<std::uint32_t, EntityStatus> st;
  for (const auto& s:c.ents.status()) st[s.id]=s;
  for (auto it=g_tracked.begin();it!=g_tracked.end();) {
    if (c.ents.retained_entity(it->first)) { it=g_tracked.erase(it); continue; }
    const auto s=st.find(it->first);
    const bool gone=s==st.end() || !c.ents.handle_for_id(it->first);
    bool keep=false;
    if (!gone) {
      const auto& e=s->second;
      keep=streaming::interested(recipient_distance({e.x,e.y,e.z}),it->second.type==EntityType::Vehicle,true);
      // A seated actor must not vanish at the shorter foot-ped radius.
      if (!keep && it->second.type==EntityType::Ped && n::DoesCharExist(it->second.handle) && n::IsCharInAnyCar(it->second.handle)) {
        const auto car=c.ents.id_for_handle(n::StoreCarCharIsInNoSave(it->second.handle),EntityType::Vehicle);
        keep=car && g_tracked.contains(*car);
      }
    }
    if (gone || (!keep && !g_reconnect_grace)) {
      if (s!=st.end()) release(c,net,it->first,it->second,gone ? "gone" : "outside recipient interest");
      it=g_tracked.erase(it);
    } else ++it;
  }
  if (std::none_of(c.players.begin(),c.players.end(),[&](const auto& p){return p.id!=my_id;})) return;

  const auto peds=population::peds();
  for (const auto ped:peds)
    if (c.ents.protected_occupant(ped) && n::IsCharInAnyCar(ped)) c.player_cars.insert(n::StoreCarCharIsInNoSave(ped));
  auto car_pool=population::snapshot(population::Kind::Vehicle);
  const unsigned car_limit=session_settings::current().car_budget; // fingerprint fallback must never bypass the sparse cap
  auto cars=std::move(car_pool.handles);
  // Safe fallback if a version fingerprint fails; never fabricate pool handles.
  if (cars.empty()) for (const auto& p:c.players) if (p.id!=my_id)
    for (int i=0;i<kCarTries;++i) if (const auto car=random_car(p.pos,kRegisterM)) cars.push_back(car);
  for (const auto ped:peds) if (n::IsCharInAnyCar(ped)) cars.push_back(n::StoreCarCharIsInNoSave(ped));
  std::sort(cars.begin(),cars.end()); cars.erase(std::unique(cars.begin(),cars.end()),cars.end());
  struct CarCandidate { n::Vehicle handle; float distance; bool police; };
  std::vector<CarCandidate> candidates;
  for (const auto car:cars) {
    if (!free_car(c,car)) continue;
    const auto d=recipient_distance(n::GetCarCoordinates(car));
    bool police=false;
    if (streaming::interested(d,true,false) && selected_car(car,police)) candidates.push_back({car,d,police});
  }
  std::stable_sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.police!=b.police ? a.police>b.police : a.distance<b.distance;});
  unsigned ordinary_count=0,police_count=0;
  for (const auto& [id,t]:g_tracked) if (t.type==EntityType::Vehicle) ++(t.police ? police_count : ordinary_count);
  int added=0;
  for (const auto& candidate:candidates) {
    if (added>=kMaxNewPerScan || count_of(EntityType::Vehicle)>=car_limit) break;
    auto& count=candidate.police ? police_count : ordinary_count;
    if (count>=(candidate.police ? streaming::police_slots : car_limit-streaming::police_slots)) continue;
    const auto car=candidate.handle;
    if (!shareable_occupants(c,car)) continue;
    if (const auto model=n::GetCarModel(car); model && track(c,net,car,EntityType::Vehicle,model,candidate.police)) {
      ++added;++count;
      track_occupants(c,net,car,added);
    }
  }
  // Finish occupants before unrelated foot traffic consumes the scan budget.
  for (const auto& [id,t]:g_tracked)
    if (t.type==EntityType::Vehicle && n::DoesVehicleExist(t.handle)) track_occupants(c,net,t.handle,added);
  struct PedCandidate { n::Ped handle; float distance; bool police; };
  std::vector<PedCandidate> foot;
  for (const auto ped:peds) {
    if (!free_ped(c,ped) || n::IsCharInAnyCar(ped)) continue;
    const auto d=recipient_distance(n::GetCharCoordinates(ped));
    if (!streaming::interested(d,false,false)) continue;
    std::uint32_t type=0; n::invoke(0x18F477E1,ped,&type);
    foot.push_back({ped,d,type==6});
  }
  std::stable_sort(foot.begin(),foot.end(),[](const auto& a,const auto& b){
    if (a.distance<=streaming::near_m && b.distance>streaming::near_m) return true;
    if (b.distance<=streaming::near_m && a.distance>streaming::near_m) return false;
    return a.police!=b.police ? a.police>b.police : a.distance<b.distance;
  });
  for (const auto& p:foot) {
    if (added>=kMaxNewPerScan || count_of(EntityType::Ped)>=kMaxPeds) break;
    if (const auto model=n::GetCharModel(p.handle); model && track(c,net,p.handle,EntityType::Ped,model)) ++added;
  }
  if (added) log::info("Ambient discovery: +{} candidates ({} published peds, {} cars), vehicle interest {}m / release {}m",
                      added,count_of(EntityType::Ped),count_of(EntityType::Vehicle),streaming::vehicle_enter_m,streaming::vehicle_leave_m);
}

// ---------------------------------------------------------------- joiner

// Never delete a local car or pedestrian. In overlapping streamed areas only,
// choose one source of NEW random traffic once ordinary shared cars exist.
// Parked-car density and ped density remain entirely owned by the game.
bool g_random_source_remote=false;
void random_source(bool remote) {
  if (remote || g_random_source_remote) n::invoke(0x073505E0 /* SET_RANDOM_CAR_DENSITY_MULTIPLIER */,remote ? 0.0f : 1.0f);
  g_random_source_remote=remote;
}
std::uint32_t g_parked_poll=0;std::size_t g_parked_cursor=0;
void observe_parked(Ctx& c,std::uint32_t now,std::uint8_t my_id,bool hosting,net::Session& net) {
  if (now-g_parked_poll<200) return;
  g_parked_poll=now;
  const auto ped=c.ents.player_ped ? c.ents.player_ped(my_id) : 0;
  if (!ped || !n::DoesCharExist(ped)) return;
  const auto pos=n::GetCharCoordinates(ped);
  const auto cars=population::vehicles();
  if (cars.empty()) return;
  for (std::size_t i=0;i<std::min<std::size_t>(12,cars.size());++i) {
    const auto car=cars[g_parked_cursor++%cars.size()];
    if (!car || !n::DoesVehicleExist(car) || c.player_cars.contains(car) || c.ents.id_for_handle(car,EntityType::Vehicle)) continue;
    if (n::GetDriverOfCar(car) || n::invoke<bool>(kIsCarAMissionCar,car) || dist(pos,n::GetCarCoordinates(car))>=39.0f) continue;
    if (n::HasCarBeenDamagedByChar(car,ped) && shareable_occupants(c,car))
      c.ents.register_vehicle(car,my_id,hosting,net); // token idempotency/retry; full post-hit baseline
  }
}

} // namespace

std::size_t shared_count() { return g_tracked.size(); }

void tick(std::uint32_t now_ms, bool in_session, bool hosting, bool enabled, std::uint8_t my_id,
          const std::vector<PlayerPos>& players, EntitySync& ents, net::Session& net) {
  if (!in_session) { // EntitySync::clear() has dealt with the entities
    random_source(false);g_parked_poll=0;g_parked_cursor=0;
    g_tracked.clear();
    g_ped_discovery.clear(); g_host_frame=0;
    g_discovered=g_committed=g_vanished=g_model_changed=g_ineligible=g_outside=0;g_discovery_report=0;
    g_had_partner = g_reconnect_grace = false;
    g_last_partner_seen = 0;
    police::tick(false, false, false, false, net);
    g_last_scan = 0;
    return;
  }
  Ctx c = make_ctx(ents, players);
  if (hosting) {
    ++g_host_frame;
    police::tick(true, true, enabled, true, net);
    if (!enabled) {
      g_ped_discovery.clear();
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
    // A native pool slot observed in frame N is only a candidate. If the exact
    // reference is gone in N+1, cancel locally: NO network ID/Create/Delete,
    // NO replica factory, NO HP buffer on an already-transient source.
    if (partner_present) observe_parked(c,now_ms,my_id,true,net);
    if (partner_present) commit_ped_discovery(c,my_id,net);
    else g_ped_discovery.clear();
    if (now_ms-g_discovery_report>=5000) {
      g_discovery_report=now_ms;
      log::info("NPC source commit totals: observed {} published {} vanished-before-publish {} model-changed {} ineligible {} outside {} pending {} live {}",
          g_discovered,g_committed,g_vanished,g_model_changed,g_ineligible,g_outside,g_ped_discovery.size(),count_of(EntityType::Ped));
    }
    if (now_ms - g_last_scan >= kScanMs) {
      g_last_scan = now_ms;
      host_scan(c, my_id, net);
    }
    return;
  }

  if (enabled) observe_parked(c,now_ms,my_id,false,net);
  bool remote=g_random_source_remote && enabled;
  if (enabled && now_ms-g_last_scan>=kScanMs) {
    g_last_scan=now_ms;remote=false;
    const PlayerPos *host=nullptr,*me=nullptr;
    for (const auto& p:players) {if (p.id==net::kHostId) host=&p;if (p.id==my_id) me=&p;}
    if (host && me && dist(host->pos,me->pos)<streaming::vehicle_enter_m) {
      for (const auto& s:ents.status()) if (s.type==EntityType::Vehicle && s.spawned && !s.live && !s.police &&
          (s.id&0x800000u) && dist(me->pos,{s.x,s.y,s.z})<streaming::vehicle_enter_m) {remote=true;break;}
    }
  }
  random_source(remote);
  police::tick(true,false,enabled,false,net);
}

} // namespace ivc::sync::ambient
