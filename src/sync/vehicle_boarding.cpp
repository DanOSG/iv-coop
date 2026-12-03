#include "sync/vehicle_boarding.h"

#include <algorithm>
#include <cmath>
#include "core/input.h"
#include "core/log.h"
#include "game/phone.h"
#include "sync/police_sync.h"
#include "sync/cutscene_double.h"
#include "game/model_swap.h"
#include "game/vehicle_engine.h"

namespace ivc::sync {
namespace n = natives;
namespace {
constexpr std::uint32_t kIsControlPressed = 0x0E635761, kDisableEntry = 0x05D51783;
constexpr std::uint32_t kCantDrag = 0x2E5C36C0, kDisableAutoExit = 0x50E33E8F;
constexpr std::uint32_t kEnterPassenger = 0x0A2C70AF, kEnterDriver = 0x5BF03315;
// IV-SDK ePadControls: INPUT_ENTER=3, INPUT_VEH_EXIT=43 (not GTA V control ids).
constexpr int kEnter = 3, kExit = 43;
bool unlocked(n::Vehicle car) {
  std::uint32_t status = 2;
  n::invoke(0x774426C2 /* GET_CAR_DOOR_LOCK_STATUS */, car, &status);
  return status <= 1;
}
float distance(n::Ped ped, n::Vehicle car) {
  const auto a = n::GetCharCoordinates(ped), b = n::GetCarCoordinates(car);
  return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}
std::optional<std::int8_t> actual_seat(n::Ped ped, n::Vehicle car) {
  if (!car || !n::DoesVehicleExist(car) || !n::IsCharInCar(ped, car)) return std::nullopt;
  if (n::GetDriverOfCar(car) == ped) return static_cast<std::int8_t>(-1);
  const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
  for (std::uint32_t i = 0; i < count; ++i)
    if (n::GetCharInCarPassengerSeat(car, i) == ped) return static_cast<std::int8_t>(i);
  return std::nullopt;
}
}

std::optional<SeatClaim> VehicleBoarding::confirmed(std::uint8_t player) const {
  if (player >= SeatLedger::kPlayers) return std::nullopt;
  const auto& c = ledger_.get(player);
  return c.vehicle && c.confirmed ? std::optional{c} : std::nullopt;
}
bool VehicleBoarding::handoff_local_actor(std::uint8_t my_id,n::Ped from,n::Ped to,EntitySync& entities) {
  const auto human=n::GetPlayerChar(n::GetPlayerId()), standin=cutscene_double::ped();
  if (model_swap::busy() || !human || !standin || from==to ||
      !((from==human && to==standin) || (from==standin && to==human)) ||
      !entities.player_ped || entities.player_ped(my_id)!=standin) return false;
  if (!n::DoesCharExist(from) || !n::DoesCharExist(to) || n::IsCharDead(from) || n::IsCharDead(to) || n::IsCharInAnyCar(to))
    return false;
  const auto c=confirmed(my_id);
  if (!c) return false;
  const auto car=n::StoreCarCharIsInNoSave(from);
  const auto actual_id=entities.id_for_handle(car,EntityType::Vehicle);
  const auto seat=actual_seat(from,car);
  if (!actual_id || !seat || entities.vehicle_handle(c->vehicle)!=car ||
      !confirmed_actor_handoff(*c,*actual_id,*seat) || entities.seat_occupant(c->vehicle,*seat)!=from)
    return false;
  const auto ignition=*seat<0 ? vehicle_engine::read(car).state : std::uint8_t{0};
  n::invoke(0x3DA4533F /* REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION */,from,car);
  if (n::IsCharInAnyCar(from) || entities.seat_occupant(c->vehicle,*seat)) {
    log::warn("Seat actor handoff: source {} did not release vehicle {} seat {}",from,c->vehicle,*seat);
    return false;
  }
  // No prepare/carjack: only the now-EMPTY seat can be taken. Humans and story
  // NPCs in every other seat are untouched, and the same confirmed claim remains.
  if (*seat<0) n::WarpCharIntoCar(to,car);
  else n::WarpCharIntoCarAsPassenger(to,car,static_cast<std::uint32_t>(*seat));
  const bool ok=n::IsCharInCar(to,car) && entities.seat_occupant(c->vehicle,*seat)==to;
  if (ok && ignition) {
    const auto after=vehicle_engine::read(car).state;
    if (after && after!=ignition) n::SetCarEngineOn(car,ignition==2,true);
    // Explicit owner representation change, NOT follower control. No RPM,
    // velocity, steering or other human driver's ignition is injected.
  }
  log::info("Seat actor handoff: player {} {} -> {} vehicle {} seat {} success={}",my_id,from,to,c->vehicle,*seat,ok);
  return ok;
}
std::optional<std::uint8_t> VehicleBoarding::driver(std::uint32_t vehicle) const {
  for (std::uint8_t p = 0; p < SeatLedger::kPlayers; ++p) {
    const auto& c = ledger_.get(p);
    if (c.vehicle == vehicle && c.seat == -1 && c.confirmed) return p;
  }
  return std::nullopt;
}
bool VehicleBoarding::in_use(std::uint32_t vehicle) const {
  for (std::uint8_t p = 0; p < SeatLedger::kPlayers; ++p)
    if (ledger_.get(p).vehicle == vehicle) return true;
  return false;
}
void VehicleBoarding::broadcast(std::uint8_t player, net::Session& net) {
  net.send_game(encode_seat({SeatOp::State, player, ledger_.get(player)}), true);
}
void VehicleBoarding::on_joined(net::Session& net) {
  for (std::uint8_t p = 0; p < SeatLedger::kPlayers; ++p)
    if (ledger_.get(p).revision) broadcast(p, net);
}
void VehicleBoarding::on_left(std::uint8_t player, bool hosting, net::Session& net) {
  if (hosting && ledger_.release(player)) broadcast(player, net);
}
void VehicleBoarding::submit(SeatOp op, const SeatClaim& claim, bool hosting, std::uint8_t my_id,
                            EntitySync& entities, net::Session& net) {
  auto bytes = encode_seat({op, my_id, claim});
  if (hosting) {
    net::GameMessage local;
    local.from = my_id, local.data = std::move(bytes), local.arrival_ms = net::steady_ms();
    on_message(local, true, my_id, entities, net);
  } else {
    net.send_game(std::move(bytes), true);
  }
}

void VehicleBoarding::on_message(const net::GameMessage& m, bool hosting, std::uint8_t my_id,
                                EntitySync& entities, net::Session& net) {
  const auto decoded = decode_seat(m.data);
  if (!decoded) return;
  const auto& msg = *decoded;
  if (msg.op == SeatOp::State) {
    if (!hosting && m.from == net::kHostId && ledger_.apply(msg.player, msg.claim)) {
      if (msg.claim.vehicle) entities.prepare_player_seat(msg.claim.vehicle, msg.claim.seat,
          entities.player_ped ? entities.player_ped(msg.player) : 0);
      log::info("DPatch seat: player #{} car {} seat {} request {} revision {} {}", msg.player,
                msg.claim.vehicle, msg.claim.seat, msg.claim.request, msg.claim.revision,
                !msg.claim.vehicle ? "released" : msg.claim.confirmed ? "confirmed" : "reserved");
    }
    return;
  }
  if (msg.op == SeatOp::Denied) {
    if (m.from == net::kHostId && msg.player == my_id && pending_.request == msg.claim.request)
      cancel(hosting, my_id, entities, net, "Seat unavailable; try another seat");
    return;
  }
  if (!hosting || m.from >= SeatLedger::kPlayers || msg.player != m.from) return;
  const auto player = m.from;
  const auto now = net::steady_ms();
  if (msg.op == SeatOp::Release) {
    if (ledger_.release(player, msg.claim.request)) {
      log::info("DPatch seat: player #{} released request {}", player, msg.claim.request);
      broadcast(player, net);
    }
    return;
  }
  const n::Vehicle car = entities.vehicle_handle(msg.claim.vehicle);
  const n::Ped ped = entities.player_ped ? entities.player_ped(player) : 0;
  bool valid = car && ped && n::DoesVehicleExist(car) && n::DoesCharExist(ped) && !n::IsCharDead(ped) &&
               distance(ped, car) < 12.0f;
  if (valid && msg.claim.seat >= 0)
    valid = static_cast<std::uint32_t>(msg.claim.seat) < n::GetMaximumNumberOfPassengers(car);
  if (msg.op == SeatOp::Request && valid) {
    if (!n::IsCharInCar(ped, car) && !unlocked(car)) valid = false;
    const auto occupant = entities.seat_occupant(msg.claim.vehicle, msg.claim.seat);
    // Only humans and script-owned/story NPCs protect a seat. Ambient entities
    // are marked mission-owned for streaming, NOT because they are story actors.
    if (occupant && occupant != ped && entities.protected_occupant(occupant)) valid = false;
    if (valid && ledger_.reserve(player, msg.claim.vehicle, msg.claim.seat, msg.claim.request, now)) {
      entities.host_retain_vehicle(msg.claim.vehicle);
      const bool carjack = occupant && occupant != ped && !n::IsCharDead(occupant) && !entities.released_player_copy(occupant);
      if (!entities.prepare_player_seat(msg.claim.vehicle, msg.claim.seat, ped)) {
        ledger_.release(player, msg.claim.request);
        broadcast(player, net);
        net.send_game(encode_seat({SeatOp::Denied, player, msg.claim}), true);
        if (player == my_id && pending_.request == msg.claim.request)
          cancel(true, my_id, entities, net, "Seat could not be cleared; try again");
        return;
      }
      if (carjack) {
        std::uint32_t type = 0;
        n::invoke(0x18F477E1 /* GET_PED_TYPE */, occupant, &type);
        police::npc_crime(player, type == 6, false, net);
      }
      broadcast(player, net);
      log::info("DPatch seat: reserved player #{} car {} seat {} request {}", player,
                msg.claim.vehicle, msg.claim.seat, msg.claim.request);
      return;
    }
  } else if (msg.op == SeatOp::Commit && valid) {
    const auto& c = ledger_.get(player);
    if (c.vehicle == msg.claim.vehicle && c.seat == msg.claim.seat && ledger_.commit(player, msg.claim.request, now)) {
      if (c.seat == -1) entities.host_vehicle_owner(c.vehicle, player, net);
      broadcast(player, net);
      log::info("DPatch seat: confirmed player #{} car {} seat {} request {}", player, c.vehicle, c.seat, c.request);
      return;
    }
  }
  net.send_game(encode_seat({SeatOp::Denied, player, msg.claim}), true);
  if (player == my_id && pending_.request == msg.claim.request)
    cancel(true, my_id, entities, net, "Seat unavailable; try again");
}

void VehicleBoarding::request(std::uint32_t vehicle, std::int8_t seat, bool hosting, std::uint8_t my_id,
                             EntitySync& entities, net::Session& net, std::uint32_t now, bool animate) {
  const auto& current = ledger_.get(my_id);
  if (pending_.vehicle || (current.vehicle && !(current.confirmed && current.vehicle == vehicle &&
      current.seat >= 0 && seat == -1))) return;
  pending_ = {vehicle, ++next_request_, 0, now, seat, false};
  pending_since_ = now, outside_since_ = 0, animate_ = animate, task_started_ = false, commit_sent_ = false;
  log::info("DPatch seat: requesting car {} seat {} token {} {}", vehicle, seat, pending_.request,
            animate ? "entry" : "observed native entry");
  submit(SeatOp::Request, pending_, hosting, my_id, entities, net);
}
void VehicleBoarding::cancel(bool hosting, std::uint8_t my_id, EntitySync& entities, net::Session& net, const char* reason) {
  if (!pending_.vehicle) return;
  const auto old = pending_;
  pending_ = {};
  submit(SeatOp::Release, old, hosting, my_id, entities, net);
  const n::Ped me = n::GetPlayerChar(n::GetPlayerId());
  const n::Vehicle car = entities.vehicle_handle(old.vehicle);
  if (me && n::DoesCharExist(me)) {
    if (task_started_) n::ClearCharTasks(me);
    if (task_started_ && car && n::DoesVehicleExist(car) && actual_seat(me, car) == old.seat) {
      const auto at = n::GetOffsetFromCharInWorldCoords(me, {3.0f, 0.0f, 0.5f});
      n::WarpCharFromCarToCoord(me, at);
    }
  }
  task_started_ = false, commit_sent_ = false, hold_exit_ = false;
  cooldown_until_ = net::steady_ms() + 1000;
  log::warn("DPatch seat: cancelled request {} ({})", old.request, reason);
  phone::notify(reason);
}

void VehicleBoarding::tick(bool active, bool hosting, std::uint8_t my_id, n::Ped me, std::uint32_t now,
                          EntitySync& entities, net::Session& net) {
  if (!active) { clear(); return; }
  // Streaming/model swaps can temporarily remove the local ped. This is NOT a
  // new session: resetting revisions here would make peers reject future claims.
  if (my_id >= SeatLedger::kPlayers || !me || !n::DoesCharExist(me)) { latch_.reset(); return; }
  if (protected_ped_ != me) {
    if (protected_ped_ && n::DoesCharExist(protected_ped_)) n::invoke(kCantDrag, protected_ped_, false);
    protected_ped_ = me;
    n::invoke(kCantDrag, me, true);
    protected_local_ = true;
  }
  if (hosting) {
    for (std::uint8_t p = 0; p < SeatLedger::kPlayers; ++p) {
      const auto& c = ledger_.get(p);
      const auto ped = entities.player_ped ? entities.player_ped(p) : 0;
      if (ledger_.expire(p, now) || (c.vehicle && ((ped && n::DoesCharExist(ped) && n::IsCharDead(ped)) ||
          !entities.owner_of(c.vehicle)) && ledger_.release(p))) broadcast(p, net);
    }
  }
  const bool interactive = input::game_focused() && n::invoke<bool>(0x30CD2F1F /* IS_PLAYER_CONTROL_ON */, n::GetPlayerId()) &&
                           !n::invoke<bool>(0x6C4568A7 /* IS_PAUSE_MENU_ACTIVE */);
  const bool down = input::game_focused() && (n::invoke<bool>(kIsControlPressed, 0, kEnter) || n::invoke<bool>(kIsControlPressed, 0, kExit));
  bool pressed = false;
  if (interactive) pressed = latch_.update(down); else latch_.reset();
  if (!down) hold_exit_ = false;
  // Host submit() mutates the ledger synchronously. Keep this tick's observation
  // stable; do not let release/replace rewrite the reference halfway through it.
  const auto own = ledger_.get(my_id);
  if (!own.vehicle) release_gate_.clear();
  const bool alive = !n::IsCharDead(me);
  const n::Vehicle physical = alive && n::IsCharInAnyCar(me) ? n::StoreCarCharIsInNoSave(me) : 0;
  // Retain/register a real vehicle even before the reliable claim is confirmed.
  const auto physical_id = physical ? entities.register_vehicle(physical, my_id, hosting, net) : std::nullopt;
  if (own.vehicle && own.confirmed) {
    const n::Vehicle car = entities.vehicle_handle(own.vehicle);
    const auto seat = actual_seat(me, car);
    if (seat && *seat == own.seat && alive) {
      outside_since_ = 0;
    } else {
      if (!outside_since_) outside_since_ = now;
      if (!release_gate_.sent_for(own) && (!alive || now - outside_since_ > 250)) {
        release_gate_.mark(own);
        submit(SeatOp::Release, own, hosting, my_id, entities, net);
      }
    }
    if (pending_.request == own.request) pending_ = {}, task_started_ = false, commit_sent_ = false;
  }
  if (pending_.vehicle) {
    const auto car = entities.vehicle_handle(pending_.vehicle);
    if (!alive || !car || !n::DoesVehicleExist(car) || now - pending_since_ > 8000 || distance(me, car) > 15.0f) {
      cancel(hosting, my_id, entities, net, "Entry cancelled (vehicle moved or timed out)");
    } else if (own.vehicle == pending_.vehicle && own.request == pending_.request) {
      if (animate_ && !task_started_) {
        n::ClearCharTasks(me); // cancel the default carjack before issuing an explicit seat task
        n::invoke(kDisableAutoExit, me, true);
        hold_exit_ = down;
        entities.prepare_player_seat(pending_.vehicle, pending_.seat, me);
        if (pending_.seat < 0 && n::IsCharInCar(me, car))
          n::invoke(0x011D360D /* TASK_SHUFFLE_TO_NEXT_CAR_SEAT */, me, car);
        else if (pending_.seat < 0) n::invoke(kEnterDriver, me, car, 6000u);
        else n::invoke(kEnterPassenger, me, car, 6000u, static_cast<std::uint32_t>(pending_.seat));
        task_started_ = true;
      }
      auto seated = actual_seat(me, car);
      // A blocked door must not strand the player forever. Only an agreed, empty
      // seat in a slow, nearby car may use this one-shot fallback after 5.5 seconds.
      if (animate_ && !seated && now - pending_since_ > 5500 && distance(me, car) < 3.2f && n::GetCarSpeed(car) < 2.0f) {
        const auto occupant = pending_.seat == -1 ? n::GetDriverOfCar(car)
            : n::GetCharInCarPassengerSeat(car, static_cast<std::uint32_t>(pending_.seat));
        if (!occupant) {
          n::ClearCharTasks(me);
          if (pending_.seat < 0) n::WarpCharIntoCar(me, car);
          else n::WarpCharIntoCarAsPassenger(me, car, static_cast<std::uint32_t>(pending_.seat));
          seated = actual_seat(me, car);
          log::info("DPatch seat: nearby empty-seat fallback, car {} seat {}", pending_.vehicle, pending_.seat);
        }
      }
      if (seated && *seated == pending_.seat && !commit_sent_) {
        commit_sent_ = true;
        submit(SeatOp::Commit, pending_, hosting, my_id, entities, net);
      }
    }
  }
  const bool cooling = static_cast<std::int32_t>(now - cooldown_until_) < 0;
  // F from a passenger seat takes a genuinely vacant wheel instead of requiring
  // exit/re-entry. The reliable ledger switches the reservation atomically.
  if (physical && own.vehicle && own.confirmed && own.seat >= 0 && pressed && !pending_.vehicle && !cooling &&
      (!n::GetDriverOfCar(physical) || entities.released_player_copy(n::GetDriverOfCar(physical))) &&
      !ledger_.occupied(own.vehicle, -1)) {
    hold_exit_ = down;
    request(own.vehicle, -1, hosting, my_id, entities, net, now, true);
  }
  if (!pending_.vehicle && !own.vehicle && physical_id && !cooling) {
    if (const auto seat = actual_seat(me, physical)) request(*physical_id, *seat, hosting, my_id, entities, net, now, false);
  }

  // Shared traffic uses the same reliable entry path as a partner's car.
  // Its NPCs have an artificial mission flag for GC; vanilla carjack eligibility
  // must not accidentally make those ordinary drivers/passengers untouchable.
  std::uint32_t target = 0;
  n::Vehicle would_enter = 0;
  if (!physical && alive && interactive)
    n::invoke(0x20430265 /* GET_VEHICLE_PLAYER_WOULD_ENTER */, n::GetPlayerId(), &would_enter);
  float best = 4.5f;
  if (would_enter && n::DoesVehicleExist(would_enter) && unlocked(would_enter)) {
    if (const auto id = entities.id_for_handle(would_enter, EntityType::Vehicle); id && distance(me, would_enter) < best)
      target = *id;
  }
  if (!physical && alive && interactive && pressed && !would_enter && !target) {
    // Some mission-owned-for-GC occupants hide the vanilla candidate entirely.
    for (const auto& candidate : entities.status()) {
      if (candidate.type != EntityType::Vehicle) continue;
      const auto car = entities.vehicle_handle(candidate.id);
      if (!car || !n::DoesVehicleExist(car) || !unlocked(car)) continue;
      const auto d = distance(me, car);
      if (d < best) best = d, target = candidate.id;
    }
  }
  for (std::uint8_t p = 0; p < SeatLedger::kPlayers; ++p) {
    if (p == my_id) continue;
    const auto c = confirmed(p);
    if (!c) continue;
    const auto car = entities.vehicle_handle(c->vehicle);
    if (!car || !n::DoesVehicleExist(car) || (would_enter && would_enter != car)) continue;
    const float d = distance(me, car);
    if (d < best) best = d, target = c->vehicle;
  }
  const bool block = !physical && (pending_.vehicle || (target && alive && interactive));
  if (block || blocked_entry_) n::invoke(kDisableEntry, n::GetPlayerId(), block);
  blocked_entry_ = block;
  if (!physical && target && pressed && !pending_.vehicle && !own.vehicle && !cooling) {
    const auto car = entities.vehicle_handle(target);
    std::int8_t selected = -2;
    // A vacant wheel may be requested after the previous driver really left.
    const auto driver_ped = n::GetDriverOfCar(car);
    if (!ledger_.occupied(target, -1) && (!driver_ped || !entities.protected_occupant(driver_ped))) selected = -1;
    else {
      const auto count = std::min<std::uint32_t>(n::GetMaximumNumberOfPassengers(car), 8);
      for (std::uint32_t seat = 0; seat < count; ++seat)
        if (n::IsCarPassengerSeatFree(car, seat) && !ledger_.occupied(target, static_cast<std::int8_t>(seat))) {
          selected = static_cast<std::int8_t>(seat); break;
        }
      if (selected == -2) for (std::uint32_t seat = 0; seat < count; ++seat) {
        const auto occupant = n::GetCharInCarPassengerSeat(car, seat);
        if (!ledger_.occupied(target, static_cast<std::int8_t>(seat)) &&
            occupant && !entities.protected_occupant(occupant)) {
          selected = static_cast<std::int8_t>(seat); break;
        }
      }
    }
    if (selected == -2) phone::notify("No free passenger seats");
    else request(target, selected, hosting, my_id, entities, net, now, true);
  }
  n::invoke(kDisableAutoExit, me, hold_exit_ || (pending_.vehicle && animate_));
}

void VehicleBoarding::capture(n::Ped me, std::uint8_t my_id, PlayerState& state, const EntitySync& entities) const {
  state.vehicle_id = 0, state.seat = -1, state.in_vehicle = 0;
  if (!me || my_id >= SeatLedger::kPlayers) return;
  if (const auto c = confirmed(my_id); c && n::IsCharInAnyCar(me)) {
    const auto car = n::StoreCarCharIsInNoSave(me);
    const auto seat = actual_seat(me, car);
    if (seat && *seat == c->seat && car == entities.vehicle_handle(c->vehicle))
      state.vehicle_id = c->vehicle, state.seat = c->seat, state.in_vehicle = 1;
  }
}

void VehicleBoarding::clear() {
  if (blocked_entry_) n::invoke(kDisableEntry, n::GetPlayerId(), false);
  if (protected_ped_ && n::DoesCharExist(protected_ped_)) {
    n::invoke(kDisableAutoExit, protected_ped_, false);
    if (protected_local_) n::invoke(kCantDrag, protected_ped_, false);
  }
  ledger_.clear();
  latch_.reset();
  pending_ = {};
  pending_since_ = outside_since_ = cooldown_until_ = 0;
  animate_ = task_started_ = commit_sent_ = false;
  release_gate_.clear();
  blocked_entry_ = protected_local_ = hold_exit_ = false;
  protected_ped_ = 0;
  // Keep the monotonically increasing request counter across reconnects.
}
} // namespace ivc::sync
