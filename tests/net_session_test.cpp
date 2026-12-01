#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include "net/session.h"
#include "sync/seat_protocol.h"
#include "sync/entity_protocol.h"

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace ivc;
using namespace std::chrono_literals;
template<class Predicate> bool until(Predicate predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  do {
    if (predicate()) return true;
    std::this_thread::sleep_for(5ms);
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}
int main() {
  net::Session host, alice, bob;
  std::uint16_t port = 29891;
  bool listening = false;
  for (; port < 29901; ++port) if (host.host(port, "DPatch2-host", "127.0.0.1")) { listening = true; break; }
  CHECK(listening);
  CHECK(alice.join("127.0.0.1", port, "DPatch2-alice"));
  CHECK(until([&] { return alice.status().mode == net::Mode::Joined; }));
  CHECK(bob.join("127.0.0.1", port, "DPatch2-bob"));
  CHECK(until([&] { return host.status().players.size() == 3 && bob.status().players.size() == 3; }));
  const auto a = alice.status().my_id, b = bob.status().my_id;
  CHECK(a != b && a != net::kHostId && b != net::kHostId);

  sync::SeatClaim claim{123, 10, 0, 0, 0, false};
  auto request = sync::encode_seat({sync::SeatOp::Request, a, claim});
  request[1] = 7; // untrusted sender byte must be replaced by authenticated Session id
  alice.send_game(request, true);
  bool host_request = false, relayed_request = false;
  CHECK(until([&] {
    for (const auto& m : host.drain_game()) {
      const auto s = sync::decode_seat(m.data);
      CHECK(s && s->op == sync::SeatOp::Request && m.from == a && m.data[1] == a);
      host_request = true;
    }
    for (const auto& m : bob.drain_game()) {
      const auto s = sync::decode_seat(m.data);
      CHECK(s && s->op == sync::SeatOp::Request && m.from == a);
      relayed_request = true;
    }
    return host_request && relayed_request;
  }));
  CHECK(alice.drain_game().empty()); // requests are not looped back to sender
  sync::SeatLedger ledger;
  CHECK(ledger.reserve(a, claim.vehicle, claim.seat, claim.request, net::steady_ms()));
  host.send_game(sync::encode_seat({sync::SeatOp::State, a, ledger.get(a)}), true);
  sync::SeatLedger alice_view, bob_view;
  CHECK(until([&] {
    for (const auto& m : alice.drain_game()) {
      const auto s = sync::decode_seat(m.data);
      CHECK(s && s->op == sync::SeatOp::State && m.from == net::kHostId);
      alice_view.apply(s->player, s->claim);
    }
    for (const auto& m : bob.drain_game()) {
      const auto s = sync::decode_seat(m.data);
      CHECK(s && s->op == sync::SeatOp::State && m.from == net::kHostId);
      bob_view.apply(s->player, s->claim);
    }
    return alice_view.get(a).vehicle == 123 && bob_view.get(a).vehicle == 123;
  }));
  CHECK(host.drain_game().empty()); // host operations must apply locally, not await an echo
  alice.send_game(sync::encode_seat({sync::SeatOp::Commit, a, claim}), true);
  CHECK(until([&] {
    for (const auto& m : host.drain_game()) {
      const auto s = sync::decode_seat(m.data);
      if (s && s->op == sync::SeatOp::Commit && m.from == a)
        CHECK(ledger.commit(a, s->claim.request, net::steady_ms()));
    }
    return ledger.get(a).confirmed;
  }));
  host.send_game(sync::encode_seat({sync::SeatOp::State, a, ledger.get(a)}), true);
  CHECK(until([&] {
    for (const auto& m : alice.drain_game()) if (const auto s = sync::decode_seat(m.data); s && m.from == 0)
      alice_view.apply(s->player, s->claim);
    for (const auto& m : bob.drain_game()) if (const auto s = sync::decode_seat(m.data); s && m.from == 0)
      bob_view.apply(s->player, s->claim);
    return alice_view.get(a).confirmed && bob_view.get(a).confirmed;
  }));

  sync::EntityCreate car;
  car.id = 123, car.type = sync::EntityType::Vehicle, car.model = 456, car.sim_owner = a;
  car.registration_token = 99, car.origin = a, car.retained = 1, car.epoch = 3;
  host.send_game(sync::encode_create(car), true);
  bool got_a = false, got_b = false;
  CHECK(until([&] {
    auto drain = [&](net::Session& peer, bool& got) {
      for (const auto& m : peer.drain_game()) if (const auto e = sync::decode_entity_msg(m.data)) {
        CHECK(m.from == 0 && e->type == sync::GameMsg::EntityCreate && e->create.id == 123);
        CHECK(e->create.registration_token == 99 && e->create.epoch == 3 && e->create.origin == a);
        got = true;
      }
    };
    drain(alice, got_a), drain(bob, got_b);
    return got_a && got_b;
  }));
  sync::EntityState pose;
  pose.id = 123, pose.seq = 1, pose.epoch = 3, pose.x = 45;
  alice.send_game(sync::encode_entity_state(pose), false);
  CHECK(until([&] {
    for (const auto& m : host.drain_game()) if (const auto e = sync::decode_entity_msg(m.data))
      if (e->type == sync::GameMsg::EntityState && e->state.id == 123) {
        CHECK(m.from == a && e->state.epoch == 3 && e->state.x == 45);
        return true;
      }
    return false;
  }));
  sync::PlayerState player;
  player.seq = 1, player.x = 123, player.vehicle_id = 123, player.in_vehicle = 1, player.seat = 0;
  alice.send_state(player);
  CHECK(until([&] {
    for (const auto& s : host.drain_states()) if (s.id == a) {
      CHECK(s.state.x == 123 && s.state.vehicle_id == 123 && s.state.seat == 0);
      return true;
    }
    return false;
  }));
  CHECK(host.status().dropped_in == 0 && alice.status().dropped_in == 0 && bob.status().dropped_in == 0);
  alice.leave();
  CHECK(until([&] { return host.status().players.size() == 2 && bob.status().players.size() == 2; }));
  CHECK(ledger.release(a));
  host.leave();
  CHECK(until([&] { return bob.status().mode == net::Mode::Idle; }));
  std::cout << "DPatch 2: real ENet 3-peer handshake, authenticated relay, reliable seat handshake, epoch wire and disconnect passed\n";
}
