#pragma once
#include <cstdint>
namespace ivc::model_swap {
inline constexpr std::uint32_t kRenderQuietMs=400;
inline bool swap_quiet_ready(std::uint32_t now,std::uint32_t moved_at,std::uint32_t swapped_at) {
  return now-moved_at>=kRenderQuietMs && (!swapped_at || now-swapped_at>=kRenderQuietMs);
}
} // namespace ivc::model_swap
