#include "game/vehicle_engine.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include "core/game_version.h"
#include "core/log.h"
namespace ivc::vehicle_engine {
namespace {
namespace n = natives;
std::uintptr_t base() { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
bool supported() {
  static const bool verified = [] {
    if (query_game_version() != kSupportedVersion) return false;
    // CE engine-off A4DC90 clears running/starting bits 0x18 at CVehicle+F14.
    // On A4DCA0 sets bit8 (immediate) or bit16 (starter). Verified offline.
    constexpr std::array<std::uint8_t, 7> expected{0x80,0xA1,0x14,0x0F,0,0,0xE7};
    std::array<std::uint8_t, 7> actual{};
    SIZE_T copied = 0;
    const bool ok = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base()+0x64DC90),
        actual.data(), actual.size(), &copied) && copied == actual.size() && actual == expected;
    if (!ok) log::warn("Engine replication: CE engine-state signature unavailable; leaving native state untouched");
    return ok;
  }();
  return verified;
}
void* vehicle_object(n::Vehicle car) {
  // BCBFB0 (GET_VEHICLE_ENGINE_REVS) uses precisely this pool and GetAt path.
  // Calls are game-thread only; SEH handles invalid/unavailable pool state.
  __try {
    auto* pool = *reinterpret_cast<void**>(base()+0xEE22A4); // static12E22A4
    if (!pool) return nullptr;
    using At = void*(__thiscall*)(void*, std::uint32_t);
    return reinterpret_cast<At>(base()+0x99D20)(pool, car); // static499D20
  } __except(EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
} // namespace
Snapshot read(n::Vehicle car) {
  Snapshot result;
  if (!car || !n::DoesVehicleExist(car) || !supported()) return result;
  const auto object = reinterpret_cast<std::uintptr_t>(vehicle_object(car));
  if (!object) return result;
  std::uint8_t flags = 0;
  SIZE_T copied = 0;
  if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(object+0xF14), &flags, 1, &copied) || copied != 1)
    return result;
  result.state = (flags & 0x18) ? 2 : 1;
  const float rpm = n::invoke<float>(0x2FFA0249 /* GET_VEHICLE_ENGINE_REVS */, car);
  result.rpm = std::isfinite(rpm) ? std::clamp(rpm, 0.0f, 2.0f) : 0.0f;
  return result;
}
void apply(n::Vehicle car, std::uint8_t state) {
  if (state < 1 || state > 2 || !car || !n::DoesVehicleExist(car)) return;
  const auto local = n::GetPlayerChar(n::GetPlayerId());
  if (local && n::GetDriverOfCar(car) == local) return;
  const auto actual = read(car);
  if (actual.state && actual.state != state) n::SetCarEngineOn(car, state == 2, true);
}
} // namespace ivc::vehicle_engine
