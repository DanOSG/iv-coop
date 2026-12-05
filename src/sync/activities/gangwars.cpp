#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/episode.h"
#include "game/natives.h"
#include "sync/activities/activities.h"
#include "sync/activity_seats.h"

// TLAD gang wars (GangWarC -> GangWar1 "assault" / GangWar2 "defend") with partners fighting alongside the host.
// Analysis with line numbers: docs/activities/tlad_races_gangwars.md.
//
// What the entity sync and the story sync already give partners: the rival gang's peds and cars (the script creates
// them, they are mission entities on every machine), the enemy blips, the help text and PRINT_NOW lines, the allied
// bikers; the war is won by the script's own "every enemy ped is dead or injured" scan (sub_91513 in GangWar1), which
// does not care who killed them, so partners' kills count for the host's script without any help.
//
// What does not carry over is the script's idea of "the player": it saved the host's ped in l_U592 and only the host
// can start the fight. In stage 2 (the approach: the rivals are unaware and standing around their turf) the fight begins
// when the host comes within ~15 m, damages one of them, or shoots near them; a partner arriving first, or sniping, does
// none of that, and if the partners clear the rivals before the host arrives the script never reaches its win check.
// A partner's damage reaches the host's copy only as a health drop (entity sync applies it without an attacker), so
// HAS_CHAR_BEEN_DAMAGED_BY_CHAR cannot see it either. This adapter watches stage 2 and moves the script on to stage 3
// (the fight: every rival TASK_COMBATs the host, allies engage, the win check runs) as soon as
//   - a rival ped or car lost health or died since the stage began, or
//   - a partner comes within kEngageRange of a living rival (the script's own radius for the host).
// Stage 3 is what the script itself would have entered a moment later.
namespace ivc::activities::gangwars {

namespace {
namespace n = natives;

constexpr float kEngageRange = 15.0f, kEngageHeight = 8.0f;

// Statics (TLAD decompile, gangwar1.txt / gangwar2.txt; l_U<n> = static n, word index; arrays have their count in the
// word at the array's own number and elements from the next word):
//   GangWar1: stage l_U666 (main loop :219: 0 intro, 1 ride to the turf, 2 approach, 3 fight, -1 over), host ped l_U592
//     (:1222), running flag l_U617, won l_U619, failed l_U618, rival peds l_U809[28], rival cars l_U1002[7].
//   GangWar2: stage l_U663 (:219), host ped l_U592 (:1221), running l_U617, won l_U619, failed l_U618, rival peds
//     l_U850[20], rival cars l_U1062[5].
struct Layout {
  const char* script;
  int stage, hostWord, running, won, failed, peds, ped_n, cars, car_n;
};
constexpr Layout kLayouts[] = {
    {"gangwar1", 666, 592, 617, 619, 618, 809, 28, 1002, 7},
    {"gangwar2", 663, 592, 617, 619, 618, 850, 20, 1062, 5},
};
constexpr int kWords = 1200;

struct Run {
  const Layout* layout = nullptr;
  std::int32_t* st = nullptr;
  int last_stage = -2;
  bool escalated = false; // we moved this war from stage 2 to 3 (logged)
  std::map<std::int32_t, std::uint32_t> health;     // rival ped handle -> health when first seen in stage 2
  std::map<std::int32_t, std::uint32_t> car_health; // rival car handle -> likewise
};
Run g_run;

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

bool layout_ok(const Layout& l, std::int32_t* st, n::Ped me) {
  if (!readable_range(st, kWords * sizeof(std::int32_t))) return false;
  return st[l.hostWord] == me && st[l.peds] == l.ped_n && st[l.cars] == l.car_n && st[l.stage] >= -1 &&
         st[l.stage] <= 3 && (st[l.running] == 0 || st[l.running] == 1);
}

// Something about the rivals changed that the script's own checks (all aimed at the host) would not notice.
bool rivals_disturbed(const Frame& f, std::int32_t* st, const Layout& l, std::string& why) {
  const std::vector<const Player*> near_players = [&] {
    std::vector<const Player*> v;
    for (const Player& p : f.players)
      if (p.id != f.my_id && p.ped && n::DoesCharExist(p.ped) && !n::IsCharDead(p.ped)) v.push_back(&p);
    return v;
  }();
  for (int i = 0; i < l.ped_n; ++i) {
    const n::Ped e = st[l.peds + 1 + i];
    if (!e || !n::DoesCharExist(e)) continue;
    if (n::IsCharDead(e)) {
      why = std::format("rival {} died", i);
      return true;
    }
    const std::uint32_t hp = n::GetCharHealth(e);
    const auto it = g_run.health.find(e);
    if (it == g_run.health.end()) g_run.health[e] = hp;
    else if (hp + 5 < it->second) {
      why = std::format("rival {} lost health ({} -> {})", i, it->second, hp);
      return true;
    }
    const n::Vector3 ep = n::GetCharCoordinates(e);
    for (const Player* p : near_players) {
      const n::Vector3 pp = n::GetCharCoordinates(p->ped);
      if (std::hypot(ep.x - pp.x, ep.y - pp.y) <= kEngageRange && std::fabs(ep.z - pp.z) <= kEngageHeight) {
        why = std::format("{} came within {:.0f} m of rival {}", p->name.empty() ? "a partner" : p->name, kEngageRange, i);
        return true;
      }
    }
  }
  for (int i = 0; i < l.car_n; ++i) {
    const n::Vehicle c = st[l.cars + 1 + i];
    if (!c || !n::DoesVehicleExist(c)) continue;
    const std::uint32_t hp = n::GetCarHealth(c);
    const auto it = g_run.car_health.find(c);
    if (it == g_run.car_health.end()) g_run.car_health[c] = hp;
    else if (hp + 50 < it->second) {
      why = std::format("rival car {} lost health ({} -> {})", i, it->second, hp);
      return true;
    }
  }
  return false;
}

} // namespace

void register_hooks() {}

void host_tick(const Frame& f) {
  if (episode::current() != episode::Id::TLAD) return;
  // Which war (if any) is running.
  const Layout* layout = nullptr;
  std::int32_t* st = nullptr;
  for (const Layout& l : kLayouts)
    if ((st = activity_seats::statics(l.script))) {
      layout = &l;
      break;
    }
  if (!layout) {
    if (g_run.layout) {
      log::info("GangWars: {} ended", g_run.layout->script);
      g_run = Run{};
    }
    return;
  }
  const n::Ped me = host_ped();
  if (!me) return;
  if (st != g_run.st) {
    g_run = Run{};
    g_run.layout = layout, g_run.st = st;
    log::info("GangWars: {} started", layout->script);
  }
  if (!layout_ok(*layout, st, me)) return; // not initialised yet (the host ped word is set after the intro) or foreign layout

  const int stage = st[layout->stage];
  if (stage != g_run.last_stage) {
    log::info("GangWars: {} stage {} -> {}", layout->script, g_run.last_stage, stage);
    g_run.last_stage = stage;
  }
  if (stage != 2) return;
  std::string why;
  if (!rivals_disturbed(f, st, *layout, why)) return;
  // The host's own doing (a hit, coming close) moves the script on by itself; this is for what only a partner did.
  st[layout->stage] = 3;
  g_run.escalated = true;
  log::info("GangWars: {} -> stage 3, the fight is on: {}", layout->script, why);
}

} // namespace ivc::activities::gangwars
