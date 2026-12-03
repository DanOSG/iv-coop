#include "sync/vehicle_props.h"

#include <windows.h>

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <tuple>
#include <optional>
#include <vector>

#include "core/log.h"
#include "game/native_hooks.h"
#include "game/natives.h"
#include "net/bytes.h"
#include "story/story_sync.h"
#include "sync/vehicle_surface_contract.h"
#include "sync/npc_hit_protocol.h"

namespace ivc::vehicle_props {
namespace {
namespace n = natives;
using native_hooks::Call;

enum Kind : std::uint8_t { kAppearance = 0, kState = 1, kOp = 2, kDamage = 3 };

enum Op : std::uint8_t {
  OpenDoor = 1, ShutDoor, ControlDoor, BreakDoor, CloseAllDoors, LockDoors, SmashWindow, BurstTyre, FixTyre, FixCar,
  Siren, ForceLights, LightsOn /* unused; keeps wire values */, Hazard, Indicator, Taxi, Livery, ExtraColours, Colour, Visible, ExtraOff,
};

struct Appearance {
  std::int16_t c1 = -1, c2 = -1, e1 = -1, e2 = -1, livery = -1;
  std::uint16_t extras = 0; // bit i: extra i is on (i = 1..9)
  std::uint8_t dirt = 0;
  bool operator==(const Appearance&) const = default;
};

using State=sync::VehicleSurface;

struct WireOp {
  std::uint8_t op = 0;
  std::int32_t a = 0, b = 0;
  float f = 0;
};

// Which earlier ops a new one replaces: same class and key. Class 0: not kept.
struct Slot {
  std::uint8_t cls;
  std::int32_t key;
};
Slot slot_of(const WireOp& o) {
  switch (o.op) {
    case OpenDoor: case ShutDoor: case ControlDoor: case BreakDoor: return {1, o.a};
    case CloseAllDoors: return {1, -1};
    case LockDoors: return {2, 0};
    case SmashWindow: return {3, o.a};
    case BurstTyre: case FixTyre: return {4, o.a};
    case Siren: return {5, 0};
    case ForceLights: return {6, 0};
    case LightsOn: return {7, 0};
    case Hazard: return {8, 0};
    case Indicator: return {9, 0};
    case Taxi: return {10, 0};
    case Livery: return {11, 0};
    case ExtraColours: return {12, 0};
    case Colour: return {13, 0};
    case Visible: return {14, 0};
    case ExtraOff: return {15, o.a};
    default: return {0, 0};
  }
}

// Everything we know about one networked vehicle (every machine; the host rebroadcasts it to joiners).
struct Entry {
  std::optional<Appearance> app;
  State state;
  std::vector<WireOp> ops; // in order, superseded ones dropped
  // Sender side: last values polled off our copy.
  std::optional<Appearance> polled_app;
  std::optional<State> polled_state;
  // Receiver side: the local copy the above was delivered to, and what is still to deliver to it.
  n::Handle applied = 0;
  State applied_state;
  bool app_dirty = false;
  std::vector<WireOp> todo;
  DWORD missing_since = 0;
  std::uint32_t epoch=0,repair=0;
  sync::VehicleSurfaceMessage source;
  bool have_state=false;
  State pending_local,pending_owner;
  std::array<std::uint32_t,net::kMaxPlayers> report_serials{};
  std::optional<State> observed;
  n::Handle observed_handle=0;
  bool waiting_repair=false;
  std::uint32_t repair_time=0;
  bool surface_dirty=true,capture_app_dirty=true;
  DWORD last_surface_poll=0,last_app_poll=0;
};
std::uint32_t g_serial=0;
std::uint32_t next_serial() { if (!++g_serial) ++g_serial; return g_serial; }
void set_epoch(Entry& e,std::uint32_t epoch) {
  if (e.epoch==epoch) return;
  e.epoch=epoch; e.repair=0; e.have_state=false; e.state={}; e.source={};
  e.polled_state.reset(); e.observed.reset(); e.observed_handle=0;
  e.report_serials={}; e.pending_local={}; e.pending_owner={}; e.waiting_repair=false;
  e.surface_dirty=true;e.last_surface_poll=0;
}

bool g_hosting = false,g_in_session=false;
std::deque<n::Handle> g_local_repairs;
void mark_repair(Entry& e) {
  if (!++e.repair) ++e.repair;
  e.pending_owner={}; e.pending_local={}; e.polled_state.reset(); e.have_state=false;
  e.surface_dirty=true;e.capture_app_dirty=true;
}
std::map<std::uint32_t, Entry> g_entries;
std::map<n::Handle,bool> g_dirty_handles; // game-thread event coalescing; bool also requests appearance
constexpr DWORD kSurfaceAuditMs=500,kAppearanceAuditMs=10000;
constexpr unsigned kAuditBudget=4;
struct Pending {
  n::Handle h;
  WireOp op;
};
std::deque<Pending> g_pending; // host: script calls waiting for the next tick
// Scripts often repeat a call every frame (LOCK_CAR_DOORS, CONTROL_CAR_DOOR while animating a door): an op
// identical to the last one sent for that slot is dropped, and a changing one goes out at most every
// kOpMinMs, its latest value kept until then.
constexpr DWORD kOpMinMs = 200;
struct Throttle {
  WireOp sent{};
  DWORD sent_at = 0;
  std::optional<WireOp> waiting;
};
std::map<std::tuple<std::uint32_t, std::uint8_t, std::int32_t>, Throttle> g_throttle; // (id, op, a)

void remember(Entry& e, const WireOp& o) {
  if (o.op == FixCar) { // back to factory: damage and door ops no longer apply
    std::erase_if(e.ops, [](const WireOp& x) { const auto c = slot_of(x).cls; return c == 1 || c == 3 || c == 4; });
    // Native state belongs to the sim owner; wait for its repair snapshot.
    return;
  }
  const Slot s = slot_of(o);
  if (!s.cls) return;
  if (s.cls == 1 && s.key == -1)
    std::erase_if(e.ops, [](const WireOp& x) { return slot_of(x).cls == 1; });
  else
    std::erase_if(e.ops, [&](const WireOp& x) { const Slot t = slot_of(x); return t.cls == s.cls && t.key == s.key; });
  e.ops.push_back(o);
}

// ---------------------------------------------------------------- wire

std::vector<std::uint8_t> encode(std::uint32_t id, const Appearance& a) {
  net::Writer w;
  w.put(kMsg).put(std::uint8_t{0}).put(std::uint8_t{kAppearance}).put(id);
  w.put(a.c1).put(a.c2).put(a.e1).put(a.e2).put(a.livery).put(a.extras).put(a.dirt);
  return std::move(w.data());
}

void publish_state(std::uint32_t id,std::uint8_t owner,Entry& e,const State& s,net::Session& net) {
  e.state=s; e.polled_state=s; e.have_state=true;
  e.source={}; e.source.id=id; e.source.epoch=e.epoch; e.source.owner=owner;
  e.source.serial=next_serial(); e.source.time_ms=net::steady_ms(); e.source.repair=e.repair; e.source.surface=s;
  net.send_game(sync::encode_surface(e.source),true);
}

std::vector<std::uint8_t> encode(std::uint32_t id, const WireOp& o) {
  net::Writer w;
  w.put(kMsg).put(std::uint8_t{0}).put(std::uint8_t{kOp}).put(id);
  w.put(o.op).put(o.a).put(o.b).put(o.f);
  return std::move(w.data());
}

// ---------------------------------------------------------------- the game side
// Natives can fault on an index a model doesn't have; a fault just ends that vehicle's read/write.

bool read_appearance(n::Vehicle v, Appearance* out) {
  __try {
    std::int32_t c1 = -1, c2 = -1, e1 = -1, e2 = -1, liv = -1;
    float dirt = 0;
    n::invoke(0x6CAC3D62, v, &c1, &c2);  // GET_CAR_COLOURS
    n::invoke(0x25B87BCA, v, &e1, &e2);  // GET_EXTRA_CAR_COLOURS
    n::invoke(0x10237666, v, &liv);      // GET_CAR_LIVERY
    n::invoke(0x571152F5, v, &dirt);     // GET_VEHICLE_DIRT_LEVEL
    out->c1 = static_cast<std::int16_t>(c1), out->c2 = static_cast<std::int16_t>(c2);
    out->e1 = static_cast<std::int16_t>(e1), out->e2 = static_cast<std::int16_t>(e2);
    out->livery = static_cast<std::int16_t>(liv);
    out->dirt = static_cast<std::uint8_t>(std::clamp(dirt + 0.5f, 0.0f, 15.0f));
    out->extras = 0;
    for (std::uint32_t i = 1; i <= 9; ++i)
      if (n::invoke<bool>(0x4B920E81, v, i)) out->extras |= static_cast<std::uint16_t>(1u << i);  // IS_VEHICLE_EXTRA_TURNED_ON
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

// Wheels 0,1,4,5 exist on every car; windows 0-3; doors 0-5.
constexpr std::uint32_t kTyres[] = {0, 1, 4, 5};

bool read_state(n::Vehicle v, State* out) {
  __try {
    State s;
    s.siren = n::invoke<bool>(0x129A1569, v);  // IS_CAR_SIREN_ON
    s.taxi = n::invoke<bool>(0x5F4B0B22, v);   // ARE_TAXI_LIGHTS_ON
    for (const std::uint32_t t : kTyres)
      if (n::invoke<bool>(0x1DF623F9, v, t)) s.tyres |= static_cast<std::uint8_t>(1u << t);  // IS_CAR_TYRE_BURST
    for (std::uint32_t i = 0; i < 4; ++i)
      if (!n::invoke<bool>(0x1D0B131A, v, i)) s.windows |= static_cast<std::uint8_t>(1u << i);  // IS_VEH_WINDOW_INTACT
    for (std::uint32_t i = 0; i < 6; ++i)
      if (n::invoke<bool>(0x5AFE791F, v, i)) s.doors |= static_cast<std::uint8_t>(1u << i);  // IS_CAR_DOOR_DAMAGED
    *out = s;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

void apply_appearance(n::Vehicle v, const Appearance& a) {
  __try {
    std::int32_t c1 = -1, c2 = -1, e1 = -1, e2 = -1, liv = -1;
    float dirt = 0;
    n::invoke(0x6CAC3D62, v, &c1, &c2);
    n::invoke(0x25B87BCA, v, &e1, &e2);
    n::invoke(0x10237666, v, &liv);
    n::invoke(0x571152F5, v, &dirt);
    if (a.c1 >= 0 && a.c2 >= 0 && (c1 != a.c1 || c2 != a.c2))
      n::invoke(0x06441EAF, v, static_cast<std::int32_t>(a.c1), static_cast<std::int32_t>(a.c2));  // CHANGE_CAR_COLOUR
    if (a.e1 >= 0 && a.e2 >= 0 && (e1 != a.e1 || e2 != a.e2))
      n::invoke(0x6CB14354, v, static_cast<std::int32_t>(a.e1), static_cast<std::int32_t>(a.e2));  // SET_EXTRA_CAR_COLOURS
    if (a.livery >= 0 && liv != a.livery) n::invoke(0x2E9E149D, v, static_cast<std::int32_t>(a.livery));  // SET_CAR_LIVERY
    if (static_cast<int>(dirt + 0.5f) != a.dirt) n::invoke(0x02A57428, v, static_cast<float>(a.dirt));  // SET_VEHICLE_DIRT_LEVEL
    for (std::uint32_t i = 1; i <= 9; ++i) {
      const bool want = (a.extras >> i) & 1u, have = n::invoke<bool>(0x4B920E81, v, i);
      if (want != have)
        n::invoke(0x05966824, v, static_cast<std::int32_t>(i), static_cast<std::uint32_t>(!want));  // TURN_OFF_VEHICLE_EXTRA
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

void apply_op(n::Vehicle v, const WireOp& o) {
  const auto a = static_cast<std::uint32_t>(o.a), b = static_cast<std::uint32_t>(o.b);
  __try {
    switch (o.op) {
      case OpenDoor: n::invoke(0x1E352CEF, v, a); break;
      case ShutDoor: n::invoke(0x5E7A620E, v, a); break;
      case ControlDoor: n::invoke(0x194F76D4, v, a, b, o.f); break;
      case BreakDoor: n::invoke(0x18BD071B, v, a, b); break;
      case CloseAllDoors: n::invoke(0x56B8674F, v); break;
      case LockDoors: n::invoke(0x6702757C, v, a); break;
      case SmashWindow: n::invoke(0x2CDF628C, v, o.a); break;
      case BurstTyre: n::invoke(0x690D344F, v, a); break;
      case FixTyre: n::invoke(0x0FDA7965, v, a); break;
      case FixCar: n::invoke(0x3D562F78, v); break;
      case Siren: n::invoke(0x7781290F, v, b); break;
      case ForceLights: n::invoke(0x71B81DE7, v, o.a); break;
      case Hazard: n::invoke(0x24B42ED2, v, b); break;
      case Indicator: n::invoke(0x71D72486, v, b); break;
      case Taxi: n::invoke(0x460837F9, v, b); break;
      case Livery: n::invoke(0x2E9E149D, v, o.a); break;
      case ExtraColours: n::invoke(0x6CB14354, v, o.a, o.b); break;
      case Colour: n::invoke(0x06441EAF, v, o.a, o.b); break;
      case Visible: n::invoke(0x02D13D06, v, b); break;
      case ExtraOff: n::invoke(0x05966824, v, o.a, b); break;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

// Delivers what changed between `prev` and `s`; damage only goes one way (tyres can be fixed).
void apply_state(n::Vehicle v, const State& prev, const State& s) {
  __try {
    if (s.siren != prev.siren) n::invoke(0x7781290F, v, static_cast<std::uint32_t>(s.siren));
    if (s.taxi != prev.taxi) n::invoke(0x460837F9, v, static_cast<std::uint32_t>(s.taxi));
    for (const std::uint32_t t : kTyres) {
      const auto bit = static_cast<std::uint8_t>(1u << t);
      if ((s.tyres ^ prev.tyres) & bit) n::invoke((s.tyres & bit) ? 0x690D344F : 0x0FDA7965, v, t);
    }
    for (std::uint32_t i = 0; i < 4; ++i)
      if ((s.windows & ~prev.windows) & (1u << i)) n::invoke(0x2CDF628C, v, static_cast<std::int32_t>(i));
    for (std::uint32_t i = 0; i < 6; ++i)
      if ((s.doors & ~prev.doors) & (1u << i)) n::invoke(0x18BD071B, v, i, std::uint32_t{0});
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

void flush_dirty(sync::EntitySync& ents) {
  for (const auto& [h,appearance]:g_dirty_handles) {
    const auto id=ents.id_for_handle(h,sync::EntityType::Vehicle);
    if (!id) continue;
    auto& e=g_entries[*id];e.surface_dirty=true;
    if (appearance) e.capture_app_dirty=true;
  }
  g_dirty_handles.clear();
}
void observe_breaks(std::uint32_t id,std::uint8_t owner,n::Handle h,Entry& e,const State& native,net::Session& net) {
  if (e.observed && e.observed_handle==h) {
    const auto delta=native.broken_since(*e.observed);
    if (delta.damage()) {
      e.pending_local.merge_damage(delta);
      sync::VehicleSurfaceMessage report;
      report.kind=kDamage;report.id=id;report.epoch=e.epoch;report.owner=owner;
      report.serial=next_serial();report.repair=e.repair;report.surface=delta;
      net.send_game(sync::encode_surface(report),true);
      log::info("Vehicle surface report {} epoch {} serial {} tyres {} windows {} doors {}",id,e.epoch,report.serial,delta.tyres,delta.windows,delta.doors);
    }
  }
  e.observed=native;e.observed_handle=h;
}

// ---------------------------------------------------------------- capture

bool capture(const Call& c) { return g_hosting && story::is_story_script(c.script); }

// (veh [, a [, b]]): arg indices of the op's a and b, -1 for none; `fa`: float argument.
void queue(const Call& c, std::uint8_t op, int a = -1, int b = -1, int fa = -1, bool b_is_flag = false) {
  if (g_in_session) notify_changed(c.arg<n::Handle>(0),op==Colour || op==ExtraColours || op==Livery || op==ExtraOff || op==FixCar);
  if (!capture(c)) return;
  Pending p;
  p.h = c.arg<n::Handle>(0);
  p.op.op = op;
  if (a >= 0) p.op.a = c.arg<std::int32_t>(a);
  if (b >= 0) p.op.b = b_is_flag ? c.arg<std::int32_t>(b) != 0 : c.arg<std::int32_t>(b);
  if (fa >= 0) p.op.f = c.arg<float>(fa);
  if (p.h) g_pending.push_back(p);
}

} // namespace

void notify_changed(n::Vehicle h,bool appearance) {
  if (!h || !g_in_session) return;
  if (g_dirty_handles.size()<256 || g_dirty_handles.contains(h)) g_dirty_handles[h]|=appearance;
}

void register_hooks() {
  using native_hooks::on;
  on(0x1E352CEF, "OPEN_CAR_DOOR", [](const Call& c) { queue(c, OpenDoor, 1); });
  on(0x5E7A620E, "SHUT_CAR_DOOR", [](const Call& c) { queue(c, ShutDoor, 1); });
  on(0x194F76D4, "CONTROL_CAR_DOOR", [](const Call& c) { queue(c, ControlDoor, 1, 2, 3, true); });
  on(0x18BD071B, "BREAK_CAR_DOOR", [](const Call& c) { queue(c, BreakDoor, 1, 2, -1, true); });
  on(0x56B8674F, "CLOSE_ALL_CAR_DOORS", [](const Call& c) { queue(c, CloseAllDoors); });
  on(0x6702757C, "LOCK_CAR_DOORS", [](const Call& c) { queue(c, LockDoors, 1); });
  on(0x2CDF628C, "SMASH_CAR_WINDOW", [](const Call& c) { queue(c, SmashWindow, 1); });
  on(0x690D344F, "BURST_CAR_TYRE", [](const Call& c) { queue(c, BurstTyre, 1); });
  on(0x0FDA7965, "FIX_CAR_TYRE", [](const Call& c) { queue(c, FixTyre, 1); });
  on(0x3D562F78, "FIX_CAR", [](const Call& c) {
    if (g_hosting) queue(c,FixCar);
    else if (g_in_session && g_local_repairs.size()<128) g_local_repairs.push_back(c.arg<n::Handle>(0));
  });
  on(0x7781290F, "SWITCH_CAR_SIREN", [](const Call& c) { queue(c, Siren, -1, 1, -1, true); });
  on(0x71B81DE7, "FORCE_CAR_LIGHTS", [](const Call& c) { queue(c, ForceLights, 1); });
  // No SET_CAR_LIGHTS_ON: FusionFix lists it with a plain-joaat placeholder hash and this game has no such native.
  on(0x24B42ED2, "SET_VEH_HAZARDLIGHTS", [](const Call& c) { queue(c, Hazard, -1, 1, -1, true); });
  on(0x71D72486, "SET_VEH_INDICATORLIGHTS", [](const Call& c) { queue(c, Indicator, -1, 1, -1, true); });
  on(0x460837F9, "SET_TAXI_LIGHTS", [](const Call& c) { queue(c, Taxi, -1, 1, -1, true); });
  on(0x2E9E149D, "SET_CAR_LIVERY", [](const Call& c) { queue(c, Livery, 1); });
  on(0x6CB14354, "SET_EXTRA_CAR_COLOURS", [](const Call& c) { queue(c, ExtraColours, 1, 2); });
  on(0x06441EAF, "CHANGE_CAR_COLOUR", [](const Call& c) { queue(c, Colour, 1, 2); });
  on(0x02D13D06, "SET_CAR_VISIBLE", [](const Call& c) { queue(c, Visible, -1, 1, -1, true); });
  on(0x05966824, "TURN_OFF_VEHICLE_EXTRA", [](const Call& c) { queue(c, ExtraOff, 1, 2, -1, true); });
}

void collect_damage(bool active,sync::EntitySync& ents,net::Session& net) {
  if (!active) return;
  flush_dirty(ents);
  const auto now=GetTickCount();unsigned budget=kAuditBudget;
  for (const auto& s:ents.status()) {
    if (s.type!=sync::EntityType::Vehicle || s.live) continue;
    const auto epoch=ents.vehicle_epoch(s.id); const auto h=ents.handle_for_id(s.id);
    if (!epoch || !h || !n::DoesVehicleExist(h)) continue;
    auto& e=g_entries[s.id]; set_epoch(e,*epoch);
    if (!e.surface_dirty && now-e.last_surface_poll<kSurfaceAuditMs) continue;
    if (!budget) continue;
    --budget;e.last_surface_poll=now;
    State native;
    if (!read_state(h,&native)) continue;
    observe_breaks(s.id,s.sim_owner,h,e,native,net);
  }
}
void tick(bool in_session, bool hosting, sync::EntitySync& ents, net::Session& net) {
  g_in_session=in_session;
  g_hosting = in_session && hosting;
  if (!in_session) {
    g_pending.clear();g_local_repairs.clear();g_dirty_handles.clear();
    return;
  }
  const DWORD now = GetTickCount();
  while (!g_local_repairs.empty()) {
    const auto h=g_local_repairs.front(); g_local_repairs.pop_front();
    const auto id=ents.id_for_handle(h);
    if (!id || ents.owner_of(*id)!=std::optional{net.status().my_id}) continue;
    if (const auto epoch=ents.vehicle_epoch(*id)) { auto& e=g_entries[*id]; set_epoch(e,*epoch); mark_repair(e); }
  }

  // Host: script calls captured since last frame (the vehicles were networked by story::host_tick).
  while (!g_pending.empty()) {
    const Pending p = g_pending.front();
    g_pending.pop_front();
    if (!hosting) continue;
    const auto id = ents.id_for_handle(p.h);
    if (!id) continue;
    if (p.op.op==FixCar && ents.owner_of(*id)==std::optional{net::kHostId}) {
      if (const auto epoch=ents.vehicle_epoch(*id)) { auto& e=g_entries[*id]; set_epoch(e,*epoch); mark_repair(e); }
    }
    Throttle& t = g_throttle[{*id, p.op.op, p.op.a}];
    if (p.op.op!=FixCar && t.sent_at && t.sent.b == p.op.b && t.sent.f == p.op.f) {
      t.waiting.reset();
      continue;
    }
    if (t.sent_at && now - t.sent_at < kOpMinMs) {
      t.waiting = p.op;
      continue;
    }
    t.sent = p.op, t.sent_at = now, t.waiting.reset();
    remember(g_entries[*id], p.op);
    net.send_game(encode(*id, p.op), true);
  }
  if (hosting)
    for (auto& [key, t] : g_throttle)
      if (t.waiting && now - t.sent_at >= kOpMinMs) {
        const std::uint32_t id = std::get<0>(key);
        t.sent = *t.waiting, t.sent_at = now, t.waiting.reset();
        remember(g_entries[id], t.sent);
        net.send_game(encode(id, t.sent), true);
      }

  // Native events/received state drive work. A bounded slow audit catches engine
  // collisions, glass-only hits and third-party changes that bypass script hooks.
  flush_dirty(ents);
  unsigned audit_budget=kAuditBudget;
  const auto status = ents.status();
  for (const auto& s : status) {
    if (s.type != sync::EntityType::Vehicle) continue;
    const n::Handle h = ents.handle_for_id(s.id);
    if (!h || !n::DoesVehicleExist(h)) continue;
    auto it = g_entries.find(s.id);
    if (it == g_entries.end()) {
      if (!hosting && !s.live) continue; // followers are initialized by receive/observation
      it = g_entries.try_emplace(s.id).first;
    }
    Entry& e = it->second;
    const auto epoch=ents.vehicle_epoch(s.id);
    if (!epoch) continue;
    set_epoch(e,*epoch);
    e.missing_since = 0;
    const bool poll=now-e.last_surface_poll>=kSurfaceAuditMs;
    const bool app_poll=hosting && (e.capture_app_dirty || now-e.last_app_poll>=kAppearanceAuditMs);
    const bool work=e.surface_dirty || poll || app_poll || e.app_dirty || e.applied!=h ||
        !e.todo.empty() || e.pending_owner.damage() || e.waiting_repair;
    if (!work || !audit_budget) continue;
    const bool surface_requested=e.surface_dirty;
    --audit_budget;e.last_surface_poll=now;e.surface_dirty=false;
    // Incoming reliable state may arrive AFTER collect_damage ran. Observe any
    // local breaks before replay, never heal an unreported window/tyre first.
    if (!s.live) {
      State before;if (read_state(h,&before)) observe_breaks(s.id,s.sim_owner,h,e,before,net);
    }

    if (app_poll) {
      e.last_app_poll=now;e.capture_app_dirty=false;
      Appearance a;
      if (read_appearance(h, &a) && (!e.polled_app || a != *e.polled_app)) {
        e.polled_app = a, e.app = a;
        net.send_game(encode(s.id, a), true);
      }
    }
    if (s.live) {
      // Host script commands also apply when another peer owns the physics.
      if (!hosting) for (const auto& o:e.todo) {
        apply_op(h,o);
        if (o.op==FixCar) {
          mark_repair(e);
        }
      }
      State before_commit;
      if (e.polled_state && read_state(h,&before_commit) && e.polled_state->broken_since(before_commit).damage()) mark_repair(e);
      const bool commit=e.pending_owner.damage();
      if (commit) {
        State before;
        if (read_state(h,&before)) { auto after=before; after.merge_damage(e.pending_owner); apply_state(h,before,after); }
        e.pending_owner={};
      }
      if (poll || surface_requested || commit || !e.have_state) {
        State st;
        if (read_state(h,&st) && (!e.polled_state || st!=*e.polled_state || commit)) {
          if (e.polled_state && e.polled_state->broken_since(st).damage()) if (!++e.repair) ++e.repair;
          publish_state(s.id,s.sim_owner,e,st,net); // initial healthy state is needed too
        }
      }
      e.applied=h; e.applied_state=e.state; e.app_dirty=false; e.todo.clear();
    } else {
      const bool fresh=e.applied!=h;
      if (!hosting && ((fresh || e.app_dirty) && e.app)) apply_appearance(h,*e.app);
      if (fresh && !hosting) for (const auto& o:e.ops) apply_op(h,o);
      for (const auto& o:e.todo) if (o.op!=FixCar) apply_op(h,o);
      e.todo.clear(); e.app_dirty=false; e.applied=h;
      if (e.have_state) {
        // Local pending breaks cannot be healed by an older owner snapshot.
        e.pending_local.tyres&=static_cast<std::uint8_t>(~e.state.tyres);
        e.pending_local.windows&=static_cast<std::uint8_t>(~e.state.windows);
        e.pending_local.doors&=static_cast<std::uint8_t>(~e.state.doors);
        auto desired=e.state; desired.merge_damage(e.pending_local);
        State native;
        if (read_state(h,&native)) {
          const bool repair=(native.windows&~desired.windows) || (native.doors&~desired.doors);
          const auto posed=ents.vehicle_pose_time(s.id);
          if (repair && !e.waiting_repair) { e.waiting_repair=true; e.repair_time=e.source.time_ms; }
          if (!repair) e.waiting_repair=false;
          if (!repair || (posed && static_cast<std::int32_t>(*posed-e.repair_time)>=0)) {
            if (repair) {
              // FIX_CAR is the confirmed repair API, not an invented crack slider.
              // Wait for the owner's post-repair HP pose, preserve that HP/engine.
              const auto hp=n::GetCarHealth(h); const auto engine=n::GetEngineHealth(h);
              apply_op(h,{FixCar,0,0,0}); n::SetCarHealth(h,hp); n::SetEngineHealth(h,engine);
              read_state(h,&native); e.waiting_repair=false;
            }
            apply_state(h,native,desired); e.applied_state=desired;
          }
        }
      }
    }
    // Baseline AFTER our native replay: do not echo authoritative breaks back.
    State baseline;
    if (read_state(h,&baseline)) { e.observed=baseline; e.observed_handle=h; }
  }

  // Forget vehicles that stayed gone.
  for (auto it = g_entries.begin(); it != g_entries.end();) {
    const bool present = std::any_of(status.begin(), status.end(), [&](const auto& s) { return s.id == it->first; });
    if (present) {
      ++it;
      continue;
    }
    if (!it->second.missing_since) it->second.missing_since = now ? now : 1;
    it = now - it->second.missing_since > 5000 ? g_entries.erase(it) : std::next(it);
  }
}

void on_message(const net::GameMessage& m,sync::EntitySync& ents,net::Session& net) {
  net::Reader r(m.data);
  std::uint8_t type=0,sender=255,kind=255; std::uint32_t id=0;
  if (!r.get(type) || !r.get(sender) || !r.get(kind) || !r.get(id) || type!=kMsg || sender!=m.from) return;
  const auto epoch=ents.vehicle_epoch(id); const auto owner=ents.owner_of(id);
  if (!epoch || !owner) return; // no phantom IDs/cache allocation from untrusted state
  const auto status=net.status();
  const bool connected=m.from==net::kHostId || std::any_of(status.players.begin(),status.players.end(),[&](const auto& p){return p.id==m.from;});
  if (!connected) return;
  if (kind==kState || kind==kDamage) {
    const auto packet=sync::decode_surface(m.data);
    if (!packet || !sync::surface_authorized(*packet,m.from,*owner,*epoch,connected)) return;
    auto& e=g_entries[id]; set_epoch(e,*epoch);
    if (kind==kDamage) {
      if (*owner!=status.my_id || m.from>=net::kMaxPlayers) return;
      auto& seen=e.report_serials[m.from];
      if (seen && !sync::serial_newer(packet->serial,seen)) return;
      seen=packet->serial;
      if (packet->repair!=e.repair) {
        if (e.have_state) net.send_game(sync::encode_surface(e.source),true);
        return;
      }
      e.pending_owner.merge_damage(packet->surface);e.surface_dirty=true;
      log::info("Vehicle surface accepted {} from #{} epoch {} serial {}",id,m.from,*epoch,packet->serial);
    } else {
      if (e.have_state && !sync::serial_newer(packet->serial,e.source.serial)) return;
      if (packet->repair!=e.repair) {
        // Classify pre-repair local breaks under the OLD generation before
        // accepting the new repair baseline; don't resurrect them as fresh damage.
        const auto h=ents.handle_for_id(id);State before;
        if (h && n::DoesVehicleExist(h) && read_state(h,&before)) observe_breaks(id,*owner,h,e,before,net);
        e.pending_local={};
      }
      e.repair=packet->repair;e.source=*packet;e.state=packet->surface;e.have_state=true;e.surface_dirty=true;
    }
    return;
  }
  if (m.from!=net::kHostId) return;
  if (kind==kAppearance) {
    Appearance a;
    if (!r.get(a.c1) || !r.get(a.c2) || !r.get(a.e1) || !r.get(a.e2) || !r.get(a.livery) ||
        !r.get(a.extras) || !r.get(a.dirt) || r.remaining() || a.dirt>15 || (a.extras&~0x3FEu)) return;
    auto colour=[](int c){return c>=-1 && c<=255;};
    if (!colour(a.c1) || !colour(a.c2) || !colour(a.e1) || !colour(a.e2) || a.livery < -1 || a.livery>255) return;
    auto& e=g_entries[id]; e.app=a; e.app_dirty=true;
  } else if (kind==kOp) {
    WireOp o;
    if (!r.get(o.op) || !r.get(o.a) || !r.get(o.b) || !r.get(o.f) || r.remaining() || !std::isfinite(o.f)) return;
    bool valid=false;
    switch (o.op) {
      case OpenDoor: case ShutDoor: valid=o.a>=0 && o.a<6; break;
      case ControlDoor: valid=o.a>=0 && o.a<6 && (o.b==0 || o.b==1) && o.f>=0 && o.f<=1; break;
      case BreakDoor: valid=o.a>=0 && o.a<6 && (o.b==0 || o.b==1); break;
      case SmashWindow: valid=o.a>=0 && o.a<4; break;
      case BurstTyre: case FixTyre: valid=o.a>=0 && std::find(std::begin(kTyres),std::end(kTyres),static_cast<std::uint32_t>(o.a))!=std::end(kTyres); break;
      case CloseAllDoors: case FixCar: valid=true; break;
      case LockDoors: valid=o.a>=0 && o.a<=10; break;
      case ForceLights: valid=o.a>=0 && o.a<=2; break;
      case Siren: case Hazard: case Indicator: case Taxi: case Visible: valid=o.b==0 || o.b==1; break;
      case Livery: valid=o.a>=-1 && o.a<=255; break;
      case Colour: case ExtraColours: valid=o.a>=0 && o.a<=255 && o.b>=0 && o.b<=255; break;
      case ExtraOff: valid=o.a>=1 && o.a<=9 && (o.b==0 || o.b==1); break;
    }
    if (!valid) return;
    auto& e=g_entries[id]; remember(e,o); e.todo.push_back(o);
    if (e.todo.size()>64) e.todo.erase(e.todo.begin());
  }
}

void host_on_player_joined(net::Session& net) {
  for (const auto& [id, e] : g_entries) {
    if (e.app) net.send_game(encode(id, *e.app), true);
    for (const auto& o : e.ops) net.send_game(encode(id, o), true);
    if (e.have_state) net.send_game(sync::encode_surface(e.source),true); // preserve original owner/epoch/serial/time
  }
}

void clear() {
  g_entries.clear();
  g_throttle.clear();
  g_pending.clear();
  g_hosting = g_in_session = false;
  g_local_repairs.clear();g_dirty_handles.clear();g_serial=0;
}

} // namespace ivc::vehicle_props
