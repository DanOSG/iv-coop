#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include "net/bytes.h"
#include "net/protocol.h"
#include "sync/seat_policy.h"

namespace ivc::sync {
inline constexpr std::uint8_t kNpcHitMessage = 82;
struct NpcHit {
  std::uint32_t entity = 0, serial = 0, epoch = 0, observed_revision = 0;
  std::uint16_t amount = 0;
  std::uint8_t flags = 0;
  std::uint32_t weapon = 0;
  float vx = 0, vy = 0, vz = 0;
  static constexpr std::uint8_t kVehicle = 1, kFatal = 2, kFire = 4, kObservedDeath = 8;
};
inline std::vector<std::uint8_t> encode_npc_hit(const NpcHit& h) {
  net::Writer w;
  w.put(kNpcHitMessage).put(std::uint8_t{0}).put(h.entity).put(h.serial).put(h.epoch).put(h.observed_revision)
      .put(h.amount).put(h.flags).put(h.weapon).put(h.vx).put(h.vy).put(h.vz);
  return std::move(w.data());
}
inline std::optional<NpcHit> decode_npc_hit(std::span<const std::uint8_t> bytes) {
  net::Reader r(bytes);
  std::uint8_t type = 0, sender = 0;
  NpcHit h;
  r.get(type), r.get(sender), r.get(h.entity), r.get(h.serial), r.get(h.epoch), r.get(h.observed_revision);
  r.get(h.amount), r.get(h.flags), r.get(h.weapon), r.get(h.vx), r.get(h.vy), r.get(h.vz);
  if (!r.ok() || r.remaining() || type != kNpcHitMessage || sender >= net::kMaxPlayers || !h.entity || !h.serial ||
      !h.epoch || (h.flags & ~(NpcHit::kVehicle | NpcHit::kFatal | NpcHit::kFire | NpcHit::kObservedDeath)) ||
      (!h.amount && !(h.flags & NpcHit::kVehicle)) ||
      ((h.flags & NpcHit::kObservedDeath) && !(h.flags & NpcHit::kFatal)) ||
      !std::isfinite(h.vx) || !std::isfinite(h.vy) || !std::isfinite(h.vz) ||
      std::fabs(h.vx) > 80 || std::fabs(h.vy) > 80 || std::fabs(h.vz) > 80) return std::nullopt;
  return h;
}
class NpcHitSerials {
 public:
  bool accept(std::uint8_t sender, std::uint32_t serial) {
    if (sender >= last_.size() || !serial || (last_[sender] && !serial_newer(serial, last_[sender]))) return false;
    last_[sender] = serial;
    return true;
  }
  void forget(std::uint8_t sender) { if (sender < last_.size()) last_[sender] = 0; }
  void clear() { last_ = {}; }
 private:
  std::array<std::uint32_t, net::kMaxPlayers> last_{};
};
inline std::uint16_t npc_health_after_hit(std::uint16_t health, std::uint16_t amount, bool fatal) {
  return fatal || amount >= health ? 0 : static_cast<std::uint16_t>(health - amount);
}
} // namespace ivc::sync
