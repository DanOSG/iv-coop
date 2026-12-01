#include <cstdlib>
#include <iostream>
#include <limits>
#include "sync/entity_protocol.h"
#include "sync/npc_hit_protocol.h"
#include "sync/police_sync.h"
#include "sync/wanted_policy.h"
#include "sync/shot_policy.h"
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace ivc::sync;
int main() {
  std::uint16_t last=0; bool have=false;
  CHECK(observe_shots(10,last,have)==0); CHECK(observe_shots(9,last,have)==0); CHECK(last==10);
  CHECK(observe_shots(10,last,have)==0); CHECK(observe_shots(11,last,have)==1); // no replay after stale frame
  last=65535; CHECK(observe_shots(0,last,have)==1);
  CHECK(observe_shots(300,last,have)==0); CHECK(observe_shots(301,last,have)==1);
  VisualShotBudget gun;
  CHECK(!gun.take(0)); // autonomous replica AI cannot invent a bullet
  gun.queue(2,100); CHECK(gun.take(100)); CHECK(gun.take(110)); CHECK(!gun.take(120));
  gun.queue(100,200); CHECK(gun.remaining==5);
  for (int i=0;i<5;++i) CHECK(gun.take(210));
  CHECK(!gun.take(210)); // at most one original fire attempt per source token
  gun.queue(3,1000); gun.queue(0,2400); CHECK(!gun.take(2500)); // aim updates don't renew stale shots
  gun.queue(4,3000); gun.queue(1,5000); CHECK(gun.remaining==1); // expired backlog cannot resurrect
  gun.discard(); CHECK(!gun.take(5000));
  gun.queue(1,0xFFFFFFFFu-500); CHECK(gun.take(50)); // tick rollover
  gun.queue(1,0xFFFFFFFFu-500); CHECK(!gun.take(1500));
  NpcHit hit;
  hit.entity = 8388610, hit.serial = 17, hit.epoch = 1, hit.observed_revision = 8;
  hit.amount = 140, hit.flags = NpcHit::kVehicle, hit.weapon = 254, hit.vx = 19, hit.vz = 2;
  auto bytes = encode_npc_hit(hit);
  auto decoded = decode_npc_hit(bytes);
  CHECK(decoded && decoded->entity == hit.entity && decoded->serial == 17 && decoded->amount == 140);
  CHECK(decoded->observed_revision == 8 && decoded->vx == 19 && decoded->flags == NpcHit::kVehicle);
  for (std::size_t n = 0; n < bytes.size(); ++n) CHECK(!decode_npc_hit(std::span(bytes).first(n)));
  bytes.push_back(0); CHECK(!decode_npc_hit(bytes));
  hit.serial = 0; CHECK(!decode_npc_hit(encode_npc_hit(hit))); hit.serial = 17;
  hit.flags = 128; CHECK(!decode_npc_hit(encode_npc_hit(hit))); hit.flags = NpcHit::kVehicle;
  hit.vx = std::numeric_limits<float>::quiet_NaN(); CHECK(!decode_npc_hit(encode_npc_hit(hit)));
  hit.vx = 81; CHECK(!decode_npc_hit(encode_npc_hit(hit))); hit.vx = 80;
  CHECK(decode_npc_hit(encode_npc_hit(hit)));

  NpcHitSerials serials;
  CHECK(serials.accept(1, 17));
  CHECK(!serials.accept(1, 17)); // a retransmitted reliable hit cannot damage twice
  CHECK(!serials.accept(1, 16));
  CHECK(serials.accept(2, 17)); // simultaneous independent players count separately
  CHECK(!serials.accept(8, 1)); CHECK(!serials.accept(1, 0));
  serials.forget(1); CHECK(serials.accept(1, 1)); // reconnect / reused player id
  serials.clear(); CHECK(serials.accept(1, 0xFFFFFFFFu)); CHECK(serials.accept(1, 1));
  CHECK(npc_health_after_hit(200, 140, false) == 60);
  CHECK(npc_health_after_hit(60, 140, false) == 0);
  CHECK(npc_health_after_hit(200, 1, true) == 0);
  CHECK(npc_health_after_hit(0, 1, false) == 0);

  EntityCreate cop;
  cop.id = 8388610, cop.type = EntityType::Ped, cop.model = 123, cop.health_revision = 9;
  cop.police = 1, cop.script_owned = 1;
  auto entity = decode_entity_msg(encode_create(cop));
  CHECK(entity && entity->create.police && entity->create.script_owned && entity->create.health_revision == 9);
  cop.police = 2; CHECK(!decode_entity_msg(encode_create(cop))); cop.police = 1;
  cop.script_owned = 2; CHECK(!decode_entity_msg(encode_create(cop)));
  EntityState corpse;
  corpse.id = 8388610, corpse.health = 0, corpse.health_revision = 10;
  auto state = decode_entity_msg(encode_entity_state(corpse));
  CHECK(state && state->state.health == 0 && state->state.health_revision == 10);

  WantedLedger personal;
  CHECK(personal.can_report(1, 0, 0));
  CHECK(personal.raise(1, 3));
  CHECK(personal.get(0).level == 0 && personal.get(2).level == 0); // innocent host/passenger
  CHECK(personal.get(1).level == 3 && personal.get(1).revision == 1);
  CHECK(!personal.can_report(1, 0, 0)); // old zero cannot erase a new crime
  CHECK(!personal.raise(1, 2));
  CHECK(personal.can_report(1, 0, 1));
  CHECK(personal.set(1, 0)); // actual owner evaded police
  CHECK(personal.get(1).revision == 2);
  CHECK(!personal.can_report(1, 6, 1));
  personal.forget(1);
  CHECK(!personal.can_report(1, 0, 2)); // reused player id rejects old report
  CHECK(!personal.set(8, 1) && !personal.raise(1, 7));
  WantedLedger repeat;
  CHECK(repeat.crime(1, 3));
  CHECK(repeat.crime(1, 2));
  CHECK(repeat.get(1).level == 3 && repeat.get(1).revision == 2);
  CHECK(!repeat.can_report(1, 0, 1)); // same-level new crime also invalidates stale escape
  WantedLedger mirror;
  CHECK(mirror.apply(1, 3, 1)); CHECK(!mirror.apply(1, 0, 0));
  CHECK(!mirror.apply(1, 0, 1)); // same revision cannot change level
  CHECK(mirror.apply(1, 0, 2));
  CHECK(mirror.get(0).level == 0);

  for (std::uint8_t report : {std::uint8_t{0}, std::uint8_t{1}, std::uint8_t{2}}) {
    auto message = police::encode({report, 1, 3, 5, 2, 17});
    const auto wanted = police::decode(message);
    CHECK(wanted && wanted->report == report && wanted->level == 3 && wanted->serial == 5);
    CHECK(wanted->player == 2 && wanted->revision == 17);
    for (std::size_t n = 0; n < message.size(); ++n) CHECK(!police::decode(std::span(message).first(n)));
    message.push_back(0); CHECK(!police::decode(message));
  }
  CHECK(!police::decode(police::encode({0, 1, 7, 5})));
  CHECK(!police::decode(police::encode({3, 1, 3, 5})));
  CHECK(!police::decode(police::encode({0, 1, 3, 5, 8, 1})));
  CHECK(!police::decode(police::encode({0, 1, 3, 0})));
  std::cout << "DPatch 5: NPC events, personal wanted, monotonic shot counter/budget and strict codecs passed\n";
}
