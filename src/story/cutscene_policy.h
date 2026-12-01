#pragma once
#include <cstdint>
namespace ivc::story::cutscene {
enum class Progress { Waiting, Finished, LoadTimeout, Stalled, PlaybackTimeout };
// Native HAS_FINISHED is also true while inactive/before playback. Loaded alone
// is not proof either (CE returns pending-load-count == 0 even before INIT).
struct PlaybackWatch {
  static constexpr std::uint32_t kLoadMs = 45000, kStallMs = 45000, kMaxMs = 600000;
  std::uint32_t since = 0, last_advance = 0, finish_since = 0;
  int last_clock = 0;
  bool initial_skip = false, started = false, ready = false, saw_skip = false, finishing = false;
  void reset(std::uint32_t now, int clock, bool skipped) {
    since = last_advance = now;
    finish_since = 0, last_clock = clock;
    initial_skip = skipped;
    started = ready = saw_skip = finishing = false;
  }
  Progress sample(std::uint32_t now, bool finished, bool loaded, int clock, bool skipped, bool paused = false) {
    const bool advanced = clock > 0 && clock != last_clock;
    last_clock = clock;
    const bool was_started = started;
    saw_skip = saw_skip || (skipped && !initial_skip);
    started = started || (!finished && loaded) || advanced || saw_skip;
    ready = ready || (started && loaded) || saw_skip;
    if ((!was_started && started) || advanced || paused) last_advance = now;
    if (started && finished && (loaded || saw_skip) && now - since >= 1000) {
      if (!finishing) finishing = true, finish_since = now;
      if (now - finish_since >= 200) return Progress::Finished;
    } else finishing = false;
    if (!ready && now - since >= kLoadMs) return Progress::LoadTimeout;
    if (started && !paused && now - last_advance >= kStallMs) return Progress::Stalled;
    if (now - since >= kMaxMs) return Progress::PlaybackTimeout;
    return Progress::Waiting;
  }
};
} // namespace ivc::story::cutscene
