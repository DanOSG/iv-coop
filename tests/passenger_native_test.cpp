#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include "game/natives.h"

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while(false)
namespace n = ivc::natives;
namespace {
bool exists = true;
std::uint32_t capacity = 3;
std::array<n::Ped, 8> occupants{};
int raw_calls = 0, capacity_calls = 0, free_calls = 0;
std::uint32_t arg(n::CallContext* c, int i) { return static_cast<std::uint32_t*>(c->args)[i]; }
void has_car(n::CallContext* c) { CHECK(arg(c, 0) == 91); *static_cast<bool*>(c->result) = exists; }
void max_seats(n::CallContext* c) { ++capacity_calls; CHECK(arg(c, 0) == 91); *reinterpret_cast<std::uint32_t*>(arg(c, 1)) = capacity; }
void is_free(n::CallContext* c) {
  ++free_calls; CHECK(arg(c, 0) == 91 && arg(c, 1) < capacity);
  *static_cast<bool*>(c->result) = occupants[arg(c, 1)] == 0;
}
void unsafe_get(n::CallContext* c) {
  ++raw_calls; CHECK(arg(c, 0) == 91 && arg(c, 1) < capacity);
  CHECK(occupants[arg(c, 1)] != 0); // invoking this on an empty seat is the actual regression
  *reinterpret_cast<n::Ped*>(arg(c, 2)) = occupants[arg(c, 1)];
}
}
namespace ivc::natives {
void* handler(std::uint32_t hash) {
  switch(hash) {
    case 0x67A42263: return reinterpret_cast<void*>(&has_car);
    case 0x554014F1: return reinterpret_cast<void*>(&max_seats);
    case 0x1BDA0DA5: return reinterpret_cast<void*>(&is_free);
    case 0x5E756B51: return reinterpret_cast<void*>(&unsafe_get);
    default: CHECK(false); return nullptr;
  }
}
}
int main() {
  CHECK(n::GetCharInCarPassengerSeat(0, 0) == 0);
  exists = false;
  CHECK(n::GetCharInCarPassengerSeat(91, 0) == 0 && capacity_calls == 0);
  exists = true;
  CHECK(n::GetCharInCarPassengerSeat(91, 3) == 0 && free_calls == 0);
  CHECK(n::GetCharInCarPassengerSeat(91, std::numeric_limits<std::uint32_t>::max()) == 0);
  for (std::uint32_t i = 0; i < capacity; ++i) CHECK(n::GetCharInCarPassengerSeat(91, i) == 0);
  CHECK(raw_calls == 0);
  occupants[1] = 6914;
  CHECK(n::GetCharInCarPassengerSeat(91, 0) == 0);
  CHECK(n::GetCharInCarPassengerSeat(91, 1) == 6914 && raw_calls == 1);
  CHECK(n::GetCharInCarPassengerSeat(91, 2) == 0 && raw_calls == 1);
  occupants[1] = 0; // passenger left between frames
  CHECK(n::GetCharInCarPassengerSeat(91, 1) == 0 && raw_calls == 1);
  capacity = 0;
  CHECK(n::GetCharInCarPassengerSeat(91, 0) == 0 && raw_calls == 1);
  std::cout << "Passenger native guard: empty, occupied, invalid and missing vehicle cases passed\n";
}
