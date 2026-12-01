#pragma once
#include <algorithm>
#include <cstdint>
namespace ivc::sync {
inline std::uint16_t observe_shots(std::uint16_t source,std::uint16_t& last,bool& have) {
  if (!have) { last=source; have=true; return 0; }
  const auto diff=static_cast<std::uint16_t>(source-last);
  if (diff>=0x8000u) return 0; // stale/interpolated snapshot must NEVER rewind the counter
  last=source;
  return diff<200 ? std::min<std::uint16_t>(diff,5) : 0;
}
struct VisualShotBudget {
  unsigned remaining=0;
  std::uint32_t queued_at=0;
  void queue(unsigned shots,std::uint32_t now) {
    if (now-queued_at>=1500) remaining=0;
    if (shots) { remaining=std::min(5u,remaining+std::min(5u,shots)); queued_at=now; }
  }
  bool take(std::uint32_t now) {
    if (now-queued_at>=1500) remaining=0;
    if (!remaining) return false;
    --remaining; return true;
  }
  void discard() { remaining=0; }
};
} // namespace ivc::sync
