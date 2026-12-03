#pragma once
// Engine-independent seat arbitration. Only the host mutates this ledger.
#include <array>
#include <cstdint>
#include <optional>

namespace ivc::sync {

struct SeatClaim {
  std::uint32_t vehicle = 0, request = 0, revision = 0, since_ms = 0;
  std::int8_t seat = -1;
  bool confirmed = false;
};

// A release belongs to one claim, not to the player's entire in-car lifetime.
// A blocked-door driver->passenger transition can replace the claim in one tick.
struct SeatReleaseGate {
  std::uint32_t vehicle=0,request=0;
  bool sent_for(const SeatClaim& c) const {return vehicle && vehicle==c.vehicle && request==c.request;}
  void mark(const SeatClaim& c) {vehicle=c.vehicle;request=c.request;}
  void clear() {vehicle=request=0;}
};

inline bool confirmed_actor_handoff(const SeatClaim& claim,std::uint32_t actual_vehicle,std::int8_t actual_seat) {
  return claim.confirmed && actual_vehicle && claim.vehicle==actual_vehicle &&
      actual_seat>=-1 && actual_seat<8 && claim.seat==actual_seat;
}

inline bool serial_newer(std::uint32_t a, std::uint32_t b) {
  return a != b && static_cast<std::int32_t>(a - b) > 0;
}

class SeatLedger {
 public:
  static constexpr std::size_t kPlayers = 8;
  static constexpr std::uint32_t kReservationMs = 10000;
  const SeatClaim& get(std::uint8_t player) const { return seats_[player]; }
  bool occupied(std::uint32_t vehicle, std::int8_t seat, std::uint8_t except = 255) const {
    for (std::size_t p = 0; p < kPlayers; ++p)
      if (p != except && seats_[p].vehicle == vehicle && seats_[p].seat == seat) return true;
    return false;
  }
  bool reserve(std::uint8_t player, std::uint32_t vehicle, std::int8_t seat,
               std::uint32_t request, std::uint32_t now) {
    if (player >= kPlayers || !vehicle || !request || seat < -1 || seat >= 8) return false;
    auto& s = seats_[player];
    if (s.request == request) return s.vehicle == vehicle && s.seat == seat; // retransmit, no lease extension
    if (s.request && !serial_newer(request, s.request)) return false;
    // A confirmed passenger may atomically reserve the vacant wheel in the
    // SAME car. Never grant two vehicles or steal another player's reservation.
    if ((s.vehicle && !(s.confirmed && s.vehicle == vehicle && s.seat >= 0 && seat == -1)) ||
        occupied(vehicle, seat, player)) return false;
    const auto revision = s.revision + 1;
    s = {vehicle, request, revision, now, seat, false};
    return true;
  }
  bool commit(std::uint8_t player, std::uint32_t request, std::uint32_t now) {
    if (player >= kPlayers) return false;
    auto& s = seats_[player];
    if (!s.vehicle || s.request != request) return false;
    if (s.confirmed) return true;
    if (now - s.since_ms >= kReservationMs) return false;
    s.confirmed = true;
    ++s.revision;
    return true;
  }
  bool release(std::uint8_t player, std::uint32_t request = 0) {
    if (player >= kPlayers) return false;
    auto& s = seats_[player];
    if (!s.vehicle || (request && s.request != request)) return false;
    s.vehicle = 0;
    s.confirmed = false;
    ++s.revision; // keep last request: an old delayed request must not reacquire the seat
    return true;
  }
  bool expire(std::uint8_t player, std::uint32_t now) {
    if (player >= kPlayers) return false;
    const auto& s = seats_[player];
    return s.vehicle && !s.confirmed && now - s.since_ms >= kReservationMs && release(player, s.request);
  }
  bool apply(std::uint8_t player, const SeatClaim& incoming) {
    if (player >= kPlayers || (incoming.vehicle && (incoming.seat < -1 || incoming.seat >= 8))) return false;
    auto& s = seats_[player];
    if (!serial_newer(incoming.revision, s.revision)) return false;
    s = incoming;
    return true;
  }
  void clear() { seats_ = {}; }
 private:
  std::array<SeatClaim, kPlayers> seats_{};
};

// Enter/exit share a physical key on most layouts. Never interpret the held entry
// press as another request or exit; the game adapter suppresses auto-exit until up.
class EntryLatch {
 public:
  bool update(bool down) {
    const bool edge = down && !was_down_;
    was_down_ = down;
    return edge;
  }
  void reset() { was_down_ = true; }
 private:
  bool was_down_ = true;
};

} // namespace ivc::sync
