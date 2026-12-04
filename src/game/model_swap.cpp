#include "game/model_swap.h"

#include <windows.h>

#include <MinHook.h>

#include <cmath>
#include <utility>
#include <vector>

#include "core/log.h"

namespace ivc::model_swap {
namespace {
namespace n = natives;

constexpr DWORD kQuietMs = 400; // the player must not have jumped for this long before a swap, nor be moved after one
constexpr float kJumpM = 1.5f;  // moved this far in one frame: teleported

std::uint32_t g_pending = 0; // a swap to this model is waiting for the player to settle
DWORD g_swapped_at = 0;
DWORD g_jumped_at = 0;
n::Vector3 g_last_pos{};
bool g_have_pos = false;

// CCutsceneObject's add-to-draw-list (vtable slot 35; thiscall, 4 args, returns 0): with draw state +0x314 == 0 it
// builds the object's command (0xC645A0, which copies the render data at +0x310 unless 0xC66160 says to use its
// other, 0x3B0-byte command) and then a second one (0xC64740). CPed's is 0x9E2E30; the copy guard below covers both.
constexpr std::uintptr_t kFnAddPedToDrawList = 0xC64520, kFnUsesOtherCommand = 0xC66160;
constexpr std::uintptr_t kOffRenderData = 0x310, kOffDrawState = 0x314;

template <class T> T at_static(std::uintptr_t va) {
  return reinterpret_cast<T>(va - 0x400000 + reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
}

using AddPedFn = int(__thiscall*)(void*, void*, void*, void*, void*);
AddPedFn g_add_ped_orig = nullptr;
volatile LONG g_unbuilt = 0, g_null_copies = 0;

// Main thread, while the frame's draw list is built.
int __fastcall add_ped_detour(void* ped, void* /*edx*/, void* a, void* b, void* c, void* d) {
  if (!ped) return 0;
  const auto field = [ped](std::uintptr_t off) { return *reinterpret_cast<std::uintptr_t*>(static_cast<char*>(ped) + off); };
  if (field(kOffDrawState) == 0 && !field(kOffRenderData) && !at_static<bool(__thiscall*)(void*)>(kFnUsesOtherCommand)(ped)) {
    InterlockedIncrement(&g_unbuilt); // its command would copy from null; drawn from the next frame
    return 0;
  }
  return g_add_ped_orig(ped, a, b, c, d);
}

// The draw list's "allocate and copy" (cdecl: src, size, out; 0x8DC9E0), which the draw commands use to snapshot an
// entity's render data (0x370 bytes for a ped, from 0x8DB083). Given a null source it copied from null at 0xDF969A /
// 0xDF9BC0: a joiner's game crashed the moment a story cutscene started (issue #1: Rom3_a, from CPed's 0x9E2E30).
// A null source copies zeros instead, so that entity just isn't drawn properly for a frame.
constexpr std::uintptr_t kFnDrawListCopy = 0x8DC9E0;
using CopyFn = void*(__cdecl*)(const void*, std::uint32_t, void*);
CopyFn g_copy_orig = nullptr;
alignas(16) const std::uint8_t g_zeros[0x1000] = {};

void* __cdecl draw_list_copy_detour(const void* src, std::uint32_t size, void* out) {
  if (!src && size && size <= sizeof(g_zeros)) {
    InterlockedIncrement(&g_null_copies);
    src = g_zeros;
  }
  return g_copy_orig(src, size, out);
}

// The render thread's "call object->vfunc 0x1C(param)" draw command (VA 0x8DDE30, vtable 0xE81D80, queued each frame
// by 0x8F82E0 from the list at 0x19F2488 that 0x6A1A60 fills, e.g. for rage::crCreatureComponentBlendShapes): one
// naming a freed object has a stale vtable (seen: 0x437F0000, a float). Skip such a call.
constexpr std::uintptr_t kFnRenderCallbackDc = 0x8DDE30;
using DcFn = void(__thiscall*)(void*);
DcFn g_dc_orig = nullptr;
volatile LONG g_stale = 0;
std::uintptr_t g_image_lo = 0, g_image_hi = 0;

bool in_image(std::uintptr_t p) { return p >= g_image_lo && p < g_image_hi; }

void __fastcall render_callback_detour(void* dc, void* /*edx*/) {
  __try {
    const auto obj = *reinterpret_cast<std::uintptr_t*>(static_cast<char*>(dc) + 8);
    const auto vt = obj ? *reinterpret_cast<std::uintptr_t*>(obj) : 0;
    if (!in_image(vt) || !in_image(*reinterpret_cast<std::uintptr_t*>(vt + 0x1C))) {
      InterlockedIncrement(&g_stale);
      return;
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    InterlockedIncrement(&g_stale);
    return;
  }
  g_dc_orig(dc);
}

void hook(std::uintptr_t va, void* detour, void** orig, const char* what) {
  void* target = at_static<void*>(va);
  if (MH_CreateHook(target, detour, orig) != MH_OK || MH_EnableHook(target) != MH_OK)
    log::error("Model swap: could not guard {}", what);
}

} // namespace

void install() {
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  g_image_lo = base, g_image_hi = base + nt->OptionalHeader.SizeOfImage;
  hook(kFnRenderCallbackDc, reinterpret_cast<void*>(&render_callback_detour), reinterpret_cast<void**>(&g_dc_orig),
       "the render callbacks");
  hook(kFnAddPedToDrawList, reinterpret_cast<void*>(&add_ped_detour), reinterpret_cast<void**>(&g_add_ped_orig),
       "the cutscene object draw list");
  hook(kFnDrawListCopy, reinterpret_cast<void*>(&draw_list_copy_detour), reinterpret_cast<void**>(&g_copy_orig),
       "the draw list copies");
}

namespace {
// What the player carries, kept across a model change: CHANGE_PLAYER_MODEL builds a new ped, which starts with nothing
// and full health. Weapon ids go up to the episodes' (TLAD/TBoGT add theirs after IV's 1-20).
constexpr std::uint32_t kHasCharGotWeapon = 0x11F759DE, kMaxWeaponId = 60;
struct Loadout {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> weapons; // id, ammo
  std::uint32_t current = 0, health = 0, armour = 0;
};

Loadout read_loadout(n::Ped ped) {
  Loadout l;
  for (std::uint32_t w = 1; w <= kMaxWeaponId; ++w)
    if (n::invoke<bool>(kHasCharGotWeapon, ped, w)) l.weapons.push_back({w, n::GetAmmoInCharWeapon(ped, w)});
  l.current = n::GetCurrentCharWeapon(ped);
  l.health = n::GetCharHealth(ped), l.armour = n::GetCharArmour(ped);
  return l;
}

void restore_loadout(n::Ped ped, const Loadout& l) {
  for (const auto& [w, ammo] : l.weapons) {
    if (!n::invoke<bool>(kHasCharGotWeapon, ped, w)) n::GiveWeaponToChar(ped, w, ammo);
    else n::SetCharAmmo(ped, w, ammo);
  }
  if (l.current) n::SetCurrentCharWeapon(ped, l.current);
  if (l.health) n::SetCharHealth(ped, l.health);
  if (const std::uint32_t a = n::GetCharArmour(ped); l.armour > a) n::AddArmourToChar(ped, l.armour - a);
}
} // namespace

bool change_player_model(n::Player player, std::uint32_t model) {
  const n::Ped ped = n::GetPlayerChar(player);
  if (!ped || !n::DoesCharExist(ped)) return false;
  g_pending = model;
  if (GetTickCount() - g_jumped_at < kQuietMs) return false; // let a teleport settle first
  // The player stays visible: hiding it first left TBoGT's facial blend shapes of the old ped registered (see the header).
  const Loadout loadout = read_loadout(ped);
  n::ChangePlayerModel(player, model);
  g_pending = 0, g_swapped_at = GetTickCount();
  if (const n::Ped swapped = n::GetPlayerChar(player); swapped && n::DoesCharExist(swapped)) {
    restore_loadout(swapped, loadout);
    log::info("Model swap: now 0x{:08X}; kept {} weapon(s), health {}, armour {}", model, loadout.weapons.size(),
              loadout.health, loadout.armour);
  }
  return true;
}

bool busy() { return g_pending || (g_swapped_at && GetTickCount() - g_swapped_at < kQuietMs); }

void tick() {
  if (const n::Ped me = n::GetPlayerChar(n::GetPlayerId()); me && n::DoesCharExist(me)) {
    const n::Vector3 p = n::GetCharCoordinates(me);
    if (g_have_pos && std::fabs(p.x - g_last_pos.x) + std::fabs(p.y - g_last_pos.y) + std::fabs(p.z - g_last_pos.z) > kJumpM)
      g_jumped_at = GetTickCount();
    g_last_pos = p, g_have_pos = true;
  }
  static DWORD s_logged = 0;
  if ((g_stale || g_unbuilt || g_null_copies) && GetTickCount() - s_logged > 5000) {
    s_logged = GetTickCount();
    log::warn("Draw guards: skipped {} stale render callback(s) and {} unbuilt cutscene object draw(s); {} null render "
              "data cop(ies) zeroed",
              InterlockedExchange(&g_stale, 0), InterlockedExchange(&g_unbuilt, 0), InterlockedExchange(&g_null_copies, 0));
  }
}

} // namespace ivc::model_swap
