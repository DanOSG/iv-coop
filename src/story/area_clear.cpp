#include "story/area_clear.h"

#include <windows.h>

#include <cmath>
#include <deque>
#include <set>

#include "core/log.h"
#include "game/native_hooks.h"
#include "game/natives.h"
#include "net/bytes.h"
#include "story/story_sync.h"

namespace ivc::story::area_clear {
namespace {
namespace n = natives;
using native_hooks::Call;

enum Kind : std::uint8_t { All = 0, Cars = 1, Cops = 2, Objects = 3 };

struct Area {
  std::uint8_t kind = All;
  float x = 0, y = 0, z = 0, r = 0;
  int idle_ticks = 0, ticks = 0;
};

// Same natives ambient_sync uses (hashes from there).
constexpr std::uint32_t kGetRandomCharInAreaOffsetNoSave = 0x6ED17CF8, kGetRandomCarInSphereNoSave = 0x0A7E36E5,
                        kIsPedAMissionPed = 0x05801768, kIsCarAMissionCar = 0x7A422E14, kIsThisPedAPlayer = 0x37C85316;
constexpr std::uint32_t kClearAreaOfObjects = 0x118A67C9;

// Model hashes are joaat of the lower-case model name (as the protagonist's 0x6F0783F5 = "player").
constexpr std::uint32_t joaat(const char* s) {
  std::uint32_t h = 0;
  for (; *s; ++s) {
    h += static_cast<std::uint32_t>(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s);
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3;
  h ^= h >> 11;
  h += h << 15;
  return h;
}
constexpr std::uint32_t kCopPeds[] = {joaat("M_Y_COP"), joaat("M_Y_COP_TRAFFIC"), joaat("M_M_FATCOP_01"),
                                      joaat("M_Y_STROOPER"), joaat("M_Y_SWAT"), joaat("M_Y_NHELIPILOT")};
constexpr std::uint32_t kCopCars[] = {joaat("POLICE"), joaat("POLICE2"), joaat("POLICE3"), joaat("POLICE4"),
                                      joaat("PSTOCKADE"), joaat("NSTOCKADE"), joaat("FBI"), joaat("NOOSE")};
template <std::size_t N>
bool in(const std::uint32_t (&a)[N], std::uint32_t m) {
  for (const auto v : a)
    if (v == m) return true;
  return false;
}

constexpr int kTriesPerTick = 16, kMaxTicks = 90, kIdleTicksToFinish = 3, kMaxJobs = 8;

bool g_hosting = false;
std::deque<Area> g_out;  // host: captured, sent from tick
std::deque<Area> g_jobs; // partner: running
Area g_last_sent[4];
DWORD g_last_sent_at[4] = {};

std::vector<std::uint8_t> encode(const Area& a) {
  net::Writer w;
  w.put(kMsg).put(std::uint8_t{0}).put(a.kind).put(a.x).put(a.y).put(a.z).put(a.r);
  return std::move(w.data());
}

void capture(const Call& c, Kind kind) {
  if (!g_hosting || !is_story_script(c.script)) return;
  Area a;
  a.kind = kind;
  a.x = c.arg<float>(0), a.y = c.arg<float>(1), a.z = c.arg<float>(2), a.r = c.arg<float>(3);
  if (!(a.r > 0.0f) || !(a.r < 2000.0f)) return;
  g_out.push_back(a);
}

float dist(const n::Vector3& a, float x, float y, float z) {
  return std::sqrt((a.x - x) * (a.x - x) + (a.y - y) * (a.y - y) + (a.z - z) * (a.z - z));
}

struct Ctx {
  sync::EntitySync& ents;
  std::set<n::Handle> player_peds;
  std::set<n::Vehicle> player_cars;
};

// Ours to delete: an ordinary local ped that is no player, puppet, mission ped or networked copy.
bool free_ped(const Ctx& c, n::Ped p) {
  if (!p || !n::DoesCharExist(p)) return false;
  if (c.player_peds.contains(p) || n::invoke<bool>(kIsThisPedAPlayer, p) || n::invoke<bool>(kIsPedAMissionPed, p)) return false;
  return !c.ents.id_for_handle(p);
}
bool free_car(const Ctx& c, n::Vehicle v) {
  if (!v || !n::DoesVehicleExist(v) || c.player_cars.contains(v) || n::invoke<bool>(kIsCarAMissionCar, v)) return false;
  return !c.ents.id_for_handle(v);
}

// One slice of a clear; returns how many it deleted.
int step(const Ctx& c, const Area& a) {
  int deleted = 0;
  const n::Vector3 at{a.x, a.y, a.z};
  const bool peds = a.kind == All || a.kind == Cops, cars = a.kind == All || a.kind == Cars || a.kind == Cops;
  for (int i = 0; i < kTriesPerTick; ++i) {
    if (peds) {
      n::Ped p = 0;
      n::invoke(kGetRandomCharInAreaOffsetNoSave, a.x, a.y, a.z, a.r, a.r, a.r, &p);
      if (free_ped(c, p) && dist(n::GetCharCoordinates(p), a.x, a.y, a.z) <= a.r &&
          (a.kind != Cops || in(kCopPeds, n::GetCharModel(p)))) {
        if (n::IsCharInAnyCar(p)) {
          const n::Vehicle v = n::StoreCarCharIsInNoSave(p);
          if (c.player_cars.contains(v)) continue;
        }
        n::DeleteChar(p);
        ++deleted;
      }
    }
    if (cars) {
      n::Vehicle v = 0;
      n::invoke(kGetRandomCarInSphereNoSave, a.x, a.y, a.z, a.r, 0u, false, &v);
      if (free_car(c, v) && dist(n::GetCarCoordinates(v), a.x, a.y, a.z) <= a.r &&
          (a.kind != Cops || in(kCopCars, n::GetCarModel(v)))) {
        n::Ped driver = n::GetDriverOfCar(v);
        if (driver && n::DoesCharExist(driver)) {
          if (!free_ped(c, driver)) continue; // a player, puppet or mission ped is driving: leave it
          n::DeleteChar(driver);
        }
        n::DeleteCar(v);
        ++deleted;
      }
    }
  }
  return deleted;
}

void clear_objects(sync::EntitySync& ents, const Area& a) {
  for (const auto& s : ents.status())
    if (s.type == sync::EntityType::Object && dist({s.x, s.y, s.z}, a.x, a.y, a.z) < a.r + 5.0f) {
      log::info("Area clear: objects within {:.0f} m of ({:.0f},{:.0f}) skipped, networked object {} is there", a.r, a.x, a.y, s.id);
      return;
    }
  n::invoke(kClearAreaOfObjects, a.x, a.y, a.z, a.r);
}

} // namespace

void register_hooks() {
  using native_hooks::on;
  on(0x27722942, "CLEAR_AREA", [](const Call& c) { capture(c, All); });
  on(0x24367E48, "CLEAR_AREA_OF_CARS", [](const Call& c) { capture(c, Cars); });
  on(0x5F182E21, "CLEAR_AREA_OF_COPS", [](const Call& c) { capture(c, Cops); });
  on(kClearAreaOfObjects, "CLEAR_AREA_OF_OBJECTS", [](const Call& c) { capture(c, Objects); });
}

void tick(bool in_session, bool hosting, sync::EntitySync& ents, const std::vector<sync::PlayerPos>& players,
          net::Session& net) {
  g_hosting = in_session && hosting;
  if (!in_session) {
    clear();
    return;
  }
  const DWORD now = GetTickCount();
  if (hosting) {
    // A script that repeats the same clear every frame is sent once a second.
    while (!g_out.empty()) {
      const Area a = g_out.front();
      g_out.pop_front();
      const Area& l = g_last_sent[a.kind];
      const bool same = std::abs(l.x - a.x) < 1.0f && std::abs(l.y - a.y) < 1.0f && std::abs(l.z - a.z) < 2.0f &&
                        std::abs(l.r - a.r) < 0.5f;
      // ...and any clears at most 4 times a second per kind (a script alternating areas, or chasing a moving one).
      const DWORD since = now - g_last_sent_at[a.kind];
      if (g_last_sent_at[a.kind] && (since < 250 || (same && since < 1000))) continue;
      g_last_sent[a.kind] = a, g_last_sent_at[a.kind] = now;
      net.send_game(encode(a), true);
    }
    return;
  }
  g_out.clear();
  if (g_jobs.empty()) return;
  Ctx c{ents, {}, {}};
  for (const sync::PlayerPos& p : players) {
    const n::Ped ped = ents.player_ped ? ents.player_ped(p.id) : 0;
    if (!ped || !n::DoesCharExist(ped)) continue;
    c.player_peds.insert(ped);
    if (n::IsCharInAnyCar(ped)) c.player_cars.insert(n::StoreCarCharIsInNoSave(ped));
  }
  for (auto it = g_jobs.begin(); it != g_jobs.end();) {
    if (it->kind == Objects) {
      clear_objects(ents, *it);
      it = g_jobs.erase(it);
      continue;
    }
    const int deleted = step(c, *it);
    it->idle_ticks = deleted ? 0 : it->idle_ticks + 1;
    if (deleted) log::info("Area clear: removed {} local entities near ({:.0f},{:.0f}) r={:.0f}", deleted, it->x, it->y, it->r);
    it = (it->idle_ticks >= kIdleTicksToFinish || ++it->ticks >= kMaxTicks) ? g_jobs.erase(it) : std::next(it);
  }
}

void on_message(const net::GameMessage& m) {
  if (m.from != net::kHostId) return;
  net::Reader r(m.data);
  std::uint8_t type, sender;
  Area a;
  if (!r.get(type) || !r.get(sender) || !r.get(a.kind) || !r.get(a.x) || !r.get(a.y) || !r.get(a.z) || !r.get(a.r)) return;
  if (a.kind > Objects || !(a.r > 0.0f) || !(a.r < 2000.0f)) return;
  if (g_jobs.size() >= kMaxJobs) g_jobs.pop_front();
  g_jobs.push_back(a);
}

void clear() {
  g_out.clear();
  g_jobs.clear();
  for (auto& a : g_last_sent) a = Area{};
  for (auto& t : g_last_sent_at) t = 0;
  g_hosting = false;
}

} // namespace ivc::story::area_clear
