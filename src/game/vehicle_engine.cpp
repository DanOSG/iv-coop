#include "game/vehicle_engine.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <cstring>
#include <MinHook.h>
#include "core/game_version.h"
#include "core/log.h"
#include "sync/vehicle_input_policy.h"
namespace ivc::vehicle_engine {
namespace {
namespace n = natives;
std::uintptr_t base() { static const auto address=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));return address; }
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
bool controls_supported() {
  static const bool verified=[] {
    if (!supported()) return false;
    // Native vehicle state save A3F47B and restore A453FB agree on this tuple:
    // actual steering1088, gas1078, brake107C. Not inferred from an old SDK.
    constexpr std::array<std::uint8_t,27> expected{
      0x8B,0x86,0x88,0x10,0,0,0x89,0x41,0x4C,
      0x8B,0x86,0x78,0x10,0,0,0x89,0x41,0x50,
      0x8B,0x86,0x7C,0x10,0,0,0x89,0x41,0x54};
    std::array<std::uint8_t,27> bytes{}; SIZE_T copied=0;
    bool ok=ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(base()+0x63F47B),bytes.data(),bytes.size(),&copied) && copied==bytes.size() && bytes==expected;
    auto verify=[](std::uintptr_t rva,const auto& expected_bytes) {
      auto actual=expected_bytes; SIZE_T n=0;
      return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(base()+rva),actual.data(),actual.size(),&n) && n==actual.size() && actual==expected_bytes;
    };
    ok=ok && verify(0x7CBFC3,std::array<std::uint8_t,7>{0xD9,0x80,0x94,0x10,0,0,0xC3}) &&
      verify(0x7CBFE3,std::array<std::uint8_t,8>{0x0F,0xBF,0x80,0x90,0x10,0,0,0xC3}) &&
      verify(0x63C069,std::array<std::uint8_t,7>{0xF6,0x81,0x14,0x0F,0,0,0x80});
    if (!ok) log::warn("Vehicle inputs: CE field signature unavailable; no input/gear/RPM writes");
    else log::info("Vehicle inputs: verified CE pedals/steering/handbrake/gear/revs");
    return ok;
  }();
  return verified;
}
bool road_vehicle(n::Vehicle car,bool* bike=nullptr) {
  const auto model=n::GetCarModel(car);
  if (n::invoke<bool>(0x6EA92FD5 /* IS_THIS_MODEL_A_CAR */,model)) {if (bike) *bike=false;return true;}
  const bool is_bike=n::invoke<bool>(0x57F46B33 /* IS_THIS_MODEL_A_BIKE */,model);
  if (bike) *bike=is_bike;
  return is_bike;
}
// In-process hot data access: do not enter the kernel for every pedal/flag.
// Calls retain CE signatures + generation/driver/age checks. SEH fails closed;
// unlike WriteProcessMemory this NEVER changes page protection to make a write work.
bool copy_field(std::uintptr_t at,void* out,SIZE_T size) {
  if (!at || !out) return false;
  __try {std::memcpy(out,reinterpret_cast<const void*>(at),size);return true;}
  __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
bool write_field(std::uintptr_t at,const void* from,SIZE_T size) {
  if (!at || !from) return false;
  __try {std::memcpy(reinterpret_cast<void*>(at),from,size);return true;}
  __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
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
bool write_inputs(std::uintptr_t object,const Snapshot& s,bool bike=false) {
  std::uint8_t flags=0;
  if (!copy_field(object+0xF14,&flags,1)) return false;
  const auto& c=s.controls;
  std::uintptr_t handling=0;float max_angle=0;
  if (!copy_field(object+0xDC8,&handling,sizeof(handling)) || !handling ||
      !copy_field(handling+0x84,&max_angle,sizeof(max_angle))) return false;
  const auto desired=sync::desired_vehicle_steer(c.steer,max_angle,bike);
  if (!desired) return false;
  const std::array<float,5> input{c.gas,c.brake,*desired,0.0f,c.steer};
  flags=static_cast<std::uint8_t>((flags&~0x80u)|((c.flags&sync::VehicleControls::kHandbrake) ? 0x80u : 0u));
  return write_field(object+0x1078,input.data(),sizeof(input)) && write_field(object+0xF14,&flags,1) &&
      write_field(object+0x1090,&c.gear,sizeof(c.gear)) && write_field(object+0x1094,&s.rpm,sizeof(s.rpm));
}
struct InputLease { n::Vehicle handle=0; std::uintptr_t object=0,driver=0; n::Ped driver_handle=0; DWORD at=0; Snapshot state; };
std::uintptr_t ped_object(n::Ped ped);
std::array<InputLease,256> input_leases{};
std::mutex input_lock;
using ProcessAI=void(__thiscall*)(void*);
ProcessAI original_car_ai=nullptr,original_bike_ai=nullptr;
struct InputStats {
  std::array<std::uint32_t,2> entries{},matches{},writes{};
  std::uint32_t failures=0,expired=0,generation=0,driver=0,protected_driver=0,armed=0;
} input_stats;
std::array<std::uintptr_t,2> protected_drivers{};
DWORD post_report=0;
void restore_ai_inputs(void* self,unsigned stage) {
  const auto object=reinterpret_cast<std::uintptr_t>(self);
  std::lock_guard lock(input_lock);
  ++input_stats.entries[stage];
  for (const auto& lease:input_leases) {
    if (!lease.handle || lease.object!=object) continue;
    ++input_stats.matches[stage];
    if (!sync::input_lease_fresh(GetTickCount(),lease.at)) {++input_stats.expired;break;}
    // Native AI has FINISHED, but wheel physics has not consumed its controls.
    // No script natives here. Generation/object/driver and actual local bodies
    // must all still match the script-stage proof before any write.
    if (vehicle_object(lease.handle)!=self) {++input_stats.generation;break;}
    std::uintptr_t driver=0;
    if (!copy_field(object+0xF50,&driver,sizeof(driver)) || driver!=lease.driver) {++input_stats.driver;break;}
    if (driver && ped_object(lease.driver_handle)!=driver) {++input_stats.generation;break;}
    if (!sync::input_driver_allowed(lease.driver,driver,protected_drivers[0],protected_drivers[1])) {
      ++input_stats.protected_driver;break;
    }
    if (write_inputs(object,lease.state,stage==1)) ++input_stats.writes[stage];else ++input_stats.failures;
    break;
  }
}
void __fastcall process_car_ai(void* self,void*) {original_car_ai(self);restore_ai_inputs(self,0);}
void __fastcall process_bike_ai(void* self,void*) {original_bike_ai(self);restore_ai_inputs(self,1);}
bool install_input_hook() {
  static const bool ok=[] {
    if (!controls_supported()) return false;
    auto verify=[](std::uintptr_t rva,const auto& expected) {
      auto actual=expected;
      return copy_field(base()+rva,actual.data(),actual.size()) && actual==expected;
    };
    // CE CAutomobile/CBike AI dispatch: ECX=vehicle, NO stack arguments,
    // ret C3. C341F0 writes .2/.5/full brake/HB directly without A4B360.
    // B6A4C4 calls car AI before the caller continues physical processing.
    // Hook the OUTER AI result, not the inner pad-only routine.
    const std::array<std::uint8_t,7> tail{0x5F,0x5E,0x5B,0x8B,0xE5,0x5D,0xC3};
    if (!verify(0x8341F0,std::array<std::uint8_t,13>{0x55,0x8B,0xEC,0x83,0xE4,0xF0,0x83,0xEC,0x34,0x53,0x56,0x8B,0xF1}) ||
        !verify(0x8EC590,std::array<std::uint8_t,13>{0x55,0x8B,0xEC,0x83,0xE4,0xF0,0x83,0xEC,0x24,0x53,0x56,0x8B,0xF1}) ||
        !verify(0x834756,tail) || !verify(0x8EC8BD,tail) ||
        !verify(0x8345CA,std::array<std::uint8_t,10>{0xC7,0x86,0x7C,0x10,0,0,0xCD,0xCC,0x4C,0x3E}) ||
        !verify(0x834580,std::array<std::uint8_t,10>{0xC7,0x86,0x7C,0x10,0,0,0,0,0,0x3F}) ||
        !verify(0x834D60,std::array<std::uint8_t,14>{0x8B,0x87,0xC8,0x0D,0,0,0xF3,0x0F,0x10,0x98,0x84,0,0,0}) ||
        !verify(0x8ECD94,std::array<std::uint8_t,4>{0xF3,0x0F,0x59,0xC9}) ||
        !verify(0x8ECDBF,std::array<std::uint8_t,26>{0x8B,0x86,0xC8,0x0D,0,0,0xF3,0x0F,0x10,0x80,0x84,0,0,0,0xF3,0x0F,0x59,0xC1,0xF3,0x0F,0x11,0x86,0x88,0x10,0,0})) {
      log::warn("Vehicle inputs: post-AI signatures unavailable; script-stage fallback only");return false;
    }
    auto* car_entry=reinterpret_cast<void*>(base()+0x8341F0);
    auto* bike_entry=reinterpret_cast<void*>(base()+0x8EC590);
    if (MH_CreateHook(car_entry,reinterpret_cast<void*>(&process_car_ai),reinterpret_cast<void**>(&original_car_ai))!=MH_OK) {
      log::warn("Vehicle inputs: car AI hook creation failed");return false;
    }
    if (MH_CreateHook(bike_entry,reinterpret_cast<void*>(&process_bike_ai),reinterpret_cast<void**>(&original_bike_ai))!=MH_OK) {
      MH_RemoveHook(car_entry);log::warn("Vehicle inputs: bike AI hook creation failed");return false;
    }
    if (MH_EnableHook(car_entry)!=MH_OK || MH_EnableHook(bike_entry)!=MH_OK) {
      MH_DisableHook(car_entry);MH_DisableHook(bike_entry);
      MH_RemoveHook(car_entry);MH_RemoveHook(bike_entry);
      log::warn("Vehicle inputs: post-AI hook enable failed; script-stage fallback only");return false;
    }
    log::info("Vehicle inputs: guarded CE CAR/BIKE post-AI control restoration installed (not pad-only)");
    return true;
  }();
  return ok;
}
std::uintptr_t ped_object(n::Ped ped) {
  __try {
    auto* pool=*reinterpret_cast<void**>(base()+0x14B6F1C);
    using At=void*(__thiscall*)(void*,std::uint32_t);
    return pool && ped ? reinterpret_cast<std::uintptr_t>(reinterpret_cast<At>(base()+0x99D20)(pool,ped)) : 0;
  } __except(EXCEPTION_EXECUTE_HANDLER) {return 0;}
}
void arm_inputs(n::Vehicle car,std::uintptr_t object,const Snapshot& state,std::uintptr_t hero,std::uintptr_t controlled,std::uint32_t source_age) {
  if (!install_input_hook()) return;
  std::uintptr_t driver=0;
  if (!copy_field(object+0xF50,&driver,sizeof(driver))) return;
  const auto driver_handle=n::GetDriverOfCar(car);
  if (ped_object(driver_handle)!=driver) {release_controls(car);return;}
  const auto now=GetTickCount();
  std::lock_guard lock(input_lock);
  InputLease* slot=nullptr;
  for (auto& lease:input_leases) {
    if (lease.handle==car) {slot=&lease;break;}
    if (!slot && (!lease.handle || now-lease.at>300)) slot=&lease;
  }
  protected_drivers={hero,controlled};
  if (slot && sync::input_driver_allowed(driver,driver,hero,controlled)) {
    *slot={car,object,driver,driver_handle,now-source_age,state};++input_stats.armed;
  }
  if (now-post_report>=5000) {
    post_report=now;
    log::info("Vehicle inputs POST-AI: entries car {} bike {}; matched {} {}; writes {} {}; arms {}; expired {} generation {} driver {} protected {} failures {} / window",
      input_stats.entries[0],input_stats.entries[1],input_stats.matches[0],input_stats.matches[1],
      input_stats.writes[0],input_stats.writes[1],input_stats.armed,input_stats.expired,input_stats.generation,
      input_stats.driver,input_stats.protected_driver,input_stats.failures);
    input_stats={};
  }
}
} // namespace
void release_controls(n::Vehicle car) {
  std::lock_guard lock(input_lock);
  for (auto& lease:input_leases) if (lease.handle==car) lease={};
}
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
  if (controls_supported() && road_vehicle(car)) {
    std::array<float,5> input{};
    sync::VehicleControls c;
    if (copy_field(object+0x1078,input.data(),sizeof(input)) && copy_field(object+0x1090,&c.gear,sizeof(c.gear))) {
      c.flags=sync::VehicleControls::kValid | ((flags&0x80) ? sync::VehicleControls::kHandbrake : 0);
      c.gas=input[0]; c.brake=input[1]; c.steer=input[4];
      if (c.valid()) result.controls=c;
    }
  }
  return result;
}
void apply(n::Vehicle car, std::uint8_t state) {
  if (state < 1 || state > 2 || !car || !n::DoesVehicleExist(car)) return;
  const auto local = n::GetPlayerChar(n::GetPlayerId());
  if (local && n::GetDriverOfCar(car) == local) return;
  // Ignition reconciliation needs ONE flag, not a full telemetry capture with
  // model classification, gear, RPM and pedal reads for every replica/frame.
  if (!supported()) return;
  const auto object=reinterpret_cast<std::uintptr_t>(vehicle_object(car));
  std::uint8_t flags=0;
  if (object && copy_field(object+0xF14,&flags,sizeof(flags)) && ((flags&0x18) ? 2 : 1)!=state)
    n::SetCarEngineOn(car,state==2,true);
}
void apply_controls(n::Vehicle car,const Snapshot& snapshot,n::Ped controlled,std::uint32_t source_age) {
  if (source_age>300) {release_controls(car);return;}
  // Capture stand-ins are as real as the native hero. Check BEFORE ignition too.
  if (controlled && car && n::DoesVehicleExist(car) && n::GetDriverOfCar(car)==controlled) {release_controls(car);return;}
  apply(car,snapshot.state);
  const auto& c=snapshot.controls;
  bool bike=false;
  if (!c.available() || !c.valid() || !std::isfinite(snapshot.rpm) || snapshot.rpm<0 || snapshot.rpm>2 ||
      !controls_supported() || !car || !n::DoesVehicleExist(car) || !road_vehicle(car,&bike)) return;
  const auto local=n::GetPlayerChar(n::GetPlayerId());
  if (local && n::GetDriverOfCar(car)==local) {release_controls(car);return;}
  const auto hero=ped_object(local),body=ped_object(controlled);
  if ((local && !hero) || (controlled && !body)) {release_controls(car);return;}
  const auto object=reinterpret_cast<std::uintptr_t>(vehicle_object(car));
  if (!object) return;
  std::uintptr_t driver=0;
  if (!copy_field(object+0xF50,&driver,sizeof(driver)) || ped_object(n::GetDriverOfCar(car))!=driver ||
      !sync::input_driver_allowed(driver,driver,hero,body)) {release_controls(car);return;}
  arm_inputs(car,object,snapshot,hero,body,source_age);
  // Script-stage fallback plus restoration AFTER the OUTER native AI dispatch.
  if (!write_inputs(object,snapshot,bike)) {
    static bool warned=false;
    if (!warned) { warned=true; log::warn("Vehicle inputs: transient control write failed"); }
  }
}
} // namespace ivc::vehicle_engine
