#pragma once
// CE 1.2.0.59 only. Read-only enumeration: random-character natives exclude
// grouped actors (BA2B90), including police squads. Never guess pool generations.
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include "core/game_version.h"
#include "core/log.h"
#include "game/natives.h"

namespace ivc::population {
inline bool read(const void* from, void* to, std::size_t count) {
  SIZE_T copied = 0;
  return ReadProcessMemory(GetCurrentProcess(), from, to, count, &copied) && copied == count;
}
inline std::vector<natives::Ped> peds() {
  std::vector<natives::Ped> out;
  struct Binding { std::uintptr_t pool_global = 0, get_ref = 0; };
  static const Binding binding = [] {
    Binding b;
    if (!(query_game_version() == kSupportedVersion)) return b;
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // IS_CHAR_DEAD implementation BA8320 loads the ped pool at +4.
    // GET_CHAR_IN_CAR_PASSENGER_SEAT implementation BCAB20 calls pool::GetRef
    // at +21h. Both instructions were verified in the supported executable.
    std::uint8_t load[6]{}, call[5]{};
    if (!read(reinterpret_cast<void*>(base + 0x7A8324), load, sizeof(load)) ||
        !read(reinterpret_cast<void*>(base + 0x7CAB41), call, sizeof(call)) ||
        load[0] != 0x8B || load[1] != 0x0D || call[0] != 0xE8) {
      log::warn("Population pool: CE instruction check failed, enumeration disabled");
      return b;
    }
    std::uint32_t global = 0;
    std::int32_t displacement = 0;
    std::memcpy(&global, load + 2, 4);
    std::memcpy(&displacement, call + 1, 4);
    const auto fn = base + 0x7CAB46 + displacement;
    if (global != base + 0x14B6F1C || fn != base + 0xB7020) {
      log::warn("Population pool: CE target check failed, enumeration disabled");
      return b;
    }
    b.pool_global = global, b.get_ref = fn;
    log::info("Population pool: verified CE ped enumeration (includes police squads)");
    return b;
  }();
  if (!binding.pool_global) return out;
  // Header layout is read by the native BA7850 enumeration: data +0, flags +4,
  // count +8, stride +C. No raw CPed fields are accessed or written here.
  struct Header { std::uintptr_t data, flags; std::uint32_t count, stride; } h{};
  static_assert(sizeof(Header) == 16);
  std::uintptr_t pool = 0;
  if (!read(reinterpret_cast<void*>(binding.pool_global), &pool, sizeof(pool)) || !pool ||
      !read(reinterpret_cast<void*>(pool), &h, sizeof(h)) || !h.data || !h.flags ||
      !h.count || h.count > 4096 || h.stride < 0x100 || h.stride > 0x10000 ||
      static_cast<std::uint64_t>(h.data) + static_cast<std::uint64_t>(h.count) * h.stride > 0xFFFFFFFFull) return out;
  std::vector<std::uint8_t> flags(h.count);
  if (!read(reinterpret_cast<void*>(h.flags), flags.data(), flags.size())) return out;
  using GetRef = natives::Ped(__thiscall*)(void*, void*);
  const auto get_ref = reinterpret_cast<GetRef>(binding.get_ref);
  for (std::uint32_t i = 0; i < h.count; ++i) {
    if (flags[i] & 0x80) continue;
    const auto ped = get_ref(reinterpret_cast<void*>(pool), reinterpret_cast<void*>(h.data + i * h.stride));
    if (ped && natives::DoesCharExist(ped)) out.push_back(ped);
  }
  return out;
}
} // namespace ivc::population
