#pragma once
#include <cstdint>
#include <map>
#include <iterator>

namespace ivc::sync {
// Lossless tombstones: monotonic IDs compress to ranges; never expire safety
// just to cap memory (which would allow a stale Create to resurrect an actor).
class RetiredIds {
 public:
  bool contains(std::uint32_t id) const {
    auto it=ranges_.upper_bound(id);
    return it!=ranges_.begin() && std::prev(it)->second>=id;
  }
  void insert(std::uint32_t id) {
    auto next=ranges_.upper_bound(id);
    if (next!=ranges_.begin()) {
      auto prev=std::prev(next);
      if (prev->second>=id) return;
      if (static_cast<std::uint64_t>(prev->second)+1==id) {
        prev->second=id;
        if (next!=ranges_.end() && static_cast<std::uint64_t>(id)+1==next->first) {
          prev->second=next->second;ranges_.erase(next);
        }
        return;
      }
    }
    if (next!=ranges_.end() && static_cast<std::uint64_t>(id)+1==next->first) {
      const auto end=next->second;ranges_.erase(next);ranges_.emplace(id,end);
    } else ranges_.emplace(id,id);
  }
  void clear() { ranges_.clear(); }
  std::size_t range_count() const { return ranges_.size(); }
 private:
  std::map<std::uint32_t,std::uint32_t> ranges_;
};
}
