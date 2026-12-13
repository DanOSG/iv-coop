#include "sync/wanted_sync.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/log.h"

namespace ivc::wanted_sync {
namespace {
namespace n = natives;

constexpr float kShareRange = 40.0f; // m: close enough to be in it together
constexpr DWORD kShotWindowMs = 5000; // firing this recently counts as joining in
constexpr std::uint32_t kIsCharShooting = 0x324D1594, kAlterWantedLevel = 0x60C80EC9,
                        kApplyWantedLevelChangeNow = 0x705A6ED9; // FusionFix natives.ixx

DWORD g_last_shot = 0;

} // namespace

void tick(const std::vector<Partner>& partners) {
  const n::Player player = n::GetPlayerId();
  const n::Ped me = n::GetPlayerChar(player);
  if (!me || !n::DoesCharExist(me) || n::IsCharDead(me)) return;
  const DWORD now = GetTickCount();
  if (n::invoke<bool>(kIsCharShooting, me)) g_last_shot = now;
  const bool shot = g_last_shot && now - g_last_shot < kShotWindowMs;
  const n::Vehicle my_car = n::IsCharInAnyCar(me) ? n::StoreCarCharIsInNoSave(me) : 0;
  const n::Vector3 at = n::GetCharCoordinates(me);
  const std::uint32_t mine = n::StoreWantedLevel(player);

  std::uint8_t join = 0; // the highest level we join in on
  const Partner* from = nullptr;
  for (const Partner& p : partners) {
    if (p.hostile || p.wanted <= mine || p.wanted <= join || !p.ped || !n::DoesCharExist(p.ped)) continue;
    const n::Vector3 b = n::GetCharCoordinates(p.ped);
    if (std::hypot(at.x - b.x, at.y - b.y, at.z - b.z) > kShareRange) continue;
    const bool same_car = my_car && n::IsCharInAnyCar(p.ped) && n::StoreCarCharIsInNoSave(p.ped) == my_car;
    if (!shot && !same_car) continue;
    join = std::min<std::uint8_t>(p.wanted, 6), from = &p;
  }
  if (!join) return;
  n::invoke(kAlterWantedLevel, player, static_cast<std::uint32_t>(join));
  n::invoke(kApplyWantedLevelChangeNow, player);
  log::info("Wanted: now {} star(s), in it with player #{} ({})", join, from->id,
            shot ? "fired near them" : "riding with them");
}

} // namespace ivc::wanted_sync
