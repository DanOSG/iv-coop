#pragma once
#include <span>
#include <vector>
#include "net/bytes.h"
#include "sync/seat_policy.h"

namespace ivc::sync {
inline constexpr std::uint8_t kSeatMessage = 81;
enum class SeatOp : std::uint8_t { Request = 1, Commit, Release, State, Denied };
struct SeatMessage {
  SeatOp op = SeatOp::Request;
  std::uint8_t player = 0;
  SeatClaim claim;
};
inline bool is_seat_message(std::span<const std::uint8_t> data) { return !data.empty() && data[0] == kSeatMessage; }
inline std::vector<std::uint8_t> encode_seat(const SeatMessage& m) {
  net::Writer w;
  w.put(kSeatMessage).put(std::uint8_t{0}).put(m.op).put(m.player).put(m.claim.vehicle)
      .put(m.claim.request).put(m.claim.revision).put(m.claim.seat).put(static_cast<std::uint8_t>(m.claim.confirmed));
  return std::move(w.data());
}
inline std::optional<SeatMessage> decode_seat(std::span<const std::uint8_t> data) {
  net::Reader r(data);
  SeatMessage m;
  std::uint8_t type = 0, sender = 0, confirmed = 0;
  r.get(type), r.get(sender), r.get(m.op), r.get(m.player), r.get(m.claim.vehicle), r.get(m.claim.request);
  r.get(m.claim.revision), r.get(m.claim.seat), r.get(confirmed);
  if (!r.ok() || r.remaining() || type != kSeatMessage || m.player >= SeatLedger::kPlayers || confirmed > 1 ||
      m.op < SeatOp::Request || m.op > SeatOp::Denied || m.claim.seat < -1 || m.claim.seat >= 8) return std::nullopt;
  m.claim.confirmed = confirmed != 0;
  return m;
}
} // namespace ivc::sync
