#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include "net/session.h"

namespace ivc::sync::police {
inline constexpr std::uint8_t kMessage = 83;
// report: 0 personal snapshot, 1 owner native report, 2 pending targeted crime.
// Revision is actor-specific; transport serial is sender-specific.
struct WantedMessage {
  std::uint8_t report = 0, enabled = 0, level = 0;
  std::uint32_t serial = 0;
  std::uint8_t player = 0;
  std::uint32_t revision = 0;
};
inline bool is_msg(std::span<const std::uint8_t> data) { return !data.empty() && data[0] == kMessage; }
inline std::vector<std::uint8_t> encode(const WantedMessage& m) {
  net::Writer w;
  w.put(kMessage).put(std::uint8_t{0}).put(m.report).put(m.enabled).put(m.level).put(m.serial).put(m.player).put(m.revision);
  return std::move(w.data());
}
inline std::optional<WantedMessage> decode(std::span<const std::uint8_t> data) {
  net::Reader r(data);
  std::uint8_t type = 0, sender = 0;
  WantedMessage m;
  r.get(type), r.get(sender), r.get(m.report), r.get(m.enabled), r.get(m.level), r.get(m.serial), r.get(m.player), r.get(m.revision);
  if (!r.ok() || r.remaining() || type != kMessage || sender >= net::kMaxPlayers ||
      m.report > 2 || m.enabled > 1 || m.level > 6 || m.player >= net::kMaxPlayers || !m.serial) return std::nullopt;
  return m;
}
// Script thread. Suppress independent client dispatch ONLY inside the shared zone.
void tick(bool in_session, bool hosting, bool enabled, bool shared_zone, net::Session& net);
void on_message(const net::GameMessage& m, bool hosting, net::Session& net);
void npc_crime(std::uint8_t source, bool cop, bool fatal, net::Session& net);
void on_player_left(std::uint8_t id);
bool host_active();
std::uint8_t wanted_for(std::uint8_t player);
void observe_native_wanted(std::uint8_t player, std::uint8_t level, net::Session& net);
} // namespace ivc::sync::police
