#pragma once
// TBoGT activity extras shared by fight_club, drug_wars and triathlon (docs/activities/tbogt_fights_drugwars_triathlon.md):
// the partner-side messages and one outbox. Wiring: remote_players dispatches messages with tbogt::is_msg(d) to
// tbogt::on_message(m); every frame (script context) call client_tick(my_id) on everyone and, on the host, host_send(net).
//
// Message 86 (notices and moves, host -> one partner):  [86][sender][kind][target id][...]
//   kind 0 move    : x y z f32, heading f32     put your character here (fight club: ring / waiting spot)
//   kind 1 text    : len u8, chars              a phone-box text (results, whose turn it is)
//   kind 2 heading : heading f32                turn your character
// Message 85 is the triathlon's (triathlon.h); it shares the outbox.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "game/natives.h"
#include "net/bytes.h"
#include "net/session.h"

namespace ivc::activities::tbogt {

constexpr std::uint8_t kMsgNotice = 86, kMsgTriathlon = 85;
inline bool is_msg(std::span<const std::uint8_t> d) { return !d.empty() && (d[0] == kMsgNotice || d[0] == kMsgTriathlon); }

void on_message(const net::GameMessage& m);
void client_tick(std::uint8_t my_id);
void host_send(net::Session& net);

// Host side, for the adapters: queue a game message (sent reliably by host_send).
void queue(net::Writer&& w);
void send_text(std::uint8_t id, const std::string& text);
void send_move(std::uint8_t id, natives::Vector3 at, float heading);
void send_heading(std::uint8_t id, float heading);
// The host's id as the messages' sender (set by tbogt::host_tick each frame).
std::uint8_t my_id();
// True on the machine hosting right now (host_tick ran within the last second).
bool is_host_now();

} // namespace ivc::activities::tbogt
