#include "story/cutscene.h"
#include <windows.h>
#include <optional>
#include <string>
#include "core/log.h"
#include "game/native_hooks.h"
#include "game/natives.h"
#include "net/bytes.h"
#include "story/cutscene_policy.h"
#include "story/scene_cam.h"
#include "story/story_protocol.h"
#include "story/story_sync.h"
#include "sync/seat_policy.h"

namespace ivc::story::cutscene {
namespace {
namespace n = natives;
using n::invoke;
using native_hooks::Call;
constexpr std::uint32_t kStartNow = 0x53591DD7, kInit = 0x47E50BD3, kStart = 0x5F752F19, kStop = 0x50FF1428,
    kClearNamed = 0x62EF058E, kHasFinished = 0x4ECE1AD2, kLoaded = 0x5DE43980,
    kClock = 0x7DF26C8C, kSkipped = 0x18F01E80, kPaused = 0x6C4568A7;
constexpr DWORD kPrepareMs = 15000, kStopMs = 15000, kRestoreMs = 15000;
Callbacks g_cb;
struct Start {
  std::string name;
  std::uint32_t sequence = 0;
  int clock = 0;
  bool skipped = false, ended = false;
};
bool g_hosting = false, g_host_active = false;
std::string g_init_name, g_host_name;
std::optional<Start> g_host_started;
std::uint32_t g_host_sequence = 0;
PlaybackWatch g_host_watch;
bool story_call(const Call& c) { return g_hosting && is_story_script(c.script); }
void capture_start(const std::string& name) {
  if (!name.empty()) g_host_started = Start{name, 0, invoke<int>(kClock), invoke<bool>(kSkipped)};
}
void send(net::Session& net, StoryMsg type, const std::string& name, std::uint32_t sequence) {
  net::Writer w;
  w.put(type).put(std::uint8_t{0}).put(make_key(name)).put(sequence);
  net.send_game(std::move(w.data()), true);
}
Progress observe(PlaybackWatch& watch, DWORD now) {
  return watch.sample(now, invoke<bool>(kHasFinished), invoke<bool>(kLoaded), invoke<int>(kClock),
      invoke<bool>(kSkipped), invoke<bool>(kPaused));
}
const char* reason(Progress p) {
  switch (p) {
    case Progress::Finished: return "finished";
    case Progress::LoadTimeout: return "load timeout";
    case Progress::Stalled: return "native clock stalled";
    case Progress::PlaybackTimeout: return "playback timeout";
    default: return "waiting";
  }
}

enum class State { Idle, Becoming, Playing, Stopping, Restoring };
State g_state = State::Idle;
Start g_current;
std::optional<Start> g_pending;
std::uint32_t g_last_start = 0;
bool g_host_ended = false, g_superseded = false, g_issued = false;
bool g_restore_control = false, g_restore_screen = false, g_released_scene_fade = false;
DWORD g_since = 0, g_stop_again = 0;
PlaybackWatch g_watch;
void diagnostics(const char* stage) {
  log::info("Cutscene #{} {}: {} (loaded {}, finished {}, clock {}, skipped {})", g_current.sequence,
      g_current.name, stage, invoke<bool>(kLoaded), invoke<bool>(kHasFinished), invoke<int>(kClock), invoke<bool>(kSkipped));
}
void restore_owned_state() {
  // CLEAR_NAMED handles the native cutscene camera. The mirrored camera was
  // suspended before entry; do not globally destroy someone else's cameras.
  if (g_issued) {
    if (g_restore_control) invoke(0x1A6203EA /* SET_PLAYER_CONTROL */, n::GetPlayerId(), true);
    if (g_restore_screen && (invoke<bool>(0x59EE3A11 /* IS_SCREEN_FADED_OUT */) ||
        invoke<bool>(0x0A940E03 /* IS_SCREEN_FADING_OUT */)))
      invoke(0x04D72200 /* DO_SCREEN_FADE_IN */, std::uint32_t{500});
  }
  g_issued = g_restore_control = g_restore_screen = false;
}
void restoring(DWORD now, const char* why) {
  if (g_issued) invoke(kClearNamed, g_current.name.c_str());
  g_state = State::Restoring, g_since = now;
  diagnostics(why);
}
void stopping(DWORD now, const char* why) {
  if (!g_issued) { restoring(now, why); return; }
  invoke(kStop);
  g_state = State::Stopping, g_since = g_stop_again = now;
  diagnostics(why);
}
} // namespace
void set_callbacks(Callbacks cb) { g_cb = std::move(cb); }
void register_hooks() {
  // Capture clock/skip BEFORE START resets them; observing an old skip flag is
  // otherwise indistinguishable from skipping this new scene immediately.
  native_hooks::before(kStartNow, "START_CUTSCENE_NOW", [](const Call& c) {
    if (story_call(c)) capture_start(c.str(0));
  });
  native_hooks::on(kInit, "INIT_CUTSCENE", [](const Call& c) {
    if (story_call(c)) g_init_name = c.str(0);
  });
  native_hooks::before(kStart, "START_CUTSCENE", [](const Call& c) {
    if (story_call(c)) capture_start(g_init_name);
  });
}
void host_tick(bool hosting, net::Session& net) {
  g_hosting = hosting;
  if (!hosting) { g_host_started.reset(); g_host_active = false; return; }
  const DWORD now = GetTickCount();
  if (g_host_started) {
    if (g_host_active) send(net, StoryMsg::CutsceneEnd, g_host_name, g_host_sequence);
    if (!++g_host_sequence) ++g_host_sequence;
    g_host_name = g_host_started->name;
    g_host_watch.reset(now, g_host_started->clock, g_host_started->skipped);
    send(net, StoryMsg::CutsceneStart, g_host_name, g_host_sequence);
    log::info("Cutscene: host started {} #{}", g_host_name, g_host_sequence);
    g_host_started.reset();
    g_host_active = true;
  }
  if (!g_host_active) return;
  const bool was_started = g_host_watch.started;
  const auto progress = observe(g_host_watch, now);
  if (!was_started && g_host_watch.started)
    log::info("Cutscene: host observed playback {} #{} (clock {})", g_host_name, g_host_sequence, invoke<int>(kClock));
  if (progress != Progress::Waiting) {
    send(net, StoryMsg::CutsceneEnd, g_host_name, g_host_sequence);
    g_host_active = false;
    // Never STOP/CLEAR the host's mission here: only end the joiners' replay.
    log::info("Cutscene: host {} #{} {} after {} s (loaded {}, clock {}, skipped {})", g_host_name,
        g_host_sequence, reason(progress), (now - g_host_watch.since)/1000,
        invoke<bool>(kLoaded), invoke<int>(kClock), invoke<bool>(kSkipped));
  }
}
void client_apply(std::span<const std::uint8_t> msg) {
  net::Reader r(msg);
  StoryMsg type;
  std::uint8_t sender = 255;
  Key name{};
  std::uint32_t sequence = 0;
  if (!r.get(type) || !r.get(sender) || !r.get(name) || !r.get(sequence) || !sequence ||
      sender != net::kHostId || !r.ok() || r.remaining()) return;
  if (type == StoryMsg::CutsceneStart) {
    if (g_last_start && !sync::serial_newer(sequence, g_last_start)) return;
    const auto text = to_string(name);
    if (text.empty()) return;
    g_last_start = sequence;
    g_pending = Start{text, sequence};
    if (g_state != State::Idle) g_superseded = true;
  } else if (type == StoryMsg::CutsceneEnd) {
    if (g_pending && sequence == g_pending->sequence) g_pending->ended = true;
    if (g_state != State::Idle && sequence == g_current.sequence) g_host_ended = true;
  }
}
void client_tick() {
  const DWORD now = GetTickCount();
  switch (g_state) {
    case State::Idle:
      if (g_pending) {
        if (g_pending->ended) { g_pending.reset(); break; }
        g_current = *g_pending;
        g_pending.reset();
        g_host_ended = g_superseded = g_issued = false;
        // Release only the scene-camera/fade that our other module owns before
        // taking a snapshot of the underlying player's original control state.
        g_released_scene_fade = scene_cam::suspend_for_cutscene();
        g_state = State::Becoming, g_since = now;
        log::info("Cutscene #{} {}: preparing", g_current.sequence, g_current.name);
      }
      break;
    case State::Becoming:
      if (g_host_ended || g_superseded || now - g_since >= kPrepareMs) {
        restoring(now, "preparation cancelled/timed out"); break;
      }
      if (invoke<bool>(kPaused) || (g_cb.begin && !g_cb.begin())) break;
      g_restore_control = invoke<bool>(0x30CD2F1F /* IS_PLAYER_CONTROL_ON */, n::GetPlayerId());
      g_restore_screen = g_released_scene_fade || (!invoke<bool>(0x59EE3A11) && !invoke<bool>(0x0A940E03));
      g_watch.reset(now, invoke<int>(kClock), invoke<bool>(kSkipped));
      g_issued = true;
      invoke(kStartNow, g_current.name.c_str());
      g_state = State::Playing, g_since = now;
      diagnostics("start requested");
      break;
    case State::Playing: {
      if (g_host_ended || g_superseded) { stopping(now, "host ended/replaced replay"); break; }
      const bool was_started = g_watch.started;
      const auto progress = observe(g_watch, now);
      if (!was_started && g_watch.started) diagnostics("playback observed");
      if (progress == Progress::Finished) restoring(now, "native playback finished");
      else if (progress != Progress::Waiting) stopping(now, reason(progress));
      break;
    }
    case State::Stopping:
      if ((now - g_since >= 200 && invoke<bool>(kHasFinished)) || now - g_since >= kStopMs) {
        restoring(now, now - g_since >= kStopMs ? "forced clear after stop deadline" : "native stopped");
      } else if (now - g_stop_again >= 5000) { invoke(kStop); g_stop_again = now; }
      break;
    case State::Restoring:
      if (!g_cb.end || g_cb.end()) {
        restore_owned_state();
        log::info("Cutscene #{} {}: restoration complete", g_current.sequence, g_current.name);
        g_state = State::Idle;
      } else if (now - g_since >= kRestoreMs) {
        if (g_cb.abort) g_cb.abort(); // retain a deferred model restore, not an infinite black screen
        restore_owned_state();
        log::warn("Cutscene #{} {}: restore deadline; control/screen released, model restore deferred",
            g_current.sequence, g_current.name);
        g_state = State::Idle;
      }
      break;
  }
}
bool playing() { return g_host_active || g_state != State::Idle; }
void clear() {
  g_host_started.reset();
  g_host_active = false;
  g_pending.reset();
  g_last_start = 0;
  if (g_state == State::Becoming) restoring(GetTickCount(), "session cleared during preparation");
  else if (g_state == State::Playing) stopping(GetTickCount(), "session cleared during replay");
  // Stopping/Restoring keep their ORIGINAL deadline across repeated clears.
}
} // namespace ivc::story::cutscene
