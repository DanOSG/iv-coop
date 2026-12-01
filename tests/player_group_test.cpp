#include "game/player_group.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

using ivc::player_slots::ensure_ped_group;
using ivc::player_slots::kNoPedGroup;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); std::exit(1); } } while (false)

struct FakeApi {
  std::map<std::int32_t, std::uint32_t> membership;
  std::map<std::uint32_t, std::int32_t> leaders;
  std::set<std::int32_t> peds;
  std::uint32_t next_group = 0;
  int creates = 0, assigns = 0;
  bool full = false, fail_attach = false;
  std::uint32_t group_of(std::int32_t ped) {
    const auto it = membership.find(ped);
    return it == membership.end() ? kNoPedGroup : it->second;
  }
  bool exists(std::uint32_t group) { return leaders.contains(group); }
  bool ped_exists(std::int32_t ped) { return peds.contains(ped); }
  std::int32_t leader_of(std::uint32_t group) { return leaders.at(group); }
  std::uint32_t create() {
    ++creates;
    if (full) return kNoPedGroup;
    leaders[next_group] = 0;
    return next_group++;
  }
  void set_leader(std::uint32_t group, std::int32_t ped) {
    ++assigns;
    if (fail_attach) return;
    leaders.at(group) = ped;
    membership[ped] = group;
  }
};

int main() {
  // New player: a real group is required before exposure to the entry task.
  // Group handle zero is valid and must not be mistaken for allocation failure.
  FakeApi api;
  api.peds.insert(10);
  std::uint32_t owned = kNoPedGroup;
  CHECK(ensure_ped_group(10, owned, api));
  CHECK(owned == 0 && api.group_of(10) == 0 && api.leader_of(0) == 10);
  CHECK(api.creates == 1 && api.assigns == 1);

  // Repeated join/park/reuse of the same ped must not consume group capacity.
  for (int i = 0; i < 100; ++i) CHECK(ensure_ped_group(10, owned, api));
  CHECK(api.creates == 1 && api.assigns == 1);

  // CHANGE_PLAYER_MODEL replaces the ped. Retain and reattach the owned group.
  api.peds.erase(10);
  api.membership.erase(10);
  api.peds.insert(11);
  CHECK(ensure_ped_group(11, owned, api));
  CHECK(api.creates == 1 && api.leader_of(owned) == 11 && api.group_of(11) == owned);

  // Preserve any valid assignment the engine/story already gave the player.
  api.leaders[7] = 20;
  api.membership[12] = 7;
  CHECK(ensure_ped_group(12, owned, api));
  CHECK(api.leader_of(7) == 20 && api.creates == 1 && api.assigns == 2);

  // A group now led by another live ped must never be stolen back.
  api.peds.insert(11);
  api.peds.insert(13);
  CHECK(ensure_ped_group(13, owned, api));
  CHECK(owned == 1 && api.leader_of(0) == 11 && api.leader_of(1) == 13);

  // World reload/group destruction: discard the stale handle and create again.
  api.leaders.erase(owned); // even if the ped still reports the destroyed handle
  CHECK(ensure_ped_group(13, owned, api));
  CHECK(owned == 2 && api.group_of(13) == 2);

  // An exhausted pool must report failure, not publish a groupless player.
  FakeApi exhausted;
  exhausted.full = true;
  std::uint32_t missing = kNoPedGroup;
  CHECK(!ensure_ped_group(10, missing, exhausted));
  CHECK(missing == kNoPedGroup && exhausted.assigns == 0);

  // A native that fails to attach is not treated as successful initialization.
  FakeApi failing;
  failing.fail_attach = true;
  CHECK(!ensure_ped_group(10, missing, failing));
  CHECK(missing == 0 && failing.creates == 1);
  failing.fail_attach = false;
  CHECK(ensure_ped_group(10, missing, failing));
  CHECK(failing.creates == 1); // retries reuse the allocation

  std::puts("player_group_test: all lifecycle checks passed");
}
