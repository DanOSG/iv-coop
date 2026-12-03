#include "sync/realtime_policy.h"
#include "sync/vehicle_input_policy.h"
#include "sync/player_motion_policy.h"
#include "net/protocol.h"
#include <limits>
#include <cstddef>
#include "sync/retired_ids.h"
#include "sync/discovery_commit.h"
#include "net/game_inbox_policy.h"
#include <deque>
#include "sync/entity_protocol.h"
#include "sync/vehicle_follow_policy.h"
#include "sync/streaming_policy.h"
#include "sync/seat_policy.h"
#include "sync/traffic_playback_policy.h"
#include "sync/npc_health_contract.h"
#include "sync/police_sync.h"
#include "sync/vehicle_surface_contract.h"
#include "game/session_pause_policy.h"
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

int main() {
  using namespace ivc::sync;
  {
    TrafficPlayback playback;
    CHECK(playback.advance({0,0,0},10,1000));
    for (unsigned i=1;i<=20;++i) {
      const auto p=playback.advance({i*0.16f,0,0},10,1000+i*16);
      CHECK(p && std::fabs((*p)[0]-i*0.16f)<0.0001f);
    }
    const auto previous=playback.position;
    const auto corrected=playback.advance({13.2f,0,0},10,1336);
    CHECK(corrected && (*corrected)[0]-previous[0]<=0.241f && playback.rebases==0);
    CHECK(playback.advance({20,0,0},10,1336)==corrected); // no duplicate-time teleport
    CHECK(!playback.advance({std::numeric_limits<float>::quiet_NaN(),0,0},10,1352));
    CHECK(playback.advance({200,0,0},10,1352) && playback.rebases==1); // real source discontinuity
  }
  {
    SeatLedger seats;SeatReleaseGate gate;
    CHECK(seats.reserve(0,8388725,-1,5,1000));CHECK(seats.commit(0,5,1010));
    const auto driver=seats.get(0);gate.mark(driver);
    CHECK(gate.sent_for(driver));CHECK(seats.release(0,5));
    CHECK(seats.reserve(0,8388725,0,6,1300));CHECK(seats.commit(0,6,1310));
    const auto passenger=seats.get(0);
    CHECK(!gate.sent_for(passenger)); // old release must not suppress the final exit
    gate.mark(passenger);CHECK(seats.release(0,6));
    CHECK(!seats.get(0).vehicle && gate.sent_for(passenger));
    CHECK(!seats.release(0,5)); // late old release cannot resurrect/change a new claim
    gate.clear();CHECK(!gate.sent_for(passenger));
  }
  {
    struct ClassifierApi {
      bool car_live=true,road=true,ped_live=true,role=false;
      std::int32_t seated=0x2503;
      unsigned type=0,predicate_calls=0,driver_calls=0;
      bool vehicle_exists(std::int32_t h) {CHECK(h==0x203);return car_live;}
      bool road_model(std::uint32_t) {return road;}
      std::int32_t driver(std::int32_t h) {CHECK(h==0x203);++driver_calls;return seated;}
      bool ped_exists(std::int32_t h) {CHECK(h==0x2503);return ped_live;}
      unsigned ped_type(std::int32_t h) {CHECK(h==0x2503);return type;}
      bool in_police_vehicle(std::int32_t h) {CHECK(h==0x2503 && h!=0x203);++predicate_calls;return role;}
    } api;
    const auto classify=[&](std::uint32_t model=0){return police_vehicle::classify_road_vehicle(api,0x203,model);};
    CHECK(!classify() && api.predicate_calls==1); // ordinary driver; never pass car to ped native
    api.role=true;CHECK(classify() && api.predicate_calls==2);
    api.seated=0;CHECK(!classify() && api.predicate_calls==2); // empty non-police car, DP15 crash reproducer
    api.seated=0x2503;api.ped_live=false;CHECK(!classify() && api.predicate_calls==2);
    api.ped_live=true;api.type=6;CHECK(classify() && api.predicate_calls==2);
    api.type=0;const auto before=api.driver_calls;
    CHECK(classify(police_vehicle::model_hash("police")) && api.driver_calls==before);
    api.road=false;CHECK(!classify() && api.driver_calls==before);
    api.road=true;api.car_live=false;CHECK(!classify() && api.driver_calls==before);
  }
  {
    CHECK(std::fabs(*desired_vehicle_steer(0.3f,0.6f)-0.5f)<0.0001f);
    CHECK(std::fabs(*desired_vehicle_steer(-0.3f,0.6f)+0.5f)<0.0001f);
    CHECK(*desired_vehicle_steer(1.0f,0.6f)==1);
    CHECK(std::fabs(*desired_vehicle_steer(0.15f,0.6f,true)-0.5f)<0.0001f);
    CHECK(std::fabs(*desired_vehicle_steer(-0.15f,0.6f,true)+0.5f)<0.0001f);
    static_assert(sizeof(PlayerState)==100 && offsetof(PlayerState,health)==50); // recording ABI: former padding only
    CHECK(!desired_vehicle_steer(0.3f,0) && !desired_vehicle_steer(0.3f,std::numeric_limits<float>::quiet_NaN()));
    CHECK(input_lease_fresh(300,0) && !input_lease_fresh(301,0));
    CHECK(input_lease_fresh(10,0xFFFFFFF0u));
    CHECK(input_driver_allowed(7,7,8,9) && input_driver_allowed(0,0,8,9));
    CHECK(!input_driver_allowed(7,8,9,10));
    CHECK(!input_driver_allowed(7,7,7,9) && !input_driver_allowed(7,7,8,7));
    PlayerState a,b;a.time_ms=1000;b.time_ms=1100;a.seq=1;b.seq=2;
    a.vx=b.vx=6;b.x=0.3f;b.ax=10;b.flags=PlayerState::kDucking;b.shots=1;
    auto mid=PlayerState::lerp(a,b,0.5f);
    CHECK(std::fabs(mid.x-0.15f)<0.0001f && std::fabs(mid.vx-3)<0.0001f);
    CHECK(mid.time_ms==1050 && !mid.flags && !mid.shots && mid.ax==5 && mid.render_gait==3);
    CHECK(std::fabs(PlayerState::lerp(a,b,1).vx-3)<0.0001f);
    CHECK(PlayerState::lerp(a,b,1).flags==PlayerState::kDucking);
    b.in_vehicle=1;b.vehicle_id=44;
    CHECK(!PlayerState::lerp(a,b,0.5f).in_vehicle && PlayerState::lerp(a,b,0.5f).x==a.x);
    b.in_vehicle=0;b.vehicle_id=0;b.flags=PlayerState::kDead;
    CHECK(!(PlayerState::lerp(a,b,0.5f).flags&PlayerState::kDead));
    b.flags=0;b.model=99;CHECK(PlayerState::lerp(a,b,0.5f).model==a.model);
    b.model=0;
    auto predicted=PlayerState::extrapolate(a,b,0.1f,false);
    CHECK(std::fabs(predicted.x-0.6f)<0.0001f && std::fabs(predicted.vx-3)<0.0001f);
    auto held=PlayerState::extrapolate(a,b,0.25f,true);
    CHECK(std::fabs(held.x-1.05f)<0.0001f && !held.vx && !held.vy && !held.vz);
    SnapshotBuffer<PlayerState> players;players.delay_ms=0;players.max_extrapolate_ms=50;
    players.push(a,1000);players.push(b,1100);CHECK(players.buffered()==2);
    auto moving=players.sample(1120),stale=players.sample(1200);
    CHECK(moving && std::fabs(moving->x-0.36f)<0.0001f);
    CHECK(stale && std::fabs(stale->x-0.45f)<0.0001f && !stale->vx);
    a.flags=PlayerState::kDucking;
    auto wire=ivc::net::encode_state(3,a);ivc::net::Reader rd(std::span<const std::uint8_t>(wire).subspan(1));
    std::uint8_t who=0;PlayerState decoded;
    CHECK(ivc::net::decode_state(rd,who,decoded) && who==3 && decoded.flags==PlayerState::kDucking);
    a.x=std::numeric_limits<float>::quiet_NaN();wire=ivc::net::encode_state(3,a);
    ivc::net::Reader bad(std::span<const std::uint8_t>(wire).subspan(1));
    CHECK(!ivc::net::decode_state(bad,who,decoded));
    CHECK(follower_at_rest(0,0,0,0,1) && follower_at_rest(0,0,0,0,-1));
    CHECK(!follower_at_rest(0.03f,0,0,0,1) && !follower_at_rest(0,0.06f,0,0,1));
    CHECK(!follower_at_rest(0,0,0.1f,0,1) && !follower_at_rest(0,0,0,0.1f,1));
    CHECK(!follower_at_rest(0,0,0,0,0.99f));
    CHECK(!follower_at_rest(0,0,std::numeric_limits<float>::quiet_NaN(),0,1));
    CHECK(replica_standing(0,0,false) && replica_standing(0.09f,0,false));
    CHECK(!replica_standing(0.1f,0,false) && !replica_standing(0.3f,0,false));
    CHECK(replica_standing(0.3f,0,true) && !replica_standing(0.5f,0,true));
    CHECK(player_lookahead_m(8,false)<=1.8f && player_lookahead_m(8,true)<=4);
    CHECK(std::fabs(player_motor_start(0.75f,1.5f)-0.5f)<0.0001f);
    CHECK(player_motor_step(1,3,0,4,0.1f)<1);
    CHECK(player_motor_step(1,6,0,6,0.1f)==1);
    CHECK(player_motor_step(1,6,2,0,0.1f)==1); // wall: no wind-up
    CHECK(player_motor_step(1.4f,6,2,0,0.1f)<1.4f);
    CHECK(player_motor_step(1,6,0,3,0.8f)==1); // hitch: no guessed correction time
  }
  PedDiscoveryCommit<2> discovery;
  unsigned published=0,discarded=0,unexpected=0;
  CHECK(discovery.observe(0x1201,7,10));
  CHECK(!discovery.observe(0x1201,7,10)); // repeated scan cannot reset first observation
  CHECK(discovery.observe(0x1301,8,10));
  CHECK(!discovery.observe(0x1401,9,10)); // bounded; no live candidate evicted
  discovery.flush(10,[&](const auto&){++unexpected;return true;});
  CHECK(discovery.size()==2 && published==0);
  discovery.flush(11,[&](const auto& p){
    if(p.handle==0x1201){++discarded;return true;} // native generation disappeared between frames
    ++published;return true; // survivor publishes NEXT frame, no time/stability threshold
  });
  CHECK(published==1 && discarded==1 && discovery.size()==0);
  discovery.flush(12,[&](const auto&){++published;return true;});
  CHECK(published==1); // no duplicate commit / network ID allocation
  CHECK(discovery.observe(0x1202,7,12)); // recycled same slot/model is a NEW generation
  discovery.flush(13,[&](const auto& p){CHECK(p.handle==0x1202);return false;});
  CHECK(discovery.size()==1); // active stream at cap: retain LIVE candidate, do not delete it
  discovery.flush(14,[&](const auto&){++published;return true;});
  CHECK(discovery.size()==0 && published==2);
  CHECK(discovery.observe(0x1501,9,15)); discovery.clear();
  discovery.flush(16,[&](const auto&){++unexpected;return true;}); // no old-session births
  CHECK(unexpected==0);
  {
    using namespace police_vehicle;
    CHECK(model_hash("police")==0x79FBB0C5u);
    CHECK(stock_model(model_hash("police2")) && stock_model(model_hash("fbi")));
    CHECK(!stock_model(model_hash("taxi")) && !stock_model(model_hash("ambulance")));
    CHECK(priority(true,false,20,0,0,320,false));
    CHECK(!priority(true,false,20,0,0,370,false));
    CHECK(priority(true,false,20,0,0,370,true));
    CHECK(!priority(true,true,20,0,0,401,true));
    CHECK(priority(true,true,0,0,0,300,false));
    CHECK(!priority(true,false,0,0,0,300,true));
    CHECK(!priority(false,true,20,0,0,100,false));
    CHECK(streaming::rate(320,true,30)==20 && streaming::delay(320,true,67)==100);
    CHECK(streaming::rate(320,true,5)==5); // respect configured ceiling
    EntityState a,b;a.id=b.id=43;a.time_ms=1000;b.time_ms=1100;a.seq=1;b.seq=2;
    a.vx=10;b.vy=10;b.x=0.7f;b.y=0.3f;
    const auto mid=EntityState::lerp_police_vehicle(a,b,0.5f);
    CHECK(std::fabs(mid.x-0.475f)<0.0001f && std::fabs(mid.y-0.025f)<0.0001f);
    const auto left=EntityState::lerp_police_vehicle(a,b,0.499f),right=EntityState::lerp_police_vehicle(a,b,0.501f);
    CHECK(std::fabs((right.x-left.x)/0.0002f-mid.vx)<0.01f);
    CHECK(std::fabs((right.y-left.y)/0.0002f-mid.vy)<0.01f);
    const auto start=EntityState::lerp_police_vehicle(a,b,0),end=EntityState::lerp_police_vehicle(a,b,1);
    CHECK(start.x==a.x && start.vx==a.vx && end.x==b.x && end.vy==b.vy);
    SnapshotBuffer<EntityState> curved,plain;curved.interpolate=&EntityState::lerp_police_vehicle;
    for(auto* buffer:{&curved,&plain}) {buffer->push(a,5000);buffer->push(b,5100);}
    const auto cs=curved.sample(5150),ps=plain.sample(5150);
    CHECK(cs && ps && std::fabs(cs->x-mid.x)<0.0001f && std::fabs(ps->x-0.35f)<0.0001f);
    CHECK(!curve({0,0,0},{1,0,0},{10,0,0},{10,0,0},0.5f,0.5f)); // long gap: old linear fallback
    const auto bounded=curve({0,0,0},{1,0,0},{1000,0,0},{-1000,0,0},0.1f,0.5f);
    CHECK(bounded && bounded->position[0]>=-0.5f && bounded->position[0]<=1.5f);
    CHECK(!curve({0,0,0},{100,0,0},{0,0,0},{0,0,0},0.1f,0.5f)); // teleport: no invented velocity
  }
  RetiredIds retired;
  retired.insert(1); retired.insert(3); CHECK(!retired.contains(2));
  retired.insert(2); CHECK(retired.range_count()==1 && retired.contains(3));
  for (std::uint32_t id=4;id<10000;++id) retired.insert(id);
  CHECK(retired.range_count()==1 && retired.contains(9999) && !retired.contains(10000));
  retired.insert(0xFFFFFFFFu); retired.insert(0); CHECK(retired.contains(0xFFFFFFFFu) && retired.range_count()==2);
  retired.clear(); CHECK(!retired.contains(1));
  struct Queued { std::vector<std::uint8_t> data; bool reliable; };
  std::deque<Queued> inbox{{{17},true},{{19},true},{{19},false},{{84},true}};
  const std::array<std::uint8_t,1> deletion{17},snapshot{19}; std::uint32_t drops=0;
  using ivc::net::InboxDecision;
  CHECK(ivc::net::admit_game_message(inbox,deletion,true,drops,4,6)==InboxDecision::Accept);
  CHECK(inbox.size()==3 && drops==1 && inbox[0].data[0]==17 && inbox[1].reliable);
  inbox.push_back({{17},true});
  CHECK(ivc::net::admit_game_message(inbox,snapshot,false,drops,4,6)==InboxDecision::DiscardSnapshot);
  inbox.push_back({{17},true}); inbox.push_back({{17},true});
  CHECK(ivc::net::admit_game_message(inbox,deletion,true,drops,4,6)==InboxDecision::Disconnect);
  CHECK(inbox.size()==6); // no existing reliable event lost
  for (const unsigned fps : {15u, 30u, 50u, 60u, 144u, 240u}) {
    SendCadence c;
    unsigned sends = 0;
    for (unsigned frame = 0; frame < fps * 5; ++frame) {
      const auto now = static_cast<std::uint32_t>((frame * 1000ull) / fps);
      if (c.due(now, 30)) ++sends;
      CHECK(!c.due(now, 30)); // duplicate timestamp never sends twice
    }
    const auto expected = std::min(fps, 30u) * 5;
    CHECK(sends >= expected - 1 && sends <= expected + 1);
  }
  SendCadence c;
  CHECK(c.due(0xFFFFFFF0u,30));
  CHECK(c.due(0x11u,30)); // uint32 wall-clock rollover
  CHECK(c.due(5000,30)); // hitch: one fresh packet, no burst
  CHECK(!c.due(5000,30));
  CHECK(!c.due(5001,30));
  c.reset();
  CHECK(c.due(5001,30)); // new session, old timeline is irrelevant
  CHECK(c.due(5002,10)); // rate transition starts fresh

  EntityState a, b;
  a.vx=0; a.vy=2; a.vz=-1;
  b.vx=30; b.vy=8; b.vz=3;
  const auto middle = EntityState::lerp(a,b,0.5f);
  CHECK(middle.vx==15 && middle.vy==5 && middle.vz==1);
  CHECK(EntityState::lerp(a,b,0).vx==a.vx);
  CHECK(EntityState::lerp(a,b,1).vx==b.vx);

  EntityInterpolator stream;
  stream.delay_ms=0; stream.offset_window_ms=1000; stream.max_extrapolate_ms=2000;
  a={}; a.seq=1; a.time_ms=0; a.vx=10;
  stream.push(a,0);
  b=a; b.seq=2; b.time_ms=500; b.x=5;
  stream.push(b,1000);
  const auto before_offset_shift=stream.sample(1000);
  b.seq=3; b.time_ms=516; b.x=5.16f;
  stream.push(b,1016); // fast old offset expires: target jumps from0 to500ms
  const auto after_offset_shift=stream.sample(1016);
  CHECK(before_offset_shift && after_offset_shift);
  CHECK(after_offset_shift->x + 0.0001f >= before_offset_shift->x);
  CHECK(stream.receive_hz()>0);
  stream.clear(); CHECK(stream.buffered()==0 && stream.last_arrival_ms()==0 && stream.receive_hz()==0);
  CHECK(!stream.sample(2000));

  CHECK(blocked_retry_allowed(0.5f));
  CHECK(!blocked_retry_allowed(0.9f));
  CHECK(blocked_retry_allowed(1.3f));
  CHECK(!blocked_retry_allowed(1.5f));
  unsigned probes=0;
  for (unsigned ms=800; ms<5000; ms+=10) if (blocked_retry_allowed(ms/1000.0f)) ++probes;
  CHECK(probes>0 && probes<150); // bounded retries, neither permanent zero force nor continuous pushing

  static_assert(streaming::police_slots==8 && streaming::max_peds==32);
  CHECK(streaming::traffic_candidate(true,true) && !streaming::traffic_candidate(true,false) && !streaming::traffic_candidate(false,true));
  CHECK(streaming::interested(320,true,false));
  CHECK(!streaming::interested(321,true,false));
  CHECK(streaming::interested(321,true,true));
  CHECK(streaming::interested(400,true,true));
  CHECK(!streaming::interested(401,true,true));
  CHECK(streaming::interested(50,false,false) && !streaming::interested(51,false,false));
  CHECK(streaming::interested(75,false,true) && !streaming::interested(76,false,true));
  CHECK(streaming::rate(30,false,20)==10);
  CHECK(streaming::rate(70,false,20)==5);
  CHECK(streaming::rate(110,false,20)==2);
  CHECK(streaming::rate(110,true,20)==20); // ambient police priority, NOT player/story exemption
  CHECK(streaming::rate(30,true,3)==3);
  CHECK(streaming::delay(110,false,100)==500);
  CHECK(streaming::delay(110,true,100)==100);
  CHECK(!streaming::select_car(false,true,20));
  CHECK(!streaming::select_car(true,false,0));
  CHECK(streaming::select_car(true,true,0) && streaming::select_car(true,false,10));
  CHECK(!streaming::select_ped(false,false) && streaming::select_ped(true,false) && streaming::select_ped(false,true));
  CHECK(streaming::pose_rate(true,false,10,20)==20);
  CHECK(streaming::pose_rate(false,true,20,20)==10);
  CHECK(streaming::pose_rate(false,true,20,20,true)==20); // police peds never fall to ordinary task cadence
  CHECK(streaming::pose_rate(false,false,20,20)==5);
  CHECK(streaming::pose_rate(true,false,10,5)==5);
  CHECK(streaming::slew_delay(250,67,16)==246);
  CHECK(streaming::slew_delay(67,250,0)==67);
  CHECK(!streaming::visual_mode(240,false,false));
  CHECK(streaming::visual_mode(260,false,false));
  CHECK(streaming::visual_mode(240,true,false));
  CHECK(!streaming::visual_mode(190,true,false));
  CHECK(!streaming::visual_mode(500,true,true)); // native hero/stand-in occupant
  CHECK(streaming::spawn_slots(16,true)==0);
  CHECK(streaming::spawn_slots(17,true)==1);
  CHECK(streaming::spawn_slots(16,false)==16);
  for (const unsigned hz:{5u,15u,30u}) {
    SendCadence lod_clock; unsigned sent=0;
    for (unsigned frame=0;frame<300;++frame) if (lod_clock.due(frame*1000u/60u,hz)) ++sent;
    CHECK(sent>=hz*5-1 && sent<=hz*5+1);
  }

  ivc::session_pause::FrontendTimerLease menu;
  CHECK(!menu.open(false,false)); CHECK(!menu.close(false)); // ordinary single-player
  CHECK(menu.open(false,true)); CHECK(menu.bypassed()); // active session skips backup/pause
  CHECK(menu.open(false,false)); // re-entry/disconnect must not lose the lease
  CHECK(menu.close(false)); CHECK(!menu.bypassed()); // don't restore an unsaved timer
  CHECK(!menu.open(false,false)); CHECK(!menu.close(false)); // next solo menu pauses normally
  CHECK(menu.open(true,false)); CHECK(!menu.bypassed()); CHECK(menu.close(true)); // native MP unchanged
  VehicleControls ci; ci.flags=VehicleControls::kValid; ci.gas=0.8f; ci.brake=0.0f; ci.steer=0.4f; ci.gear=3;
  CHECK(ci.valid());
  auto cj=ci; cj.steer=-0.4f; cj.brake=0.5f;
  CHECK(VehicleControls::lerp(ci,cj,0.5f).steer==0);
  ci.flags|=VehicleControls::kHandbrake;
  EntityState controls_state; controls_state.id=0x800001; controls_state.controls=ci; controls_state.engine_rpm=0.75f;
  const auto controls_msg=decode_entity_msg(encode_entity_state(controls_state));
  CHECK(controls_msg && controls_msg->state.controls.gear==3 && controls_msg->state.controls.steer==0.4f &&
      (controls_msg->state.controls.flags&VehicleControls::kHandbrake));
  ci.brake=2; controls_state.controls=ci; CHECK(!decode_entity_msg(encode_entity_state(controls_state)));
  ci.brake=0; ci.flags=VehicleControls::kHandbrake; CHECK(!ci.valid());
  EntityCreate control_create; control_create.id=0x800001; control_create.type=EntityType::Vehicle; control_create.controls=cj;
  CHECK(decode_entity_msg(encode_create(control_create)));
  control_create.type=EntityType::Ped; CHECK(!decode_entity_msg(encode_create(control_create)));
  VehicleSurfaceMessage sm; sm.id=123; sm.epoch=3; sm.owner=1; sm.serial=7; sm.surface.windows=1;
  CHECK(decode_surface(encode_surface(sm)));
  CHECK(surface_authorized(sm,1,1,3,true)); CHECK(surface_authorized(sm,0,1,3,true));
  CHECK(!surface_authorized(sm,2,1,3,true)); CHECK(!surface_authorized(sm,1,1,4,true));
  sm.kind=VehicleSurfaceMessage::kDamage;
  CHECK(surface_authorized(sm,2,1,3,true)); CHECK(!surface_authorized(sm,1,1,3,true));
  auto broken=sm.surface.broken_since(sm.surface); CHECK(!broken.damage());
  sm.surface.windows=0x80; CHECK(!decode_surface(encode_surface(sm)));
  CHECK(handoff_damage_window(3,3,4,1000)); // delayed contact, different driver
  CHECK(!handoff_damage_window(3,3,4,3001) && !handoff_damage_window(2,3,4,1000) && !handoff_damage_window(5,3,4,0));
  Damage vd{DamageTarget::Entity,123,0,7}; vd.epoch=3;vd.serial=1;vd.engine_amount=400;
  auto vdm=decode_entity_msg(encode_damage(vd));
  CHECK(vdm && vdm->damage.amount==0 && vdm->damage.engine_amount==400 && vdm->damage.epoch==3);
  vd.serial=0; CHECK(!decode_entity_msg(encode_damage(vd))); vd.serial=2;
  vd.engine_amount=-1; CHECK(!decode_entity_msg(encode_damage(vd))); vd.engine_amount=0;
  vd.flags=Damage::kVehicleFatal; CHECK(decode_entity_msg(encode_damage(vd)));
  vd.flags=2; CHECK(!decode_entity_msg(encode_damage(vd)));
  CHECK(decode_entity_msg(encode_damage(Damage{DamageTarget::Player,1,10,7})));
  NpcHealthContract hp;
  hp.reset(200,0); hp.hit(1,25,false);
  hp.snapshot(200,0); CHECK(hp.shown_health()==175);
  hp.snapshot(175,1); CHECK(hp.shown_health()==175); // no double deduction before ack
  hp.acknowledge(175,1,1); CHECK(!hp.pending() && hp.shown_health()==175);
  hp.hit(2,25,false); hp.hit(3,25,false); CHECK(hp.shown_health()==125);
  hp.acknowledge(150,2,2); CHECK(hp.pending_count()==1 && hp.shown_health()==125);
  hp.acknowledge(125,3,3); CHECK(!hp.pending() && hp.shown_health()==125);
  hp.reset(200,4); hp.hit(4,200,true);
  hp.snapshot(200,4); CHECK(hp.shown_health()==0); // stale live state cannot resurrect
  hp.acknowledge(0,5,4); CHECK(!hp.pending() && hp.shown_health()==0);
  hp.reset(200,9); hp.hit(5,40,false); hp.snapshot(0,11);
  hp.acknowledge(160,10,5); CHECK(!hp.pending() && hp.shown_health()==0); // older ack after newer death
  hp.reset(200,0); hp.hit(0xFFFFFFFFu,20,false); hp.acknowledge(180,1,0xFFFFFFFFu);
  hp.hit(1,30,false); hp.acknowledge(150,2,1); CHECK(!hp.pending() && hp.shown_health()==150);
  NpcHealth nh; nh.entity=0x800001; nh.epoch=1; nh.revision=9; nh.health=0; nh.acknowledged[1]=5;
  auto health_wire=encode_npc_health(nh);
  const auto health_read=decode_npc_health(health_wire);
  CHECK(health_read && health_read->acknowledged[1]==5 && !health_read->health);
  health_wire[1]=1; CHECK(!decode_npc_health(health_wire));
  NpcHit observed; observed.entity=0x800001; observed.epoch=1; observed.serial=1; observed.amount=200;
  observed.flags=NpcHit::kFatal|NpcHit::kObservedDeath; CHECK(decode_npc_hit(encode_npc_hit(observed)));
  observed.flags=NpcHit::kObservedDeath; CHECK(!decode_npc_hit(encode_npc_hit(observed)));
  const auto radar=police::decode(police::encode({3,1,1,123,0,0})); CHECK(radar && radar->report==3);
  CHECK(!police::decode(police::encode({3,1,2,124,0,0})));
  CHECK(!police::decode(police::encode({4,1,1,125,0,0})));
  std::puts("DPatch18 delayed vehicle hit epoch, streaming distance and inherited multiplayer contracts passed");
}
