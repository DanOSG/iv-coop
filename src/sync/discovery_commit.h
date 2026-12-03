#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace ivc::sync {
// Pool discovery is NOT a network birth. Revalidate the exact native reference
// at the next host frame before allocating an ID, changing HP or sending Create.
// This is a one-frame transaction, not a time/stability debounce. Any still-live
// source is eligible on that next frame, however recently it was discovered.
template<std::size_t Capacity> class PedDiscoveryCommit {
 public:
  struct Candidate {std::int32_t handle=0;std::uint32_t model=0;std::uint64_t frame=0;};
  bool observe(std::int32_t handle,std::uint32_t model,std::uint64_t frame) {
    if (!handle || !model) return false;
    for (const auto& p:pending_) if (p.handle==handle) return false;
    for (auto& p:pending_) if (!p.handle) {p={handle,model,frame};return true;}
    return false;
  }
  // Callback revalidates native generation/model and recipient membership. It
  // returns false only for capacity backpressure, keeping a LIVE candidate.
  template<class Commit> void flush(std::uint64_t frame,Commit commit) {
    for (auto& p:pending_) if (p.handle && p.frame<frame && commit(p)) p={};
  }
  std::size_t size() const {std::size_t n=0;for (const auto& p:pending_) n+=p.handle!=0;return n;}
  void clear(){pending_={};}
 private:
  std::array<Candidate,Capacity> pending_{};
};
}
