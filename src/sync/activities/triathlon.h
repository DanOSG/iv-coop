#pragma once
// Triathlon (TBoGT racesp type 7: parachute, boat, car) partner side, message 85. Dispatched through tbogt::on_message /
// tbogt::client_tick (tbogt.h); the host side is the adapter's host_tick() in the activities list.
//
//   [85][sender][kind][target id][...]
//   kind 0 enter   (host -> partner): the race is on and you are entered; text only
//   kind 1 vehicle (host -> partner): leg u8 (2 boat, 3 car), model u32, x y z f32, heading f32: build it, sit in it
//   kind 2 result  (host -> partner): place u8, total u8, finished u8, n u8, n x (id u8, name)
//   kind 3 end     (host -> partner): no result (the race was left to the script); let the vehicle go
//   kind 4 done    (host -> partner): you finished: place u8, total u8 (the race goes on for the others)

#include <cstdint>

#include "net/session.h"

namespace ivc::activities::triathlon {

void on_message(const net::GameMessage& m);
void client_tick(std::uint8_t my_id);

} // namespace ivc::activities::triathlon
