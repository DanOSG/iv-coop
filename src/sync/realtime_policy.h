#pragma once
#include <algorithm>
#include <cstdint>

namespace ivc::sync {
// Wall-clock millisecond cadence. Keep fractional credit across frames rather
// than rounding every 30Hz interval to 33ms, or resetting the deadline to now.
// One-ms tolerance handles quantized 30FPS timestamps without dropping to20Hz.
class SendCadence {
 public:
  bool due(std::uint32_t now, std::uint32_t hz) {
    hz = std::clamp<std::uint32_t>(hz, 1, 120);
    if (!started_ || hz != hz_) { mark(now, hz); return true; }
    const auto elapsed = now - last_;
    last_ = now;
    if (!elapsed) return false;
    if (elapsed > 250) { credit_ = 0; return true; } // no catch-up burst after a stall
    credit_ += static_cast<std::int64_t>(elapsed) * hz;
    if (credit_ + hz < 1000) return false;
    credit_ -= 1000;
    if (credit_ >= 1000) credit_ %= 1000; // at most one snapshot per game frame
    return true;
  }
  void mark(std::uint32_t now, std::uint32_t hz) {
    started_ = true; last_ = now; hz_ = std::clamp<std::uint32_t>(hz, 1, 120); credit_ = 0;
  }
  void reset() { started_ = false; credit_ = 0; }
 private:
  bool started_ = false;
  std::uint32_t last_ = 0, hz_ = 0;
  std::int64_t credit_ = 0;
};

} // namespace ivc::sync
