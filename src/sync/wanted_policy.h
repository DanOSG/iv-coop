#pragma once
#include <array>
#include <cstdint>
#include "sync/seat_policy.h"

namespace ivc::sync {
// No proximity/car/party propagation: every entry belongs to exactly one actor.
struct PersonalWanted {
  std::uint8_t level = 0;
  std::uint32_t revision = 0;
};
class WantedLedger {
 public:
  static constexpr std::size_t kPlayers = 8;
  const PersonalWanted& get(std::uint8_t player) const { return levels_[player]; }
  bool set(std::uint8_t player, std::uint8_t level) {
    if (player >= kPlayers || level > 6 || levels_[player].level == level) return false;
    auto& s = levels_[player];
    s.level = level;
    if (!++s.revision) ++s.revision;
    return true;
  }
  bool raise(std::uint8_t player, std::uint8_t level) {
    return player < kPlayers && level <= 6 && level > levels_[player].level && set(player, level);
  }
  bool crime(std::uint8_t player, std::uint8_t minimum) {
    if (player >= kPlayers || minimum > 6) return false;
    auto& s = levels_[player];
    if (minimum > s.level) s.level = minimum;
    if (!++s.revision) ++s.revision; // a new SAME-level crime also invalidates old escape reports
    return true;
  }
  // Client may lower its own wanted after evading police, but not using a
  // report captured BEFORE a newer server crime/mission update.
  bool can_report(std::uint8_t player, std::uint8_t level, std::uint32_t acknowledged_revision) const {
    return player < kPlayers && level <= 6 && levels_[player].revision == acknowledged_revision;
  }
  bool apply(std::uint8_t player, std::uint8_t level, std::uint32_t revision) {
    if (player >= kPlayers || level > 6) return false;
    auto& s = levels_[player];
    if (revision == s.revision) return level == s.level;
    if (!serial_newer(revision, s.revision)) return false;
    s = {level, revision};
    return true;
  }
  void forget(std::uint8_t player) {
    if (player >= kPlayers) return;
    auto& s = levels_[player];
    s.level = 0;
    if (!++s.revision) ++s.revision; // invalidate old reports even when level already was zero
  }
  void clear() { levels_ = {}; }
 private:
  std::array<PersonalWanted, kPlayers> levels_{};
};
} // namespace ivc::sync
