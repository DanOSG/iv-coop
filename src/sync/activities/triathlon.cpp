#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/episode.h"
#include "game/natives.h"
#include "game/phone.h"
#include "net/bytes.h"
#include "net/protocol.h"
#include "sync/activities/activities.h"
#include "sync/activities/tbogt.h"
#include "sync/activities/triathlon.h"
#include "sync/activity_seats.h"

// TBoGT's three "races" (racesplauncher -> racesp) are all one mixed race, race type 7: the host skydives from a helicopter
// (checkpoint leg 1: land in the water), races a speedboat (leg 2) and then a car (leg 3). The script knows exactly four
// racers (the host and three AI parachuting peds); the AI skydivers, the parachute table g_U2692 and the boats and cars
// built for the four slots are script and engine state this mod cannot take over blind (docs/activities/
// tbogt_fights_drugwars_triathlon.md, section 3). So partners race *beside* the script's four, tracked here:
//   - up to three partners near the start when the grid is populated (stage 0, sub-stage 5) are entered;
//   - they skip the dive: when the host lands (the host's next checkpoint index reaches 1) each gets a boat of its slot's model
//     at its slot's boat spot, built by the partner's own game (message 85, like roadrash.cpp's grid bikes), and sits in it;
//   - their progress is the script's own checkpoint list (found in the statics), a checkpoint counting within 20 m in order
//     (one skipped checkpoint tolerated); on the first leg-3 checkpoint they get the car of their slot's model at the car spot;
//   - the host and the AI racers' progress is read from the script's racer array; places = finish time, then checkpoint, then
//     distance. The script ends the race when anyone it knows finishes (or a wreck), and the places are then handed out.
namespace ivc::activities::triathlon {
namespace {
namespace n = natives;

constexpr std::uint8_t kMsg = tbogt::kMsgTriathlon;
enum Kind : std::uint8_t { KEnter = 0, KVehicle = 1, KResult = 2, KEnd = 3, KDone = 4 };

constexpr std::uint32_t kSetCarHeading = 0x75E40528, kSetCarOnGroundProperly = 0x0E717E98, kRequestCollisionAt = 0x12ED0BC9,
                        kLoadScene = 0x39F62BFB, kMarkCarNoLongerNeeded = 0x20C76FD1;

// racesp statics (racesp.txt; l_U<n> = statics[n]; race struct l_U877, field _fU<b> = word 877 + b / 4)
constexpr int kWords = 1300;
constexpr int kRadiusWord = 42;                     // l_U42 = 20.0, the checkpoint radius (:44)
constexpr int kStage = 874, kSubStage = 875;        // 0 grid / countdown, 1 running, 2 cleanup; 5 = grid populated
constexpr int kRaceCheckpoints = 1083, kRaceLaps = 1084, kRaceRacers = 1085, kRaceIndex = 1089, kRaceType = 1090;
constexpr int kPlayerSlotWord = 1128, kArrayCount = 1129;
constexpr int kFPed = 0, kFModel = 3, kFCheck = 13, kFDist = 17, kFStatus = 18;
constexpr int kPlayerSlot = 3, kSlots = 4, kMixedType = 7, kMaxEntrants = 3;
constexpr std::int32_t kPlayerCarModel = 1063483177;
constexpr std::int32_t kBoatModels[3] = {-1205801634, -1731432653, 861409633};   // sub_42024 :4626-4638, slots 0-2
constexpr std::int32_t kCarModels[3] = {1063483177, -1696146015, -591610296};   // sub_43103 :4716-4728
constexpr float kBehind = 8.0f;                      // entrants' vehicles sit this far behind their slot's spot
constexpr int kBoatLeg = 2, kCarLeg = 3;

struct Spot {
  float x, y, z, heading;
};
struct Def {
  int index;            // l_U877._fU848
  n::Vector3 first;     // first checkpoint (sub_14165 :2572, 2624, 2686)
  Spot boat[4], car[4]; // _fU928/_fU980 and _fU856/_fU908
};
constexpr Def kDefs[] = {
    {7, {-973.68f, 587.86f, 0.93f},
     {{-985.2184f, 589.0192f, 0.3101f, 213.7718f}, {-977.2184f, 589.0192f, 0.3101f, 213.5303f},
      {-968.2184f, 590.0192f, 0.3101f, 213.8127f}, {-972.2184f, 587.0192f, 0.3101f, 213.0f}},
     {{-869.7635f, 1805.99f, 0.9666f, 142.6707f}, {-870.7635f, 1792.99f, 0.9666f, 142.6684f},
      {-866.7634f, 1810.99f, 0.9666f, 142.8178f}, {-862.7634f, 1804.99f, 0.9666f, 142.8617f}}},
    {8, {304.69f, 178.86f, 0.0f},
     {{304.69f, 178.86f, 0.0f, 0.9036f}, {296.4868f, 178.86f, 0.0f, 0.7718f}, {292.4868f, 178.86f, 0.0f, 0.7718f},
      {287.4868f, 178.86f, 0.0f, 0.9966f}},
     {{1118.758f, 2012.389f, 5.4264f, 270.83f}, {1124.758f, 2006.389f, 5.4264f, 270.83f},
      {1109.758f, 2009.389f, 3.4264f, 270.83f}, {1107.758f, 2014.389f, 3.4264f, 270.83f}}},
    {9, {234.3684f, 1555.323f, 0.0f},
     {{243.3684f, 1559.323f, 0.0f, 202.7718f}, {220.3684f, 1540.323f, 0.0f, 202.7718f},
      {225.3684f, 1550.323f, 0.0f, 202.7718f}, {233.3684f, 1559.323f, 0.0f, 202.9966f}},
     {{1401.862f, 1037.187f, 5.6757f, 170.6707f}, {1404.862f, 1036.187f, 5.3676f, 170.6707f},
      {1405.862f, 1040.187f, 5.1757f, 170.6707f}, {1402.31f, 1042.187f, 5.1757f, 170.6707f}}},
};

struct Entrant {
  std::uint8_t id = 0;
  DWORD missing_since = 0; // their puppet went missing (a respawn takes a moment): gone after 1.5 s
  std::string name;
  int slot = 0;
  int vehicle_leg = 0; // 0 none yet, 2 boat given, 3 car given
  int idx = 1;         // the next checkpoint
  bool joined = false, finished = false, gone = false;
  DWORD t_join = 0, t_finish = 0;
  float dist = 0;
};

enum class Mode { Idle, Vanilla, Waiting, Racing } g_mode = Mode::Idle;
std::int32_t* g_st = nullptr;
const Def* g_def = nullptr;
int g_base0 = 0, g_stride = 0, g_cp0 = 0, g_leg0 = 0, g_count = 0;
float g_radius = 20.0f;
std::vector<std::uint8_t> g_candidates;
std::vector<Entrant> g_entrants;
std::vector<Player> g_players;
std::uint8_t g_my_id = 0;
DWORD g_start_at = 0;
bool g_boats_given = false;
DWORD g_script_finish[kSlots] = {};
struct Row {
  std::string name;
  bool finished = false;
  DWORD t = 0;
  int idx = 0;
  float dist = 0;
  std::uint8_t id = 0xFF; // entrant session id, 0xFF for the script's racers
};

float as_float(std::int32_t v) {
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}
bool readable_range(const void* p, std::size_t bytes) {
  const auto* a = static_cast<const std::uint8_t*>(p);
  const auto* end = a + bytes;
  while (a < end) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(a, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (!(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) || (mbi.Protect & PAGE_GUARD)) return false;
    a = static_cast<const std::uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
  }
  return true;
}
std::int32_t& st(int word) { return g_st[word]; }
std::int32_t& field(int slot, int f) { return g_st[g_base0 + g_stride * slot + f]; }
n::Vector3 cp(int i) { return {as_float(st(g_cp0 + 3 * i)), as_float(st(g_cp0 + 3 * i + 1)), as_float(st(g_cp0 + 3 * i + 2))}; }
int leg(int i) { return st(g_leg0 + i); }

net::Writer msg(std::uint8_t kind, std::uint8_t target) {
  net::Writer w;
  w.put(kMsg).put(g_my_id).put(kind).put(target);
  return w;
}

const Player* player_of(std::uint8_t id) {
  for (const Player& p : g_players)
    if (p.id == id) return &p;
  return nullptr;
}

const char* ordinal(int p) {
  static const char* k[] = {"0th", "1st", "2nd", "3rd", "4th", "5th", "6th", "7th"};
  return p >= 1 && p <= 7 ? k[p] : "?";
}

// ---- finding the layout

bool close3(const n::Vector3& a, const n::Vector3& b) {
  return std::fabs(a.x - b.x) < 0.02f && std::fabs(a.y - b.y) < 0.02f && std::fabs(a.z - b.z) < 0.02f;
}

bool fingerprint(std::string& why) {
  if (!readable_range(g_st, kWords * sizeof(std::int32_t))) return why = "statics not readable", false;
  if (st(kPlayerSlotWord) != kPlayerSlot) return why = "player slot word", false;
  if (st(kArrayCount) != kSlots || st(kRaceRacers) != kSlots) return why = "not a 4-racer race", false;
  if (st(kRaceType) != kMixedType) return why = std::format("race type {} is not the mixed race", st(kRaceType)), false;
  g_count = st(kRaceCheckpoints);
  if (g_count < 10 || g_count > 50 || st(kRaceLaps) != 1) return why = "checkpoint/lap counts", false;
  const n::Ped me = host_ped();
  if (!me) return why = "no player", false;
  // The racer element size isn't in the decompile; find it from the player slot (roadrash.cpp does the same).
  int found = 0;
  for (int base0 : {1130, 1129})
    for (int stride = 19; stride <= 24; ++stride) {
      const int b = base0 + stride * kPlayerSlot;
      if (b + kFStatus >= kWords) continue;
      if (st(b + kFPed) == me && st(b + kFModel) == kPlayerCarModel) {
        g_base0 = base0, g_stride = stride;
        ++found;
      }
    }
  if (found != 1) return why = std::format("racer element size not unique ({} matches)", found), false;
  // The checkpoint list: the first vec3 equals one of the three known races' first checkpoint.
  g_def = nullptr;
  g_cp0 = 0;
  for (int b = 878; b <= 892 && !g_def; ++b) {
    const n::Vector3 v{as_float(st(b)), as_float(st(b + 1)), as_float(st(b + 2))};
    for (const Def& d : kDefs)
      if (st(kRaceIndex) == d.index && close3(v, d.first)) {
        g_def = &d, g_cp0 = b;
        break;
      }
  }
  if (!g_def) return why = "checkpoint list / race index not recognised", false;
  // The leg list follows it: 1, 2, 2 ... and the last one is the car leg.
  g_leg0 = 0;
  for (int l = g_cp0 + 3 * 50 - 6; l <= g_cp0 + 3 * 50 + 8 && !g_leg0; ++l)
    if (l + g_count < kWords && st(l) == 1 && st(l + 1) == 2 && st(l + 2) == 2 && st(l + g_count - 1) == kCarLeg) g_leg0 = l;
  if (!g_leg0) return why = "leg list not found", false;
  const float r = as_float(st(kRadiusWord));
  g_radius = r >= 5.0f && r <= 60.0f ? r : 20.0f;
  return true;
}

// ---- standings

// The script's four racers, read while its statics are alive (the end of the race is seen after they are gone).
Row g_script_rows[kSlots];
bool g_script_rows_valid = false;

void snapshot_script(const Frame& f) {
  const DWORD now = GetTickCount();
  for (int s = 0; s < kSlots; ++s) {
    Row& r = g_script_rows[s];
    if (s == kPlayerSlot) {
      r.name = "You";
      for (const Player& p : f.players)
        if (p.id == f.my_id && !p.name.empty()) r.name = p.name;
    } else {
      r.name = std::format("AI racer {}", s + 1);
    }
    r.idx = field(s, kFCheck);
    r.dist = as_float(field(s, kFDist));
    const bool done = field(s, kFStatus) == 5 || (s == kPlayerSlot && r.idx >= g_count - 1 && r.dist < 40.0f && r.dist > 0.0f);
    if (done && !g_script_finish[s]) g_script_finish[s] = now;
    r.finished = g_script_finish[s] != 0;
    r.t = g_script_finish[s];
  }
  g_script_rows_valid = true;
}

std::vector<Row> standings() {
  std::vector<Row> rows;
  if (g_script_rows_valid)
    for (const Row& r : g_script_rows) rows.push_back(r);
  for (const Entrant& e : g_entrants) {
    if (!e.joined || e.gone) continue;
    Row r;
    r.name = e.name, r.finished = e.finished, r.t = e.t_finish, r.idx = e.idx, r.dist = e.dist, r.id = e.id;
    rows.push_back(std::move(r));
  }
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    if (a.finished != b.finished) return a.finished;
    if (a.finished) return a.t < b.t;
    if (a.idx != b.idx) return a.idx > b.idx;
    return a.dist < b.dist;
  });
  return rows;
}

int place_of(const std::vector<Row>& rows, std::uint8_t id) {
  for (std::size_t i = 0; i < rows.size(); ++i)
    if (rows[i].id == id) return static_cast<int>(i) + 1;
  return 0;
}

std::string table(const std::vector<Row>& rows) {
  std::string t;
  for (std::size_t i = 0; i < rows.size(); ++i) t += std::format("{}{}. {}", i ? ", " : "", i + 1, rows[i].name);
  return t;
}

// ---- vehicles for the entrants

n::Vector3 behind(const Spot& s) {
  const float h = s.heading * 3.14159265f / 180.0f;
  return {s.x + std::sin(h) * kBehind, s.y - std::cos(h) * kBehind, s.z};
}

void give_vehicle(Entrant& e, int leg_type) {
  const Spot& s = leg_type == kBoatLeg ? g_def->boat[e.slot] : g_def->car[e.slot];
  const n::Vector3 at = behind(s);
  const std::int32_t model = leg_type == kBoatLeg ? kBoatModels[e.slot] : kCarModels[e.slot];
  auto w = msg(KVehicle, e.id);
  w.put(static_cast<std::uint8_t>(leg_type)).put(static_cast<std::uint32_t>(model)).put(at.x).put(at.y).put(at.z).put(s.heading);
  tbogt::queue(std::move(w));
  e.vehicle_leg = leg_type;
  log::info("Triathlon: {} gets a {} in slot {}", e.name, leg_type == kBoatLeg ? "boat" : "car", e.slot);
}

void send_results(bool finished_any) {
  const std::vector<Row> rows = standings();
  const std::string text = std::format("Triathlon {}: {}", finished_any ? "results" : "over", table(rows));
  phone::notify(text);
  log::info("Triathlon: {}", text);
  for (const Entrant& e : g_entrants) {
    if (!e.joined) {
      tbogt::queue(msg(KEnd, e.id));
      continue;
    }
    const int pos = place_of(rows, e.id);
    auto w = msg(KResult, e.id);
    w.put(static_cast<std::uint8_t>(pos)).put(static_cast<std::uint8_t>(rows.size()))
        .put(static_cast<std::uint8_t>(e.finished ? 1 : 0)).put(static_cast<std::uint8_t>(rows.size()));
    for (const Row& r : rows) w.put(r.id).put(net::make_name(r.name));
    tbogt::queue(std::move(w));
  }
}

void end_run(bool statics_gone) {
  if (g_mode == Mode::Racing && statics_gone) {
    bool any = false;
    for (int s = 0; s < kSlots; ++s) any = any || g_script_finish[s] != 0;
    for (const Entrant& e : g_entrants) any = any || e.finished;
    send_results(any);
  } else if (g_mode == Mode::Racing) {
    for (const Entrant& e : g_entrants) tbogt::queue(msg(KEnd, e.id));
  }
  g_entrants.clear();
  g_candidates.clear();
  g_def = nullptr;
  g_boats_given = false;
  g_script_rows_valid = false;
  std::fill(std::begin(g_script_finish), std::end(g_script_finish), DWORD{0});
  g_st = nullptr;
  g_mode = Mode::Idle;
}

void take_over(const Frame& f) {
  g_entrants.clear();
  for (std::uint8_t id : g_candidates) {
    if (static_cast<int>(g_entrants.size()) >= kMaxEntrants) break;
    const Player* p = player_of(id);
    if (!p || p->id == f.my_id || !p->ped || !n::DoesCharExist(p->ped)) continue;
    Entrant e;
    e.id = id, e.name = p->name.empty() ? std::format("Player {}", id) : p->name, e.slot = static_cast<int>(g_entrants.size());
    g_entrants.push_back(e);
  }
  if (g_entrants.empty()) {
    log::info("Triathlon: nobody else at the start; vanilla race");
    g_mode = Mode::Vanilla;
    return;
  }
  for (const Entrant& e : g_entrants) {
    tbogt::queue(msg(KEnter, e.id));
    log::info("Triathlon: {} is entered (slot {}, race {}, {} checkpoints)", e.name, e.slot, g_def->index, g_count);
  }
  g_boats_given = false;
  g_script_rows_valid = false;
  g_start_at = 0;
  g_mode = Mode::Racing;
}

void race_tick(const Frame& f) {
  const DWORD now = GetTickCount();
  if (st(kPlayerSlotWord) != kPlayerSlot || st(kArrayCount) != kSlots) {
    log::warn("Triathlon: unexpected statics mid-race; leaving it to the script");
    for (const Entrant& e : g_entrants) tbogt::queue(msg(KEnd, e.id));
    g_entrants.clear();
    g_mode = Mode::Vanilla;
    return;
  }
  snapshot_script(f);
  if (st(kStage) >= 1 && !g_start_at) g_start_at = now;
  // The host lands in the water (the next checkpoint is the first boat checkpoint): the entrants join with their boats.
  if (st(kStage) >= 1 && !g_boats_given && field(kPlayerSlot, kFCheck) >= 1) {
    g_boats_given = true;
    for (Entrant& e : g_entrants) {
      const Player* p = player_of(e.id);
      if (!p || !p->ped || !n::DoesCharExist(p->ped)) {
        e.gone = true;
        continue;
      }
      give_vehicle(e, kBoatLeg);
      e.joined = true, e.idx = 1, e.t_join = now;
      tbogt::send_text(e.id, "Triathlon: the host has landed. Race the boats, then the cars!");
    }
  }
  for (Entrant& e : g_entrants) {
    if (!e.joined || e.finished || e.gone) continue;
    const Player* p = player_of(e.id);
    if (!p || !p->ped || !n::DoesCharExist(p->ped)) {
      if (!e.missing_since) e.missing_since = GetTickCount();
      if (!p || GetTickCount() - e.missing_since > 1500) {
        e.gone = true;
        log::info("Triathlon: {} left the race", e.name);
      }
      continue;
    }
    e.missing_since = 0;
    const n::Vector3 me = n::GetCharCoordinates(p->ped);
    const auto reached = [&](int i) {
      const n::Vector3 c = cp(i);
      return std::hypot(me.x - c.x, me.y - c.y) <= g_radius && std::fabs(me.z - c.z) <= 40.0f;
    };
    if (reached(e.idx)) ++e.idx;
    else if (e.idx + 1 < g_count && reached(e.idx + 1)) e.idx += 2;
    if (e.idx >= g_count) {
      e.finished = true, e.t_finish = now;
      const std::vector<Row> rows = standings();
      const int pos = place_of(rows, e.id);
      auto w = msg(KDone, e.id);
      w.put(static_cast<std::uint8_t>(pos)).put(static_cast<std::uint8_t>(rows.size()));
      tbogt::queue(std::move(w));
      phone::notify(std::format("Triathlon: {} finished {}.", e.name, ordinal(pos)));
      log::info("Triathlon: {} finished {} of {}", e.name, ordinal(pos), rows.size());
      continue;
    }
    const n::Vector3 c = cp(e.idx);
    e.dist = std::hypot(me.x - c.x, me.y - c.y);
    if (e.vehicle_leg == kBoatLeg && leg(e.idx) == kCarLeg) give_vehicle(e, kCarLeg);
  }
}

} // namespace

void register_hooks() {}

void host_tick(const Frame& f) {
  g_my_id = f.my_id;
  g_players = f.players;
  std::int32_t* now_st = activity_seats::statics("racesp");
  if (episode::current() != episode::Id::TBoGT) now_st = nullptr;
  if (!now_st) {
    if (g_mode == Mode::Racing) end_run(true);
    g_mode = Mode::Idle;
    g_st = nullptr;
    return;
  }
  if (now_st != g_st) { // a new race script
    if (g_mode == Mode::Racing) end_run(true);
    g_st = now_st;
    g_mode = Mode::Waiting;
    g_candidates.clear();
  }
  if (g_mode == Mode::Vanilla) return;
  if (g_mode == Mode::Waiting) {
    for (const Player* p : partners_near(f, 60.0f))
      if (std::find(g_candidates.begin(), g_candidates.end(), p->id) == g_candidates.end()) g_candidates.push_back(p->id);
    if (!readable_range(g_st, kWords * sizeof(std::int32_t))) return;
    if (st(kStage) != 0 || st(kSubStage) != 5) {
      if (st(kStage) != 0) {
        log::info("Triathlon: the race was already running; vanilla");
        g_mode = Mode::Vanilla;
      }
      return;
    }
    // Only the mixed race (type 7): TBoGT's race circles start nothing else.
    if (st(kRaceType) != kMixedType) {
      g_mode = Mode::Vanilla;
      return;
    }
    std::string why;
    if (!fingerprint(why)) {
      log::warn("Triathlon: racesp statics don't match the expected layout ({}); vanilla race", why);
      g_mode = Mode::Vanilla;
      return;
    }
    take_over(f);
    return;
  }
  race_tick(f);
}

// ---- partner

namespace {
struct Order {
  bool have = false;
  int leg = 0;
  std::uint32_t model = 0;
  n::Vector3 at{};
  float heading = 0;
  DWORD since = 0;
  bool scene = false;
};
Order g_order;
n::Vehicle g_my_vehicle = 0;
std::uint8_t g_client_id = 0;
bool g_have_origin = false;
n::Vector3 g_origin{};

void release_vehicle() {
  if (g_my_vehicle && n::DoesVehicleExist(g_my_vehicle)) n::invoke(kMarkCarNoLongerNeeded, &g_my_vehicle);
  g_my_vehicle = 0;
}

// Back to where we were when the boat was built.
void go_home() {
  const n::Ped me = host_ped();
  if (me && g_have_origin) {
    n::invoke(kRequestCollisionAt, g_origin.x, g_origin.y, g_origin.z);
    n::invoke(kLoadScene, g_origin.x, g_origin.y, g_origin.z);
    n::WarpCharFromCarToCoord(me, g_origin);
  }
  g_have_origin = false;
  g_order.have = false;
  release_vehicle();
}
} // namespace

void client_tick(std::uint8_t my_id) {
  g_client_id = my_id;
  if (tbogt::is_host_now() || !g_order.have) return;
  const DWORD now = GetTickCount();
  if (now - g_order.since > 20000) { // the model never loaded
    g_order.have = false;
    return;
  }
  const n::Ped me = host_ped();
  if (!me) return;
  if (!g_order.scene) {
    n::invoke(kRequestCollisionAt, g_order.at.x, g_order.at.y, g_order.at.z);
    n::invoke(kLoadScene, g_order.at.x, g_order.at.y, g_order.at.z);
    g_order.scene = true;
  }
  n::RequestModel(g_order.model);
  if (!n::HasModelLoaded(g_order.model)) return;
  if (!g_have_origin) g_origin = n::GetCharCoordinates(me), g_have_origin = true;
  if (n::IsCharInAnyCar(me)) n::WarpCharFromCarToCoord(me, n::GetCharCoordinates(me));
  release_vehicle();
  const n::Vehicle car = n::CreateCar(g_order.model, g_order.at);
  n::MarkModelAsNoLongerNeeded(g_order.model);
  const int leg_type = g_order.leg;
  const float heading = g_order.heading;
  g_order.have = false;
  if (!car) return;
  n::invoke(kSetCarHeading, car, heading);
  if (leg_type == kCarLeg) n::invoke(kSetCarOnGroundProperly, car);
  n::WarpCharIntoCar(me, car);
  n::SetCarEngineOn(car, true, true);
  g_my_vehicle = car;
  log::info("Triathlon: in the {}", leg_type == kBoatLeg ? "boat" : "car");
}

void on_message(const net::GameMessage& m) {
  if (m.from != net::kHostId || tbogt::is_host_now()) return;
  net::Reader r(m.data);
  std::uint8_t type, sender, kind, target;
  if (!r.get(type) || !r.get(sender) || !r.get(kind) || !r.get(target)) return;
  if (target != g_client_id) return;
  switch (kind) {
    case KEnter:
      phone::notify("Triathlon: you're entered. You join the race when the host has landed.");
      break;
    case KVehicle: {
      Order o;
      std::uint8_t leg_type;
      if (!r.get(leg_type) || !r.get(o.model) || !r.get(o.at.x) || !r.get(o.at.y) || !r.get(o.at.z) || !r.get(o.heading)) return;
      o.leg = leg_type, o.have = true, o.since = GetTickCount();
      g_order = o;
      break;
    }
    case KDone: {
      std::uint8_t pos, total;
      if (!r.get(pos) || !r.get(total)) return;
      phone::notify(std::format("Triathlon: you finished {} of {}. The race goes on for the others.", ordinal(pos), total));
      break;
    }
    case KResult: {
      std::uint8_t pos, total, finished, count;
      if (!r.get(pos) || !r.get(total) || !r.get(finished) || !r.get(count) || count > 8) return;
      std::string text = std::format("Triathlon: you came {} of {}. ", ordinal(pos), total);
      for (int i = 0; i < count; ++i) {
        std::uint8_t id;
        net::Name name{};
        if (!r.get(id) || !r.get(name)) return;
        text += std::format("{}{}. {}", i ? ", " : "", i + 1, net::to_string(name));
      }
      phone::notify(text);
      go_home();
      break;
    }
    case KEnd:
      go_home();
      break;
    default:
      break;
  }
}

void session_end() {
  if (g_mode != Mode::Idle) log::info("Triathlon: the session ended mid-race; letting go");
  end_run(false);
}

} // namespace ivc::activities::triathlon
