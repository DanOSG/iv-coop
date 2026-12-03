#include "game/weapon_probe.h"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include "core/game_version.h"
#include "core/log.h"
#include "sync/shot_policy.h"
namespace ivc::weapon_probe {
namespace {
using Vec = natives::Vector3;
std::atomic<void*> g_owner{nullptr}, g_native_owner{nullptr};
std::mutex g_lock;
Snapshot g_sample;
struct Replica { natives::Ped handle=0; void* actor=nullptr; Vec target{}; sync::VisualShotBudget budget{}; };
std::array<Replica,256> g_replicas{};
using Fire = bool(__thiscall*)(void*,void*,const void*,const void*,const void*,
    std::uint32_t,std::uint32_t,std::uint32_t,std::uint32_t,float);
Fire g_original = nullptr;
std::uintptr_t base() { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
bool copy(const void* from, void* to, SIZE_T size) {
  SIZE_T n = 0;
  return from && ReadProcessMemory(GetCurrentProcess(),from,to,size,&n) && n==size;
}
bool finite(const Vec& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
      std::fabs(v.x)<100000 && std::fabs(v.y)<100000 && std::fabs(v.z)<100000;
}
bool read_ray(const void* matrix, const void* origin, const void* target, Vec& a, Vec& b) {
  const auto m = reinterpret_cast<std::uintptr_t>(matrix);
  if (!copy(origin ? origin : reinterpret_cast<void*>(m+0x30), &a, sizeof(a)) || !finite(a)) return false;
  if (target) {
    if (!copy(target,&b,sizeof(b))) return false;
  } else {
    // Native B5FF03 uses this actual muzzle-frame forward vector when no target
    // is supplied. Preserve the direction; 1000m is NOT a claimed hit position.
    Vec forward;
    if (!matrix || !copy(reinterpret_cast<void*>(m+0x10),&forward,sizeof(forward)) || !finite(forward)) return false;
    b = {a.x+forward.x*1000, a.y+forward.y*1000, a.z+forward.z*1000};
  }
  return finite(b) && std::hypot(b.x-a.x,b.y-a.y,b.z-a.z)>0.01f;
}
bool __fastcall fire(void* weapon,void*,void* ped,const void* matrix,const void* origin,const void* target,
    std::uint32_t a,std::uint32_t b,std::uint32_t c,std::uint32_t d,float e) {
  alignas(16) float directed[4]{};
  {
    std::lock_guard lock(g_lock);
    // A real local shot NEVER consumes a replica budget, even after pool reuse.
    const bool local = ped && (ped==g_owner.load(std::memory_order_acquire) ||
        ped==g_native_owner.load(std::memory_order_acquire));
    for (auto& r : g_replicas) if (r.actor && r.actor==ped) {
      if (local) {
        r=Replica{};
        log::warn("Weapon probe: stale replica registration cleared; LOCAL shot allowed");
        continue;
      }
      if (!r.budget.take(GetTickCount())) return false; // no extra AI-generated replica bullets/damage
      directed[0]=r.target.x, directed[1]=r.target.y, directed[2]=r.target.z;
      target=directed; // source aim, not independently chosen local AI target
      break;
    }
  }
  const bool ours = ped && ped==g_owner.load(std::memory_order_acquire);
  Vec from{},to{};
  const bool ray = ours && read_ray(matrix,origin,target,from,to);
  const bool emitted = g_original(weapon,ped,matrix,origin,target,a,b,c,d,e);
  // Consume attempts even on a false return: some native branches produce a
  // visual effect and still return false. Refunding could create extra shots.
  if (ours && emitted) {
    std::lock_guard lock(g_lock);
    if (ped==g_owner.load(std::memory_order_acquire)) {
      ++g_sample.shots;
      g_sample.last_shot_ms=GetTickCount();
      g_sample.ray = ray;
      if (ray) g_sample.origin=from, g_sample.target=to;
    }
  }
  return emitted;
}
bool install() {
  static const bool ok = [] {
    if (query_game_version()!=kSupportedVersion) return false;
    constexpr std::array<std::uint8_t,20> expected{
        0x55,0x8B,0xEC,0x83,0xE4,0xF0,0x83,0xEC,0x68,0x56,
        0x8B,0xF1,0x57,0xFF,0x76,0x18,0x89,0x74,0x24,0x50};
    std::array<std::uint8_t,20> bytes{};
    auto* entry = reinterpret_cast<void*>(base()+0x75FE20); // static B5FE20; ret24, bool in AL
    if (!copy(entry,bytes.data(),bytes.size()) || bytes!=expected) {
      log::warn("Weapon probe: CE fire signature unavailable; using ammo/camera fallback");
      return false;
    }
    if (MH_CreateHook(entry,reinterpret_cast<void*>(&fire),reinterpret_cast<void**>(&g_original))!=MH_OK ||
        MH_EnableHook(entry)!=MH_OK) {
      log::warn("Weapon probe: hook unavailable; using ammo/camera fallback");
      return false;
    }
    log::info("Weapon probe: CE source-shot observer / bounded replica drive-by filter installed");
    return true;
  }();
  return ok;
}
void* object(natives::Ped ped) {
  __try {
    auto* pool = *reinterpret_cast<void**>(base()+0x14B6F1C);
    using At = void*(__thiscall*)(void*,std::uint32_t);
    return pool ? reinterpret_cast<At>(base()+0x99D20)(pool,ped) : nullptr;
  } __except(EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
} // namespace
Snapshot watch(natives::Ped ped) {
  const bool available = ped && install();
  void* owner = available ? object(ped) : nullptr;
  const auto native_hero=ped ? natives::GetPlayerChar(natives::GetPlayerId()) : 0;
  g_native_owner.store(available && native_hero ? object(native_hero) : nullptr,std::memory_order_release);
  std::lock_guard lock(g_lock);
  const auto previous = g_owner.exchange(owner,std::memory_order_acq_rel);
  if (previous!=owner) g_sample.ray=false;
  auto result = g_sample;
  result.available=available && owner;
  return result;
}
bool recent_source_shot(std::uint32_t max_age_ms) {
  std::lock_guard lock(g_lock);
  return g_sample.last_shot_ms && GetTickCount()-g_sample.last_shot_ms<=max_age_ms;
}
bool queue_replica(natives::Ped ped, const Vec& target, std::uint16_t shots) {
  if (!ped || !finite(target) || !install()) return false;
  auto* actor=object(ped);
  if (!actor || actor==g_owner.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(g_lock);
  Replica* slot=nullptr;
  for (auto& r : g_replicas) {
    if (r.handle==ped) { slot=&r; break; }
    if (!r.actor && !slot) slot=&r;
  }
  if (!slot) return false;
  if (slot->actor!=actor || slot->handle!=ped) *slot=Replica{ped,actor};
  slot->target=target;
  slot->budget.queue(shots,GetTickCount());
  return true;
}
void discard_replica_shots(natives::Ped ped) {
  std::lock_guard lock(g_lock);
  for (auto& r : g_replicas) if (r.handle==ped) r.budget.discard();
}
void clear_replica(natives::Ped ped) {
  std::lock_guard lock(g_lock);
  for (auto& r : g_replicas) if (r.handle==ped) r=Replica{};
}
} // namespace ivc::weapon_probe
