#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <algorithm>
#include "core/log.h"
namespace ivc {
// Coarse script-thread timings only. No per-entity timers/logs, no native hooks.
// Time outside this function includes engine/render/waits, not necessarily GPU.
class TickProfile {
  using Clock=std::chrono::steady_clock;
  inline static std::array<double,8> sum_{};
  inline static double peak_=0,gap_sum_=0;
  inline static std::uint32_t count_=0;
  inline static auto report_=Clock::now(),previous_=Clock::now();
  Clock::time_point start_=Clock::now(),last_=start_;
 public:
  TickProfile() {gap_sum_+=std::chrono::duration<double,std::milli>(start_-previous_).count();previous_=start_;}
  void mark(unsigned stage) {auto now=Clock::now();sum_[stage]+=std::chrono::duration<double,std::milli>(now-last_).count();last_=now;}
  ~TickProfile() {
    mark(7);const auto end=Clock::now();
    peak_=std::max(peak_,std::chrono::duration<double,std::milli>(end-start_).count());++count_;
    if (end-report_<std::chrono::seconds(5)) return;
    double total=0;for(auto v:sum_)total+=v;
    log::info("Script cost: mean {:.2f}ms peak {:.2f}ms interval {:.2f}ms; setup {:.2f} players {:.2f} hits {:.2f} messages {:.2f} world {:.2f} entities {:.2f} surfaces {:.2f} tail {:.2f}; {} ticks (CPU wall scopes, not GPU FPS)",
      total/count_,peak_,gap_sum_/count_,sum_[0]/count_,sum_[1]/count_,sum_[2]/count_,sum_[3]/count_,sum_[4]/count_,sum_[5]/count_,sum_[6]/count_,sum_[7]/count_,count_);
    sum_={};peak_=gap_sum_=0;count_=0;report_=end;
  }
};
}
