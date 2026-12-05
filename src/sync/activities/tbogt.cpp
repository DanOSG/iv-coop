#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/natives.h"
#include "game/phone.h"
#include "net/protocol.h"
#include "sync/activities/activities.h"
#include "sync/activities/tbogt.h"
#include "sync/activities/triathlon.h"

// Shared partner-side plumbing of the TBoGT activity adapters (tbogt.h): the host's outbox, the "move your character"
// and "show this text" messages (86) and the dispatch of the triathlon's messages (85).
namespace ivc::activities::tbogt {
namespace {
namespace n = natives;

enum Kind : std::uint8_t { KMove = 0, KText = 1, KHeading = 2 };

std::vector<std::vector<std::uint8_t>> g_out;
DWORD g_host_tick_at = 0;
std::uint8_t g_my_id = 0;
std::uint8_t g_client_id = 0;

struct Move {
  DWORD at_ms = GetTickCount(); // queued moves older than 5 s are dropped (the host's turn logic has moved on)
  bool have_pos = false, have_heading = false;
  n::Vector3 at{};
  float heading = 0;
};
std::vector<Move> g_moves;
std::vector<std::string> g_texts;

net::Writer msg(std::uint8_t kind, std::uint8_t target) {
  net::Writer w;
  w.put(kMsgNotice).put(g_my_id).put(kind).put(target);
  return w;
}

} // namespace

void register_hooks() {}

// An adapter in the activities list only to learn that we are the host (the partner-side ticks must stay quiet then).
void host_tick(const Frame& f) {
  g_host_tick_at = GetTickCount();
  g_my_id = f.my_id;
}

std::uint8_t my_id() { return g_my_id; }
bool is_host_now() { return GetTickCount() - g_host_tick_at < 1000; }

void queue(net::Writer&& w) {
  if (g_out.size() < 64) g_out.push_back(std::move(w.data()));
}

void send_text(std::uint8_t id, const std::string& text) {
  auto w = msg(KText, id);
  const auto len = static_cast<std::uint8_t>(std::min<std::size_t>(text.size(), 120));
  w.put(len);
  for (std::uint8_t i = 0; i < len; ++i) w.put(static_cast<std::uint8_t>(text[i]));
  queue(std::move(w));
}

void send_move(std::uint8_t id, n::Vector3 at, float heading) {
  auto w = msg(KMove, id);
  w.put(at.x).put(at.y).put(at.z).put(heading);
  queue(std::move(w));
}

void send_heading(std::uint8_t id, float heading) {
  auto w = msg(KHeading, id);
  w.put(heading);
  queue(std::move(w));
}

void host_send(net::Session& net) {
  for (auto& d : g_out) net.send_game(std::move(d), true);
  g_out.clear();
}

void on_message(const net::GameMessage& m) {
  if (m.from != net::kHostId || m.data.empty()) return;
  if (m.data[0] == kMsgTriathlon) {
    triathlon::on_message(m);
    return;
  }
  net::Reader r(m.data);
  std::uint8_t type, sender, kind, target;
  if (!r.get(type) || !r.get(sender) || !r.get(kind) || !r.get(target) || target != g_client_id) return;
  if (is_host_now()) return;
  switch (kind) {
    case KMove: {
      Move mv;
      if (!r.get(mv.at.x) || !r.get(mv.at.y) || !r.get(mv.at.z) || !r.get(mv.heading)) return;
      mv.have_pos = mv.have_heading = true;
      if (g_moves.size() < 8) g_moves.push_back(mv);
      break;
    }
    case KHeading: {
      Move mv;
      if (!r.get(mv.heading)) return;
      mv.have_heading = true;
      if (g_moves.size() < 8) g_moves.push_back(mv);
      break;
    }
    case KText: {
      std::uint8_t len;
      if (!r.get(len) || len > 120) return;
      std::string text;
      for (std::uint8_t i = 0; i < len; ++i) {
        std::uint8_t ch;
        if (!r.get(ch)) return;
        text.push_back(static_cast<char>(ch));
      }
      if (g_texts.size() < 8) g_texts.push_back(std::move(text));
      break;
    }
    default:
      break;
  }
}

// Game thread, script context, every frame, on everyone.
void client_tick(std::uint8_t my_id_) {
  g_client_id = my_id_;
  triathlon::client_tick(my_id_);
  if (is_host_now()) {
    g_moves.clear(), g_texts.clear();
    return;
  }
  const n::Ped me = host_ped();
  std::erase_if(g_moves, [](const Move& mv) { return GetTickCount() - mv.at_ms > 5000; });
  if (!me) return;
  for (const Move& mv : g_moves) {
    if (mv.have_pos) {
      if (n::IsCharInAnyCar(me)) n::WarpCharFromCarToCoord(me, mv.at);
      else n::SetCharCoordinatesNoOffset(me, mv.at);
    }
    if (mv.have_heading) n::SetCharHeading(me, mv.heading);
  }
  g_moves.clear();
  for (const std::string& t : g_texts) phone::notify(t);
  g_texts.clear();
}

} // namespace ivc::activities::tbogt
