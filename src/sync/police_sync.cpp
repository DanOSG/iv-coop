#include "sync/police_sync.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include "core/game_version.h"
#include "game/native_hooks.h"
#include "sync/entity_sync.h"
#include "core/log.h"
#include "game/natives.h"
#include "game/player_slots.h"
#include "sync/npc_hit_protocol.h"
#include "sync/wanted_policy.h"

namespace ivc::sync::police {
namespace {
namespace n = natives;
// Wire kinds: 0 snapshot, 1 owner native report, 2 unacknowledged targeted crime.
bool g_host = false, g_active = false, g_suppressed = false, g_restore_ignore = false;
bool g_old_cops = true, g_old_ignore = false, g_have_state = false, g_server_enabled = false;
std::uint8_t g_last_reported = 255;
std::uint32_t g_serial = 0, g_last_send = 0, g_last_report = 0, g_seen_crime = 0;
std::array<std::uint32_t, net::kMaxPlayers> g_host_serial{};
std::array<bool, net::kMaxPlayers> g_pending_crime{};
WantedLedger g_wanted;
NpcHitSerials g_reports;
std::uint32_t serial() { if (!++g_serial) ++g_serial; return g_serial; }
bool g_have_radar=false,g_remote_radar_supported=false,g_remote_radar=true;
bool g_radar_leased=false,g_original_radar=true;
std::uint32_t g_radar_serial=0,g_radar_sent_at=0,g_marker_update=0;
struct CopMarker { n::Ped ped=0; n::Blip blip=0; };
std::map<std::uint32_t,CopMarker> g_cop_markers;
std::optional<bool> radar_flag() {
  static const auto address=[]()->std::uintptr_t {
    if (query_game_version()!=kSupportedVersion) return 0;
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // SET_POLICE_RADAR_BLIPS -> BB5170: mov al,[esp+4]; mov [103B718],al; ret.
    // Read only; all state changes below use the native, never a memory write.
    std::array<std::uint8_t,10> bytes{}; SIZE_T copied=0;
    if (!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(base+0x7B5170),bytes.data(),bytes.size(),&copied) || copied!=bytes.size()) return 0;
    std::uint32_t target=0; std::memcpy(&target,bytes.data()+5,sizeof(target));
    if (bytes[0]!=0x8A || bytes[1]!=0x44 || bytes[2]!=0x24 || bytes[3]!=4 || bytes[4]!=0xA2 || bytes[9]!=0xC3 || target!=base+0xC3B718) {
      log::warn("Police radar: CE flag signature unavailable; leaving native radar untouched"); return 0;
    }
    log::info("Police radar: verified CE native visibility lease");
    return target;
  }();
  std::uint8_t value=0; SIZE_T copied=0;
  if (!address || !ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address),&value,1,&copied) || copied!=1) return {};
  return value!=0;
}
void remove_marker(CopMarker& m) {
  if (m.blip && n::DoesBlipExist(m.blip)) n::RemoveBlip(m.blip);
  m={};
}
void clear_markers() {
  for (auto& [id,m]:g_cop_markers) remove_marker(m);
  g_cop_markers.clear();
}
bool radar_lease(bool want) {
  if (!want) {
    if (g_radar_leased) n::invoke(0x14790F9F /* SET_POLICE_RADAR_BLIPS */,g_original_radar);
    g_radar_leased=false;
    return false;
  }
  if (!g_radar_leased) {
    const auto previous=radar_flag();
    if (!previous) return false;
    g_original_radar=*previous; g_radar_leased=true;
    log::info("Police radar: using entity-bound host police markers, not client dispatch");
  }
  n::invoke(0x14790F9F,false);
  return true;
}
bool coop(std::uint8_t id, net::Session& net) {
  const auto status = net.status();
  return std::any_of(status.players.begin(), status.players.end(), [&](const auto& p) {
    return p.id == id && p.role == net::Role::Coop;
  });
}
void publish(std::uint8_t player, net::Session& net) {
  const auto& state = g_wanted.get(player);
  net.send_game(encode({static_cast<std::uint8_t>(g_pending_crime[player] ? 2 : 0),
      static_cast<std::uint8_t>(g_active), state.level, serial(), player, state.revision}), true);
}
bool raise_local(std::uint8_t level) {
  const auto player = n::GetPlayerId(), ped = n::GetPlayerChar(player);
  bool ignored = false;
  if (!ped || !n::DoesCharExist(ped)) return false;
  // Our temporary client suppression is not mission immunity. Preserve the
  // ORIGINAL ignore bit, not the bit we ourselves set to disable local dispatch.
  if (g_suppressed && g_restore_ignore) ignored = g_old_ignore;
  else if (!player_slots::police_ignored(ped, ignored)) return false;
  if (ignored) return false;
  if (level > n::StoreWantedLevel(player)) {
    n::invoke(0x5F3B6079 /* ALTER_WANTED_LEVEL_NO_DROP */, player, level);
    n::invoke(0x705A6ED9 /* APPLY_WANTED_LEVEL_CHANGE_NOW */, player);
  }
  return true; // native wanted cap still applies
}
void raise_personal(std::uint8_t source, std::uint8_t level, net::Session& net, bool fresh_crime = false) {
  if (!g_host || !g_active || source >= net::kMaxPlayers || !coop(source, net)) return;
  if (source == net::kHostId) {
    if (!raise_local(level)) return;
    level = static_cast<std::uint8_t>(std::min<std::uint32_t>(n::StoreWantedLevel(n::GetPlayerId()), 6));
  }
  if (fresh_crime ? g_wanted.crime(source, level) : g_wanted.raise(source, level)) {
    g_pending_crime[source] = source != net::kHostId;
    publish(source, net);
    log::info("Police: personal wanted #{} -> {} (revision {})", source, level, g_wanted.get(source).revision);
  }
}
void suppress(bool want) {
  const auto player = n::GetPlayerId(), ped = n::GetPlayerChar(player);
  if (want && !g_suppressed) {
    g_old_cops = n::invoke<bool>(0x4F9342F3 /* GET_CREATE_RANDOM_COPS */);
    g_restore_ignore = player_slots::police_ignored(ped, g_old_ignore);
    g_suppressed = true;
    log::info("Police: local dispatch suppressed; wanted remains personal");
  }
  if (want) {
    n::invoke(0x5C832C1F /* SET_CREATE_RANDOM_COPS */, false);
    if (g_restore_ignore && ped && n::DoesCharExist(ped)) n::invoke(0x619D51D3 /* SET_POLICE_IGNORE_PLAYER */, player, true);
  } else if (g_suppressed) {
    n::invoke(0x5C832C1F, g_old_cops);
    if (g_restore_ignore) {
      bool unused = false;
      if (!player_slots::police_ignored(ped, unused)) return;
      n::invoke(0x619D51D3, player, g_old_ignore);
    }
    g_suppressed = g_restore_ignore = false;
    log::info("Police: original client dispatch/ignore flags restored");
  }
}
} // namespace

void register_hooks() {
  native_hooks::on(0x5C832C1F,"SET_CREATE_RANDOM_COPS",[](const native_hooks::Call& c) {
    if (g_suppressed) g_old_cops=c.arg<std::uint32_t>(0)!=0;
  });
  native_hooks::on(0x619D51D3,"SET_POLICE_IGNORE_PLAYER",[](const native_hooks::Call& c) {
    if (g_suppressed && g_restore_ignore && c.arg<std::uint32_t>(0)==static_cast<std::uint32_t>(n::GetPlayerId()))
      g_old_ignore=c.arg<std::uint32_t>(1)!=0;
  });
  native_hooks::on(0x14790F9F,"SET_POLICE_RADAR_BLIPS",[](const native_hooks::Call& c) {
    // Our own native writes are excluded by native_hooks. Preserve the latest
    // real client-script intent, including missions that deliberately hide cops.
    if (g_radar_leased) g_original_radar=c.arg<std::uint32_t>(0)!=0;
  });
}
void update_blips(bool active,bool hosting,bool shared_world,const EntitySync& ents,net::Session& net) {
  const auto now=net::steady_ms();
  if (active && hosting && (!g_radar_sent_at || now-g_radar_sent_at>=500)) {
    const auto flag=radar_flag();
    net.send_game(encode({3,static_cast<std::uint8_t>(g_active && flag.has_value()),
        static_cast<std::uint8_t>(flag.value_or(false)),serial(),net::kHostId,0}),true);
    g_radar_sent_at=now;
  }
  const auto my_id=net.status().my_id;
  const bool want=active && !hosting && shared_world && g_active && g_have_state && g_server_enabled &&
      g_have_radar && g_remote_radar_supported && coop(my_id,net);
  if (!radar_lease(want)) { clear_markers(); return; }
  const bool wanted=g_wanted.get(net::kHostId).level || n::StoreWantedLevel(n::GetPlayerId());
  if (!g_remote_radar || !g_original_radar || !wanted) { clear_markers(); return; }
  if (g_marker_update && now-g_marker_update<100) return;
  g_marker_update=now;
  std::set<std::uint32_t> keep;
  for (const auto& s:ents.status()) {
    if (s.type!=EntityType::Ped || !s.police || !s.spawned || !s.health) continue;
    const auto ped=ents.handle_for_id(s.id);
    if (!ped || !n::DoesCharExist(ped) || n::IsCharDead(ped)) continue;
    keep.insert(s.id);
    auto& marker=g_cop_markers[s.id];
    if (marker.ped!=ped || !marker.blip || !n::DoesBlipExist(marker.blip)) {
      remove_marker(marker);
      marker.ped=ped; marker.blip=n::AddBlipForChar(ped);
      if (marker.blip) {
        n::invoke(0x0580462A /* SET_BLIP_AS_FRIENDLY */,marker.blip,false);
        n::ChangeBlipColour(marker.blip,1);
        n::ChangeBlipScale(marker.blip,0.75f);
        n::ChangeBlipDisplay(marker.blip,2);
        n::invoke(0x2ED90276 /* SET_BLIP_AS_SHORT_RANGE */,marker.blip,true);
        n::invoke(0x6C9F2330 /* CHANGE_BLIP_NAME_FROM_ASCII */,marker.blip,"Host police");
      }
    }
  }
  for (auto it=g_cop_markers.begin();it!=g_cop_markers.end();) {
    if (!keep.contains(it->first)) { remove_marker(it->second); it=g_cop_markers.erase(it); }
    else ++it;
  }
}

void tick(bool in_session, bool hosting, bool enabled, bool /*shared_zone*/, net::Session& net) {
  g_host = hosting;
  g_active = in_session && enabled;
  if (!in_session) {
    suppress(false);
    g_have_state = g_server_enabled = false;
    g_have_radar=g_remote_radar_supported=false;
    g_radar_serial=g_radar_sent_at=g_marker_update=0;
    g_host_serial = {};
    g_pending_crime = {};
    g_wanted.clear();
    g_last_send = g_last_report = g_seen_crime = 0;
    g_last_reported = 255;
    g_reports.clear();
    return;
  }
  const auto player = n::GetPlayerId(), ped = n::GetPlayerChar(player);
  if (!ped || !n::DoesCharExist(ped)) return;
  const auto now = net::steady_ms();
  const auto level = static_cast<std::uint8_t>(std::min<std::uint32_t>(n::StoreWantedLevel(player), 6));
  if (hosting) {
    suppress(false);
    const bool changed = g_wanted.set(net::kHostId, level);
    if (changed) publish(net::kHostId, net);
    if (g_server_enabled != g_active || now - g_last_send >= 500) {
      g_server_enabled = g_active, g_last_send = now;
      for (const auto& peer : net.status().players)
        if (peer.role == net::Role::Coop) publish(peer.id, net);
    }
    return;
  }
  const auto my_id = net.status().my_id;
  const bool eligible = g_active && coop(my_id, net);
  // One police authority throughout the shared ambient world. The old130/155m
  // dispatch gate re-enabled client cops while host cop replicas still existed.
  // Do not conceal a second active dispatch system behind source-only markers.
  suppress(eligible && (!g_have_state || g_server_enabled));
  if (!eligible || !g_have_state || my_id >= net::kMaxPlayers) return;
  // Report rises AND natural escape/death reductions. An ordinary server
  // snapshot never writes our native wanted: it may be an echo of older input.
  if (level != g_last_reported || now - g_last_report >= 500) {
    const auto revision = g_wanted.get(my_id).revision;
    net.send_game(encode({1, 1, level, serial(), my_id, revision}), true);
    g_last_reported = level, g_last_report = now;
  }
}
void on_message(const net::GameMessage& m, bool hosting, net::Session& net) {
  const auto msg = decode(m.data);
  if (!msg) return;
  if (hosting) {
    if (!g_active || msg->report != 1 || !msg->enabled || msg->player != m.from ||
        !coop(m.from, net) || !g_reports.accept(m.from, msg->serial)) return;
    if (!g_wanted.can_report(m.from, msg->level, msg->revision)) {
      publish(m.from, net); // report predates a new crime; retry with the current revision
      return;
    }
    const bool pending = g_pending_crime[m.from];
    g_pending_crime[m.from] = false;
    if (g_wanted.set(m.from, msg->level) || pending) publish(m.from, net);
    return;
  }
  if (msg->report==3) {
    if (m.from!=net::kHostId || (g_radar_serial && !serial_newer(msg->serial,g_radar_serial))) return;
    g_radar_serial=msg->serial;
    g_have_radar=true; g_remote_radar_supported=msg->enabled!=0; g_remote_radar=msg->level!=0;
    return;
  }
  if (m.from != net::kHostId || msg->report == 1 ||
      (g_host_serial[msg->player] && !serial_newer(msg->serial, g_host_serial[msg->player]))) return;
  g_host_serial[msg->player] = msg->serial;
  if (!g_wanted.apply(msg->player, msg->level, msg->revision)) return;
  if (msg->player != net.status().my_id) return;
  g_have_state = true;
  g_server_enabled = msg->enabled != 0;
  if (msg->report == 2 && msg->enabled &&
      (!g_seen_crime || serial_newer(msg->revision, g_seen_crime))) {
    g_seen_crime = msg->revision;
    raise_local(msg->level); // ONLY the perpetrator; never the host/innocent passenger
    g_last_reported = 255, g_last_report = 0;
  }
}
void npc_crime(std::uint8_t source, bool cop, bool fatal, net::Session& net) {
  raise_personal(source, cop ? (fatal ? 3 : 2) : (fatal ? 2 : 1), net, true);
}
void observe_native_wanted(std::uint8_t player, std::uint8_t level, net::Session& net) {
  raise_personal(player, level, net);
}
void on_player_left(std::uint8_t id) {
  g_reports.forget(id);
  g_wanted.forget(id);
  if (id < net::kMaxPlayers) g_pending_crime[id] = false, g_host_serial[id] = 0;
}
bool host_active() { return g_host && g_active; }
std::uint8_t wanted_for(std::uint8_t player) { return player < net::kMaxPlayers ? g_wanted.get(player).level : 0; }
} // namespace ivc::sync::police
