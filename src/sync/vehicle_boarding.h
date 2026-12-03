#pragma once
#include "sync/entity_sync.h"
#include "sync/seat_protocol.h"

namespace ivc::sync {

class VehicleBoarding {
 public:
  void tick(bool active, bool hosting, std::uint8_t my_id, natives::Ped me, std::uint32_t now,
            EntitySync& entities, net::Session& net);
  void on_message(const net::GameMessage& m, bool hosting, std::uint8_t my_id,
                  EntitySync& entities, net::Session& net);
  void on_joined(net::Session& net);
  void on_left(std::uint8_t player, bool hosting, net::Session& net);
  void capture(natives::Ped me, std::uint8_t my_id, PlayerState& state, const EntitySync& entities) const;
  std::optional<SeatClaim> confirmed(std::uint8_t player) const;
  // One local human, two representations. Does not change the ledger or evict
  // anybody else; destination must be on foot and source must own this exact seat.
  bool handoff_local_actor(std::uint8_t my_id,natives::Ped from,natives::Ped to,EntitySync& entities);
  std::optional<SeatClaim> claim(std::uint8_t player) const {
    if (player >= SeatLedger::kPlayers || !ledger_.get(player).vehicle) return std::nullopt;
    return ledger_.get(player);
  }
  bool seat_claimed(std::uint32_t vehicle, std::int8_t seat) const { return ledger_.occupied(vehicle, seat); }
  std::optional<std::uint8_t> driver(std::uint32_t vehicle) const;
  bool in_use(std::uint32_t vehicle) const;
  void clear();
 private:
  void broadcast(std::uint8_t player, net::Session& net);
  void submit(SeatOp op, const SeatClaim& claim, bool hosting, std::uint8_t my_id,
              EntitySync& entities, net::Session& net);
  void request(std::uint32_t vehicle, std::int8_t seat, bool hosting, std::uint8_t my_id,
               EntitySync& entities, net::Session& net, std::uint32_t now, bool animate);
  void cancel(bool hosting, std::uint8_t my_id, EntitySync& entities, net::Session& net, const char* reason);
  SeatLedger ledger_;
  EntryLatch latch_;
  SeatClaim pending_;
  std::uint32_t next_request_ = 0, pending_since_ = 0, outside_since_ = 0, cooldown_until_ = 0;
  bool animate_ = false, task_started_ = false, commit_sent_ = false;
  SeatReleaseGate release_gate_;
  bool blocked_entry_ = false, protected_local_ = false, hold_exit_ = false;
  natives::Ped protected_ped_ = 0;
};

} // namespace ivc::sync
