#include "sync/police_sync.h"
#include <algorithm>
#include <array>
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

void tick(bool in_session, bool hosting, bool enabled, bool shared_zone, net::Session& net) {
  g_host = hosting;
  g_active = in_session && enabled;
  if (!in_session) {
    suppress(false);
    g_have_state = g_server_enabled = false;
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
  suppress(eligible && shared_zone && (!g_have_state || g_server_enabled));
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
