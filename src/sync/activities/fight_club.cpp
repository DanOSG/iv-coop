#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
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

// TBoGT fight club with partners (docs/activities/tbogt_fights_drugwars_triathlon.md, section 1). The script has one
// human, "the player" (sub_1354 = GET_PLAYER_CHAR), who fights AI opponents one at a time; a fight is won when the
// opponent is injured, whoever hurt it. So the humans take turns *being* the player: while a partner's turn is on,
// GET_PLAYER_CHAR (for fightclubring only) returns that partner's puppet. The opponent's TASK_COMBAT, the health and
// "player injured" gates and the ring-area disqualification all follow them with no static written.
//
// A turn lasts one fight (l_U1133 leaves 2). The post-round menu and the belt scene (l_U1133 4 / 5) and the exit
// (l_U963 8) belong to the host: the money, the camera cuts and SET_CHAR_COORDINATES(player, exit) are the host's. The
// fighter whose turn it is stands at the ring spot l_U151; the others wait at l_U982. The host is moved by us; a
// partner is told to move (message 86). The script's own SET_CHAR_COORDINATES / SET_CHAR_HEADING aimed at the active
// partner's puppet go to that partner's real character instead (the puppet is driven by the partner's own stream).
// A partner who is dead or gone for 1.5 s loses the turn: the script's main loop only runs while the player isn't injured.
//
// fightclubring statics (l_U<n> = statics[n], vec3 = 3 words; fightclubring.txt):
namespace ivc::activities::fight_club {
namespace {
namespace n = natives;
using native_hooks::Call;

constexpr std::uint32_t kGetPlayerChar = 0x511454A9, kSetCharCoordinates = 0x689D0F5F, kSetCharHeading = 0x46B5523B;

constexpr int kWords = 1300;
constexpr int kCenter = 115;       // ring centre {-385.7595, 1492.448, 9.710399} (:6)
constexpr int kRing = 151;         // the fighter's spot {-388.2596, 1492.734, 9.7103} (:7)
constexpr int kRingHeading = 339;  // 297.9995 (:14)
constexpr int kExit = 979;         // where the player leaves {-397.44, 1474.17, 9.97} (:82)
constexpr int kExitHeading = 1007; // 178.9243 (:90)
constexpr int kWait = 982;         // spectator spot {-384.35, 1480.52, 9.71} (:83)
constexpr int kWaitHeading = 1008; // 326 (:91)
constexpr int kMain = 963;         // 0 idle, 1 intro menu, 2 load, 3 start, 4 fight, 5 bet, 6/7 bet over, 8 exit
constexpr int kMode = 1013;        // 1 = the $100 fight, 0 = the $50 bet (:1219, 1239)
constexpr int kFight = 1133;       // 0 set up, 2 fighting, 4 post-round menu, 5 belt scene
constexpr int kMatch = 974;        // fight 0..2 of the round
constexpr int kRound = 972;        // round 6..1

constexpr DWORD kGoneMs = 1500;
constexpr std::size_t kNone = ~std::size_t{0};

struct Member {
  std::uint8_t id = 0;
  bool host = false;
  std::string name;
  bool out = false; // knocked out / left this go-round
  DWORD missing_since = 0; // their puppet went missing (a respawn takes a moment): out after 1.5 s
};

std::int32_t* g_st = nullptr;
bool g_layout_ok = false, g_tracking = false, g_alone_logged = false;
int g_layout_tries = 0; // the script's main() sets its statics in its first frame: look again for a while
std::vector<Member> g_members;
std::size_t g_turn = 0, g_eff = kNone;
int g_prev_fight = 0, g_fights = 0;
DWORD g_bad_since = 0;
std::vector<Player> g_players; // the frame's roster, for the hooks
std::uint8_t g_my_id = 0;
n::Ped g_active_ped = 0; // the puppet GET_PLAYER_CHAR returns for fightclubring (0: the host)
std::uint8_t g_active_id = 0;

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

float as_float(std::int32_t v) {
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}
// The decompiler prints some float statics as integers ("l_U1008 = 326"): read either way.
float number(std::int32_t v) { return std::abs(v) < (1 << 20) ? static_cast<float>(v) : as_float(v); }
n::Vector3 vec(const std::int32_t* st, int slot) { return {as_float(st[slot]), as_float(st[slot + 1]), as_float(st[slot + 2])}; }
bool near3(n::Vector3 a, n::Vector3 b, float tol) {
  return std::fabs(a.x - b.x) < tol && std::fabs(a.y - b.y) < tol && std::fabs(a.z - b.z) < tol;
}

bool script_is_ours(const Call& c) { return _stricmp(c.script.c_str(), "fightclubring") == 0; }

bool layout_ok(const std::int32_t* st) {
  if (!readable_range(st, kWords * sizeof(std::int32_t))) return false;
  if (!near3(vec(st, kCenter), {-385.7595f, 1492.448f, 9.710399f}, 0.05f)) return false;
  if (!near3(vec(st, kRing), {-388.2596f, 1492.734f, 9.710301f}, 0.05f)) return false;
  if (!near3(vec(st, kWait), {-384.35f, 1480.52f, 9.710301f}, 0.05f)) return false;
  return st[kMain] >= 0 && st[kMain] <= 9 && st[kFight] >= 0 && st[kFight] <= 5;
}

const Player* player_of(std::uint8_t id) {
  for (const Player& p : g_players)
    if (p.id == id) return &p;
  return nullptr;
}

bool ped_ok(n::Ped p) { return p && n::DoesCharExist(p) && !n::IsCharDead(p); }

void say(const Member& m, const std::string& text) {
  if (m.host) phone::notify(text);
  else tbogt::send_text(m.id, text);
}
void say_all(const std::string& text) {
  for (const Member& m : g_members) say(m, text);
}

// Put member `i` at a spot (host: now; partner: a move message).
void place(std::size_t i, n::Vector3 at, float heading) {
  const Member& m = g_members[i];
  if (m.host) {
    const n::Ped me = host_ped();
    if (!me || n::IsCharInAnyCar(me)) return;
    n::SetCharCoordinatesNoOffset(me, at);
    n::SetCharHeading(me, heading);
  } else {
    tbogt::send_move(m.id, at, heading);
  }
}

// Who GET_PLAYER_CHAR returns: member `i`'s puppet, or the host's own ped (0).
void set_effective(std::size_t i) {
  if (i == g_eff) return;
  const std::size_t prev = g_eff;
  g_eff = i;
  const Member& m = g_members[i];
  g_active_ped = 0, g_active_id = m.id;
  if (!m.host) {
    const Player* p = player_of(m.id);
    if (p && ped_ok(p->ped)) g_active_ped = p->ped;
  }
  g_bad_since = 0;
  const n::Vector3 ring = vec(g_st, kRing), wait = vec(g_st, kWait);
  const float ring_h = number(g_st[kRingHeading]), wait_h = number(g_st[kWaitHeading]);
  // Everyone who is not up waits; the one who is up takes the ring.
  for (std::size_t k = 0; k < g_members.size(); ++k) {
    if (g_members[k].out && k != i) continue;
    if (k == i) place(k, ring, ring_h);
    else if (prev != kNone || !g_members[k].host) place(k, wait, wait_h);
  }
  if (!m.host) {
    say(m, "Fight club: you're up. Win your fight in the ring!");
    phone::notify(std::format("Fight club: {} is fighting.", m.name));
  } else if (prev != kNone && !g_members[prev].host) {
    phone::notify("Fight club: your turn.");
  }
  log::info("Fight club: {} is the player now", m.name);
}

// The next member (after `from`) who hasn't dropped out; the host is never dropped.
std::size_t next_member(std::size_t from) {
  for (std::size_t step = 1; step <= g_members.size(); ++step) {
    const std::size_t k = (from + step) % g_members.size();
    if (!g_members[k].out) return k;
  }
  return 0;
}

void end_tracking(const char* why, bool exit_now = false) {
  if (!g_tracking) return;
  if (exit_now && g_st) {
    // The script's exit teleports the host; the partners walk out with them.
    const n::Vector3 ex = vec(g_st, kExit);
    for (const Member& m : g_members)
      if (!m.host) tbogt::send_move(m.id, ex, number(g_st[kExitHeading]));
  }
  g_active_ped = 0;
  g_active_id = 0;
  g_tracking = false;
  g_eff = kNone;
  log::info("Fight club: rotation over ({}, {} fights)", why, g_fights);
}

void begin(const Frame& f) {
  g_members.clear();
  std::string host_name = "You";
  for (const Player& p : f.players)
    if (p.id == f.my_id && !p.name.empty()) host_name = p.name;
  g_members.push_back({f.my_id, true, host_name, false});
  for (const Player* p : partners_near(f, 20.0f)) {
    if (g_members.size() >= 4) break;
    g_members.push_back({p->id, false, p->name.empty() ? std::format("Player {}", p->id) : p->name, false});
  }
  if (g_members.size() < 2) {
    if (!g_alone_logged) log::info("Fight club: nobody else near the ring; the host fights alone");
    g_alone_logged = true;
    return;
  }
  g_turn = 0, g_eff = kNone, g_fights = 0, g_prev_fight = g_st[kFight];
  g_tracking = true;
  std::string names;
  for (const Member& m : g_members) names += (names.empty() ? "" : ", ") + m.name;
  log::info("Fight club: {} fighters take turns ({})", g_members.size(), names);
  say_all(std::format("Fight club: {} fighters, one fight each in turn: {}.", g_members.size(), names));
  set_effective(0);
}

void tick_tracking(const Frame& f) {
  const std::int32_t* st = g_st;
  const int main_state = st[kMain], fight = st[kFight];
  if (main_state != 4) {
    // Before the exit teleport the host is the player again, so the script moves the host and not a puppet.
    end_tracking(main_state == 8 ? "the club closed" : "left fight mode", main_state == 8);
    return;
  }
  // A member left the session: drop them (the host never leaves).
  for (std::size_t k = 0; k < g_members.size(); ++k) {
    Member& m = g_members[k];
    if (m.host || m.out) continue;
    const Player* p = player_of(m.id);
    if (p && p->ped) {
      m.missing_since = 0;
    } else if (!p) {
      m.out = true; // left the session
    } else {
      if (!m.missing_since) m.missing_since = GetTickCount();
      if (GetTickCount() - m.missing_since > 1500) m.out = true;
    }
  }
  // Fight over: the turn passes on (the last human's turn goes round to the host again).
  if (g_prev_fight == 2 && fight != 2) {
    ++g_fights;
    const Member& who = g_members[g_turn];
    say_all(std::format("Fight club: {} won fight {}.", who.name, g_fights));
    g_turn = next_member(g_turn);
  }
  g_prev_fight = fight;
  // A dead or vanished active partner stalls the script's main loop: give the go back.
  if (g_eff != kNone && !g_members[g_eff].host) {
    const Player* p = player_of(g_members[g_eff].id);
    const bool bad = !p || !ped_ok(p->ped);
    if (!bad) {
      g_active_ped = p->ped; // the puppet handle can change when it is respawned
      g_bad_since = 0;
    } else if (!g_bad_since) {
      g_bad_since = GetTickCount();
    } else if (GetTickCount() - g_bad_since > kGoneMs) {
      const Member& m = g_members[g_eff];
      say_all(std::format("Fight club: {} is out of this fight.", m.name));
      log::info("Fight club: {} knocked out or gone; the turn goes on", m.name);
      g_turn = next_member(g_eff);
      g_bad_since = 0;
    }
  }
  // Menus, belt and exit belong to the host.
  const std::size_t want = (fight == 4 || fight == 5) ? 0 : g_turn;
  if (g_eff == kNone || want != g_eff) set_effective(want);
  (void)f;
}

} // namespace

void register_hooks() {
  native_hooks::on(kGetPlayerChar, "GET_PLAYER_CHAR", [](const Call& c) {
    if (!g_active_ped || !script_is_ours(c)) return;
    if (auto* out = c.arg<n::Ped*>(1)) *out = g_active_ped;
  });
  // The script placing "the player": when that is a partner, their own character goes there.
  native_hooks::before(kSetCharCoordinates, "SET_CHAR_COORDINATES", [](const Call& c) {
    if (!g_active_ped || !script_is_ours(c) || c.arg<n::Ped>(0) != g_active_ped) return;
    tbogt::send_move(g_active_id, {c.arg<float>(1), c.arg<float>(2), c.arg<float>(3)}, n::GetCharHeading(g_active_ped));
  });
  native_hooks::before(kSetCharHeading, "SET_CHAR_HEADING", [](const Call& c) {
    if (!g_active_ped || !script_is_ours(c) || c.arg<n::Ped>(0) != g_active_ped) return;
    tbogt::send_heading(g_active_id, c.arg<float>(1));
  });
}

void host_tick(const Frame& f) {
  g_my_id = f.my_id;
  g_players = f.players;
  std::int32_t* st = episode::current() == episode::Id::TBoGT ? activity_seats::statics("fightclubring") : nullptr;
  if (!st) {
    if (g_st) {
      end_tracking("the script ended");
      g_st = nullptr;
      g_layout_ok = false;
      g_alone_logged = false;
    }
    return;
  }
  if (st != g_st) { // a new run of the script
    end_tracking("a new run");
    g_st = st;
    g_layout_ok = false;
    g_alone_logged = false;
    g_layout_tries = 0;
  }
  if (!g_layout_ok) {
    if (g_layout_tries > 300) return;
    g_layout_ok = layout_ok(st);
    if (!g_layout_ok && ++g_layout_tries == 300)
      log::warn("Fight club: fightclubring statics don't match the expected layout; vanilla (one player)");
    if (!g_layout_ok) return;
  }
  if (!g_tracking) {
    if (g_st[kMain] == 4 && g_st[kMode] == 1 && !g_alone_logged) begin(f);
    return;
  }
  tick_tracking(f);
}

void session_end() {
  if (g_tracking || g_active_ped) end_tracking("the session ended");
}

} // namespace ivc::activities::fight_club
