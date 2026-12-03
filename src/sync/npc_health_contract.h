#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include "sync/npc_hit_protocol.h"

namespace ivc::sync {
inline constexpr std::uint8_t kNpcHealthMessage=84;
struct NpcHealth {
  std::uint32_t entity=0,epoch=0,revision=0;
  std::uint16_t health=0;
  std::array<std::uint32_t,net::kMaxPlayers> acknowledged{};
};
inline std::vector<std::uint8_t> encode_npc_health(const NpcHealth& h) {
  net::Writer w;
  w.put(kNpcHealthMessage).put(std::uint8_t{0}).put(h.entity).put(h.epoch).put(h.revision).put(h.health);
  for (auto serial:h.acknowledged) w.put(serial);
  return std::move(w.data());
}
inline std::optional<NpcHealth> decode_npc_health(std::span<const std::uint8_t> bytes) {
  net::Reader r(bytes); std::uint8_t type=0,sender=0; NpcHealth h;
  r.get(type),r.get(sender),r.get(h.entity),r.get(h.epoch),r.get(h.revision),r.get(h.health);
  for (auto& serial:h.acknowledged) r.get(serial);
  if (!r.ok() || r.remaining() || type!=kNpcHealthMessage || sender!=net::kHostId || !h.entity || !h.epoch) return {};
  return h;
}
// Optimistic native HP, with explicit acknowledgements. A stale live snapshot
// must not heal a locally shot/killed actor while its reliable hit is in flight.
class NpcHealthContract {
 public:
  void reset(std::uint16_t health,std::uint32_t revision) {
    health_=health; revision_=revision; pending_.clear(); acknowledged_=0;
  }
  void hit(std::uint32_t serial,std::uint16_t amount,bool fatal) {
    pending_.push_back({serial,amount,fatal});
  }
  bool pending() const { return !pending_.empty(); }
  std::size_t pending_count() const { return pending_.size(); }
  void acknowledge(std::uint16_t health,std::uint32_t revision,std::uint32_t serial) {
    // Even an older health revision can acknowledge an earlier local event.
    if (serial && (!acknowledged_ || serial_newer(serial,acknowledged_))) acknowledged_=serial;
    while (!pending_.empty() && acknowledged_ && !serial_newer(pending_.front().serial,acknowledged_)) pending_.pop_front();
    if (revision==revision_ || serial_newer(revision,revision_)) { health_=health; revision_=revision; }
  }
  void snapshot(std::uint16_t health,std::uint32_t revision) {
    // Death is always authoritative. For live HP wait for the atomic health+ack
    // packet, not an unreliable state that may already include our own damage.
    if (!pending() || !health) acknowledge(health,revision,0);
  }
  std::uint16_t shown_health() const {
    auto hp=health_;
    for (const auto& hit:pending_) hp=npc_health_after_hit(hp,hit.amount,hit.fatal);
    return hp;
  }
 private:
  struct Pending { std::uint32_t serial; std::uint16_t amount; bool fatal; };
  std::uint16_t health_=200;
  std::uint32_t revision_=0,acknowledged_=0;
  std::deque<Pending> pending_;
};
} // namespace ivc::sync
