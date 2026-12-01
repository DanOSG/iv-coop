#include <cstdlib>
#include <iostream>
#include <limits>
#include "sync/seat_protocol.h"
#include "sync/entity_protocol.h"
#include "game/model_swap_policy.h"
#include "sync/vehicle_follow_policy.h"
#include "sync/controlled_body_policy.h"

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace ivc::sync;

int main() {
  CHECK(std::fabs(frame_blend(0.15f,1.0f/60)-0.15f)<1e-6f);
  FollowRotation reference{};
  for (const int fps:{15,30,60,144,240}) {
    float gain=0,steer=0;
    const float dt=1.0f/static_cast<float>(fps);
    FollowRotation q{0,0,0,1};
    for (int i=0;i<fps;++i) {
      gain+=(1-gain)*frame_blend(0.1f,dt);
      steer+=(1-steer)*frame_blend(0.2f,dt);
      const auto next=follow_rotation(q,{0,0,0.8660254f,0.5f},dt);
      CHECK(next); q=*next;
    }
    CHECK(std::fabs(gain-(1-std::pow(0.9f,60)))<1e-5f);
    CHECK(std::fabs(steer-(1-std::pow(0.8f,60)))<1e-5f);
    if (fps==15) reference=q;
    else for (unsigned j=0;j<4;++j) CHECK(std::fabs(q[j]-reference[j])<1e-5f);
  }
  CHECK(!follow_rotation({0,0,0,0},{0,0,0,1},0.01f));
  CHECK(!follow_rotation({0,0,0,1},{0,0,std::numeric_limits<float>::quiet_NaN(),1},0.01f));
  const auto sign=follow_rotation({0,0,0,1},{0,0,0,-1},0.05f);
  CHECK(sign && std::fabs((*sign)[3]-1)<1e-6f);
  CHECK(!follow_step(0,false).advance);
  CHECK(follow_step(0,true).advance);
  CHECK(follow_step(2,false).force_dt<0.003f); // no artificial 4ms minimum at high FPS
  CHECK(follow_step(1000,false).reset_history && follow_step(1000,false).force_dt<=0.05f);
  CHECK(!follow_step(10,false).reset_history);
  SteeringLease lease;
  CHECK(!lease.release()); lease.mark(); CHECK(lease.release()); CHECK(!lease.release());
  CHECK(!controlled_body_dead(false,true,true)); // cinematic actor death isn't the avatar's death
  CHECK(controlled_body_dead(true,false,true));
  CHECK(controlled_body_dead(false,true,false));
  CHECK(!controlled_body_dead(false,false,false));
  using ivc::model_swap::swap_quiet_ready;
  CHECK(!swap_quiet_ready(1000,1000,0)); // teleport + deferred swap in the same frame
  CHECK(!swap_quiet_ready(1399,1000,0)); CHECK(swap_quiet_ready(1400,1000,0));
  CHECK(!swap_quiet_ready(2399,1000,2000)); CHECK(swap_quiet_ready(2400,1000,2000));
  CHECK(!swap_quiet_ready(50,0xFFFFFFFFu-100,0)); // unsigned tick rollover
  CHECK(swap_quiet_ready(400,0xFFFFFFFFu-100,0));
  SeatLedger host;
  CHECK(host.reserve(0, 100, -1, 1, 1000));
  CHECK(!host.reserve(1, 100, -1, 1, 1001));
  CHECK(host.reserve(1, 100, 0, 1, 1001));
  CHECK(host.commit(0, 1, 1100));
  CHECK(!confirmed_actor_handoff(host.get(1),100,0)); // reservation isn't ownership
  CHECK(host.commit(1, 1, 1100));
  CHECK(confirmed_actor_handoff(host.get(0),100,-1));
  CHECK(confirmed_actor_handoff(host.get(1),100,0));
  CHECK(!confirmed_actor_handoff(host.get(1),101,0)); // different network car
  CHECK(!confirmed_actor_handoff(host.get(1),100,-1)); // passenger cannot take the wheel
  CHECK(!confirmed_actor_handoff(host.get(1),0,0));
  CHECK(!confirmed_actor_handoff(host.get(1),100,8));
  CHECK(!confirmed_actor_handoff(host.get(1),100,-2));
  CHECK(!host.expire(0, 60000)); // a stopped/empty driver stream is not a destruction event
  CHECK(!host.expire(1, 60000));
  CHECK(host.release(0, 1));
  CHECK(!confirmed_actor_handoff(host.get(0),100,-1)); // released claim cannot be resurrected
  CHECK(host.get(1).confirmed && host.get(1).vehicle == 100); // passenger survives driver exit
  CHECK(!host.reserve(0, 100, -1, 1, 60001)); // delayed duplicate cannot reacquire
  CHECK(host.reserve(0, 100, -1, 2, 60001));
  CHECK(host.commit(0, 2, 60100));
  CHECK(!host.release(0, 1)); // old release must not eject the new occupant
  CHECK(!host.commit(0, 1, 60100));
  CHECK(host.get(0).vehicle == 100);
  CHECK(!host.reserve(0, 200, -1, 3, 60100)); // cannot sit in two cars at once

  CHECK(host.reserve(2, 100, 1, 1, 1000));
  CHECK(host.reserve(2, 100, 1, 1, 9000)); // duplicate does not renew the lease
  CHECK(host.expire(2, 11000));
  CHECK(!host.commit(2, 1, 11001));
  CHECK(host.reserve(3, 100, 1, 1, 11001));
  CHECK(!host.reserve(8, 100, 2, 1, 1));
  CHECK(!host.reserve(4, 0, 2, 1, 1));
  CHECK(!host.reserve(4, 100, -2, 1, 1));
  CHECK(!host.reserve(4, 100, 8, 1, 1));
  CHECK(!host.reserve(4, 100, 2, 0, 1));
  CHECK(!host.commit(8, 1, 1));
  CHECK(!host.release(8));

  SeatLedger transfer;
  CHECK(transfer.reserve(1, 200, 0, 1, 1));
  CHECK(transfer.commit(1, 1, 2));
  CHECK(transfer.reserve(0, 200, -1, 1, 2));
  CHECK(!transfer.reserve(1, 200, -1, 2, 3));
  CHECK(transfer.get(1).confirmed && transfer.get(1).seat == 0); // failed takeover preserves passenger
  CHECK(transfer.release(0, 1));
  CHECK(!transfer.reserve(1, 201, -1, 2, 3));
  CHECK(transfer.reserve(1, 200, -1, 2, 3));
  CHECK(!transfer.reserve(2, 200, -1, 1, 4)); // a human reservation cannot be displaced
  CHECK(transfer.commit(1, 2, 4));
  CHECK(transfer.get(1).confirmed && transfer.get(1).seat == -1);
  CHECK(!transfer.release(1, 1)); // late release of the former passenger must not eject driver

  SeatLedger client;
  auto newest = host.get(0);
  CHECK(client.apply(0, newest));
  CHECK(!client.apply(0, newest));
  auto old = newest;
  --old.revision;
  old.vehicle = 999;
  CHECK(!client.apply(0, old));
  CHECK(client.get(0).vehicle == 100);
  CHECK(!client.apply(255, newest));
  CHECK(serial_newer(1, 0xFFFFFFFFu));
  CHECK(!serial_newer(0xFFFFFFFEu, 1));

  SeatLedger rollover;
  CHECK(rollover.reserve(0, 123, 0, 1, 0xFFFFFFF0u));
  CHECK(rollover.expire(0, 10000)); // wrapping millisecond clock
  CHECK(rollover.release(3) == false);
  EntryLatch latch;
  CHECK(!latch.update(true));
  CHECK(!latch.update(false));
  CHECK(latch.update(true));
  for (int i = 0; i < 100; ++i) CHECK(!latch.update(true));
  CHECK(!latch.update(false));
  CHECK(latch.update(true));

  for (auto op : {SeatOp::Request, SeatOp::Commit, SeatOp::Release, SeatOp::State, SeatOp::Denied}) {
    const SeatMessage m{op, 1, host.get(1)};
    auto bytes = encode_seat(m);
    const auto decoded = decode_seat(bytes);
    CHECK(decoded && decoded->op == op && decoded->player == 1);
    CHECK(decoded->claim.vehicle == 100 && decoded->claim.seat == 0 && decoded->claim.confirmed);
    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK(!decode_seat(std::span(bytes).first(n)));
    bytes.push_back(0);
    CHECK(!decode_seat(bytes));
  }
  EntityCreate car;
  car.id = 42, car.type = EntityType::Vehicle, car.model = 123;
  car.epoch = 9, car.registration_token = 77, car.origin = 1, car.retained = 1;
  car.x = 2, car.y = 3, car.z = 4, car.vx = 5, car.engine_health = 842;
  car.colour = {1, 2, 3, 4};
  auto create = encode_create(car);
  auto c = decode_entity_msg(create);
  CHECK(c && c->create.epoch == 9 && c->create.registration_token == 77 && c->create.vx == 5);
  CHECK(c->create.colour[3] == 4 && c->create.engine_health == 842);
  for (std::size_t n = 0; n < create.size(); ++n) CHECK(!decode_entity_msg(std::span(create).first(n)));
  car.x = std::numeric_limits<float>::quiet_NaN();
  CHECK(!decode_entity_msg(encode_create(car)));
  EntityState state;
  state.id = 42, state.epoch = 10, state.colour = {4, 3, 2, 1}, state.engine_health = 700;
  auto s = decode_entity_msg(encode_entity_state(state));
  CHECK(s && s->state.epoch == 10 && s->state.colour[0] == 4 && s->state.engine_health == 700);
  state.vx = std::numeric_limits<float>::infinity();
  CHECK(!decode_entity_msg(encode_entity_state(state)));
  auto owner = decode_entity_msg(encode_owner(42, 1, 11));
  CHECK(owner && owner->owner == 1 && owner->epoch == 11);
  CHECK(!decode_entity_msg(encode_owner(42, 255, 11)));
  EntityCreate engine;
  engine.id = 42, engine.type = EntityType::Vehicle, engine.engine_state = 2, engine.engine_rpm = 0.77f;
  auto initial = decode_entity_msg(encode_create(engine));
  CHECK(initial && initial->create.engine_state == 2 && initial->create.engine_rpm == 0.77f);
  engine.engine_state = 3; CHECK(!decode_entity_msg(encode_create(engine)));
  engine.engine_state = 2, engine.engine_rpm = std::numeric_limits<float>::quiet_NaN();
  CHECK(!decode_entity_msg(encode_create(engine)));
  EntityState dead_passenger;
  dead_passenger.id = 17, dead_passenger.health = 0, dead_passenger.vehicle = 42, dead_passenger.seat = 0;
  dead_passenger.engine_state = 2, dead_passenger.engine_rpm = 0.6f;
  auto dead_seat = decode_entity_msg(encode_entity_state(dead_passenger));
  CHECK(dead_seat && dead_seat->state.vehicle == 42 && dead_seat->state.seat == 0 && dead_seat->state.health == 0);
  CHECK(dead_seat->state.engine_state == 2 && dead_seat->state.engine_rpm == 0.6f);
  dead_passenger.engine_rpm = 2.01f; CHECK(!decode_entity_msg(encode_entity_state(dead_passenger)));
  dead_passenger.engine_rpm = 0, dead_passenger.engine_state = 3;
  CHECK(!decode_entity_msg(encode_entity_state(dead_passenger)));
  static_assert(ivc::net::kProtocolVersion == 9);
  static_assert(sizeof(ivc::net::ModVersion) > sizeof("0.9.1 + DPatch 2"));
  std::cout << "DPatch 5: seats, lifecycle, corpse seat preservation and engine-state wire validation passed\n";
}
