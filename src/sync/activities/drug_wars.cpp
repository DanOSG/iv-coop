#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/episode.h"
#include "game/native_hooks.h"
#include "game/natives.h"
#include "game/phone.h"
#include "sync/activities/activities.h"
#include "sync/activities/tbogt.h"
#include "sync/activity_seats.h"
#include "sync/session_settings.h"

// TBoGT drug wars (docs/activities/tbogt_fights_drugwars_triathlon.md, section 2) with partners as part of the team.
// The four wars (DrugWarsDeal / Pickup / Convoy / Shipment) run on the host's script and share one code base; the
// enemies are networked mission entities, a wave is over when its peds are injured (by anyone), and the payout is the
// host's ADD_SCORE (mirrored by story_sync). What only looks at the host's player, and what this adapter does about it:
//   - "the player damaged this enemy / enemy car" (HAS_CHAR_BEEN_DAMAGED_BY_CHAR / HAS_CAR_BEEN_DAMAGED_BY_CHAR with the
//     host as the attacker): also true when a partner's puppet did, so a partner's first shot or ram alerts the
//     enemies and starts the fight as the host's would;
//   - "the player is in the target car" (IS_CHAR_IN_CAR(host, car)): also true when a partner is in it;
//   - there is no kill counter in the script: the adapter polls the enemy arrays, credits every human that damaged an
//     enemy that then died, and announces the tally and the payout when the war ends (l_U740 win, l_U739 loss).
//   - "the player is at the site / drop-off / near the enemy" (LOCATE_CHAR_* on the host, hashes from FusionFix's
//     natives.ixx): also true when a partner is there.
// HAS_PLAYER_COLLECTED_PICKUP and TASK_COMBAT are not touched.
//
// Statics, the same in all four scripts (l_U<n> = statics[n], array element i = word n + 1 + i):
namespace ivc::activities::drug_wars {
namespace {
namespace n = natives;
using native_hooks::Call;

constexpr std::uint32_t kHasCharDamaged = 0x1DD624A0, kHasCarDamaged = 0x61487DBF, kIsCharInCar = 0x7D037B40,
                        kAddScore = 0x537379A8;

constexpr const char* kScripts[] = {"drugwarsdeal", "drugwarspickup", "drugwarsconvoy", "drugwarsshipment"};

constexpr int kWords = 1700;
constexpr int kLose = 739, kWin = 740; // l_U739 / l_U740: the main loop runs the loss / win routine
struct Array {
  int slot, size;
};
constexpr Array kEnemyArrays[] = {{1249, 25}, {1275, 25}, {1439, 50}, {1562, 21}};

struct Run {
  std::int32_t* st = nullptr;
  std::string name;
  std::map<std::uint8_t, int> kills;      // by session id
  std::map<std::uint8_t, std::string> who;
  std::set<n::Ped> alive;                 // enemies seen alive
  int payout = 0;
  bool announced = false;
  int enemies_seen = 0, enemies_dead = 0;
} g;

std::vector<Player> g_team;   // host first (ped 0 = look it up), then partners with a puppet
std::uint8_t g_my_id = 0;
std::string g_running;        // lower-case script name while one runs ("" otherwise)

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

// Only the war that is running, not the rest of the family (drugwarscontrol's own start circles, drugwarscreen).
bool ours(const Call& c) { return !g_running.empty() && _stricmp(c.script.c_str(), g_running.c_str()) == 0; }

bool ped_ok(n::Ped p) { return p && n::DoesCharExist(p); }

// Partner puppets only (the host's own ped is what the script asks about).
void for_partners(const auto& fn) {
  for (const Player& p : g_team)
    if (p.id != g_my_id && ped_ok(p.ped)) fn(p);
}

void announce(const std::string& text) {
  phone::notify(text);
  for_partners([&](const Player& p) { tbogt::send_text(p.id, text); });
  log::info("Drug wars: {}", text);
}

std::string tally() {
  std::vector<std::pair<int, std::string>> rows;
  for (const auto& [id, k] : g.kills) rows.push_back({k, g.who.count(id) ? g.who[id] : std::format("Player {}", id)});
  std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.first > b.first; });
  std::string s;
  for (const auto& [k, name] : rows) s += std::format("{}{} {}", s.empty() ? "" : ", ", name, k);
  return s.empty() ? std::string("no kills counted") : s;
}

void credit(n::Ped victim) {
  ++g.enemies_dead;
  const n::Ped host = host_ped();
  for (const Player& p : g_team) {
    const n::Ped ped = p.id == g_my_id ? host : p.ped;
    if (!ped_ok(ped)) continue;
    if (n::HasCharBeenDamagedByChar(victim, ped)) {
      ++g.kills[p.id];
      g.who[p.id] = p.name.empty() ? (p.id == g_my_id ? "You" : std::format("Player {}", p.id)) : p.name;
    }
  }
}

void scan_enemies() {
  for (const Array& a : kEnemyArrays) {
    for (int i = 0; i < a.size; ++i) {
      const auto h = static_cast<n::Ped>(g.st[a.slot + 1 + i]);
      if (!h || h == a.size || !n::DoesCharExist(h)) continue;
      if (!n::IsCharDead(h)) {
        if (g.alive.insert(h).second) ++g.enemies_seen;
      } else if (g.alive.erase(h)) {
        credit(h);
      }
    }
  }
}

void finish(const char* why) {
  if (g.st && !g.announced) {
    // The script went away without raising a flag (e.g. the player died: HAS_DEATHARREST_EXECUTED cleans up).
    log::info("Drug wars: {} ended ({})", g.name, why);
  }
  g = Run{};
  g_running.clear();
}

} // namespace

void register_hooks() {
  // "The player damaged it": the host, or any partner.
  native_hooks::on(kHasCharDamaged, "HAS_CHAR_BEEN_DAMAGED_BY_CHAR", [](const Call& c) {
    if (!ours(c) || c.result<std::int32_t>() != 0) return;
    const n::Ped victim = c.arg<n::Ped>(0), attacker = c.arg<n::Ped>(1);
    if (attacker != host_ped()) return;
    bool hit = false;
    for_partners([&](const Player& p) { hit = hit || n::HasCharBeenDamagedByChar(victim, p.ped); });
    if (hit) *reinterpret_cast<std::int32_t*>(c.ctx->result) = 1;
  });
  native_hooks::on(kHasCarDamaged, "HAS_CAR_BEEN_DAMAGED_BY_CHAR", [](const Call& c) {
    if (!ours(c) || c.result<std::int32_t>() != 0) return;
    const n::Vehicle car = c.arg<n::Vehicle>(0);
    const n::Ped attacker = c.arg<n::Ped>(1);
    if (attacker != host_ped()) return;
    bool hit = false;
    for_partners([&](const Player& p) { hit = hit || n::HasCarBeenDamagedByChar(car, p.ped); });
    if (hit) *reinterpret_cast<std::int32_t*>(c.ctx->result) = 1;
  });
  // "The player is in the target car": any seat, any human.
  native_hooks::on(kIsCharInCar, "IS_CHAR_IN_CAR", [](const Call& c) {
    if (!ours(c) || c.result<std::int32_t>() != 0) return;
    const n::Ped who = c.arg<n::Ped>(0);
    const n::Vehicle car = c.arg<n::Vehicle>(1);
    if (who != host_ped() || !car) return;
    bool in = false;
    for_partners([&](const Player& p) { in = in || n::IsCharInCar(p.ped, car); });
    if (in) *reinterpret_cast<std::int32_t*>(c.ctx->result) = 1;
  });
  // "The player is in this area / near that ped": the same check asked again for each partner (marker flag off, so no
  // extra markers are drawn). 2D: (ped, x, y, rx, ry, marker); 3D: (ped, x, y, z, rx, ry, rz, marker);
  // CHAR_3D: (ped, other, rx, ry, rz, marker).
  struct Locate {
    std::uint32_t hash;
    const char* name;
    int args; // after the ped, before the marker flag
  };
  static constexpr Locate kLocates[] = {
      {0x5BB767AD, "LOCATE_CHAR_ANY_MEANS_2D", 4}, {0x50EE161F, "LOCATE_CHAR_ON_FOOT_2D", 4},
      {0x1DDA54EF, "LOCATE_CHAR_IN_CAR_2D", 4},    {0x0437222B, "LOCATE_CHAR_ANY_MEANS_3D", 6},
      {0x3D003090, "LOCATE_CHAR_ON_FOOT_3D", 6},   {0x0AC92D36, "LOCATE_CHAR_IN_CAR_3D", 6},
      {0x3E441A58, "LOCATE_CHAR_ANY_MEANS_CHAR_3D", 4}};
  for (const Locate& l : kLocates)
    native_hooks::on(l.hash, l.name, [&l](const Call& c) {
      if (!ours(c) || c.result<std::int32_t>() != 0 || c.arg<n::Ped>(0) != host_ped()) return;
      bool in = false;
      const auto a = [&c](int i) { return c.arg<std::uint32_t>(i); }; // floats and handles pass through as raw words
      for_partners([&](const Player& p) {
        if (in) return;
        in = l.args == 4 ? n::invoke<bool>(l.hash, p.ped, a(1), a(2), a(3), a(4), 0u)
                         : n::invoke<bool>(l.hash, p.ped, a(1), a(2), a(3), a(4), a(5), a(6), 0u);
      });
      if (in) *reinterpret_cast<std::int32_t*>(c.ctx->result) = 1;
    });
  // The war's payout, for the announcement (story_sync does the sharing).
  native_hooks::on(kAddScore, "ADD_SCORE", [](const Call& c) {
    if (!ours(c)) return;
    const auto amount = c.arg<std::int32_t>(1);
    if (c.arg<std::int32_t>(0) == n::GetPlayerId() && amount > 0) g.payout += amount;
  });
}

void host_tick(const Frame& f) {
  g_my_id = f.my_id;
  g_team = f.players;
  std::int32_t* st = nullptr;
  std::string name;
  if (episode::current() == episode::Id::TBoGT) {
    for (const char* s : kScripts)
      if ((st = activity_seats::statics(s))) {
        name = s;
        break;
      }
  }
  if (!st) {
    if (g.st) finish("script ended");
    return;
  }
  if (st != g.st) {
    if (g.st) finish("replaced");
    if (!readable_range(st, kWords * sizeof(std::int32_t))) return;
    g = Run{};
    g.st = st, g.name = name;
    g_running = name;
    log::info("Drug wars: {} started; {} partners in the session", name, g_team.size() > 0 ? g_team.size() - 1 : 0);
  }
  scan_enemies();
  if (g.announced) return;
  if (g.st[kWin] == 1) {
    g.announced = true;
    const bool shared = session_settings::current().shared_payouts;
    announce(std::format("Drug war won! Kills: {}.{}", tally(),
                         g.payout > 0 ? std::format(" Payout ${}{}.", g.payout, shared ? ", shared with everyone" : "") : ""));
  } else if (g.st[kLose] == 1) {
    g.announced = true;
    announce(std::format("Drug war failed. Kills: {}.", tally()));
  }
}

void session_end() {
  if (!g_running.empty()) finish("the session ended");
}

} // namespace ivc::activities::drug_wars
