#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ivc::net {
enum class InboxDecision { Accept, DiscardSnapshot, Disconnect };
// Transport reliability is metadata, NOT inferred from a message type. In
// particular, reliable EntityState may carry authoritative death/health.
template<class Queue>
InboxDecision admit_game_message(Queue& queue,std::span<const std::uint8_t> data,bool reliable,
    std::uint32_t& dropped,std::size_t soft=2048,std::size_t hard=8192) {
  if (queue.size()<soft) return InboxDecision::Accept;
  const auto old=std::find_if(queue.begin(),queue.end(),[](const auto& q) {
    return !q.reliable && !q.data.empty() && q.data[0]==19;
  });
  if (old!=queue.end()) { queue.erase(old); ++dropped;return InboxDecision::Accept; }
  if (!reliable && !data.empty() && data[0]==19) {++dropped;return InboxDecision::DiscardSnapshot;}
  // Bound memory, but NEVER report silent success after losing lifecycle.
  return queue.size()>=hard ? InboxDecision::Disconnect : InboxDecision::Accept;
}
}
