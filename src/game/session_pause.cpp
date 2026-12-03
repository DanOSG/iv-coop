#include "game/session_pause.h"
#include "game/session_pause_policy.h"
#include <windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include "core/game_version.h"
#include "core/log.h"

namespace ivc::session_pause {
namespace {
using NetworkGame = bool(__cdecl*)();
NetworkGame g_native_network = nullptr;
std::atomic<bool> g_active{false};
FrontendTimerLease g_timer;
bool g_installed = false;

bool __cdecl menu_open_network() {
  const bool native = g_native_network();
  const bool was = g_timer.bypassed();
  const bool result = g_timer.open(native, g_active.load(std::memory_order_relaxed));
  if (!was && g_timer.bypassed()) log::info("Session menu: bypass native timer backup/pause (world stays live)");
  return result;
}
bool __cdecl menu_close_network() {
  const bool bypassed = g_timer.bypassed();
  const bool result = g_timer.close(g_native_network());
  if (bypassed) log::info("Session menu: bypass stale timer restore; menu closed");
  return result;
}

bool read(std::uintptr_t at, void* out, std::size_t count) {
  SIZE_T got = 0;
  return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(at), out, count, &got) && got == count;
}
struct Call {
  std::uintptr_t at = 0;
  std::array<std::uint8_t, 5> original{};
};
bool write_call(const Call& call, const std::array<std::uint8_t, 5>& bytes) {
  DWORD old = 0;
  auto* at = reinterpret_cast<void*>(call.at);
  if (!VirtualProtect(at, bytes.size(), PAGE_EXECUTE_READWRITE, &old)) return false;
  std::memcpy(at, bytes.data(), bytes.size());
  FlushInstructionCache(GetCurrentProcess(), at, bytes.size());
  DWORD unused = 0;
  if (!VirtualProtect(at, bytes.size(), old, &unused))
    log::error("Session menu: could not restore call-site page protection");
  return true; // bytes were installed; do not pretend an uninstalled/half-installed hook
}
std::array<std::uint8_t,5> redirect(const Call& call, std::uintptr_t destination) {
  std::array<std::uint8_t,5> bytes{0xE8,0,0,0,0};
  const auto displacement = static_cast<std::uint32_t>(destination - (call.at + 5));
  std::memcpy(bytes.data()+1, &displacement, sizeof(displacement));
  return bytes;
}
} // namespace

bool install() {
  if (g_installed) return true;
  if (!(query_game_version() == kSupportedVersion)) return false;
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto network = base + (0x47C2E0 - 0x400000);
  Call open{base + (0x8B940C - 0x400000)}, close{base + (0x8BF3C2 - 0x400000)};
  std::array<std::uint8_t, 10> a{}, b{};
  // Verified CE frontend open: CALL network; TEST AL,AL; JNE past timer
  // backup+user-pause. Close: CALL network; POP ESI; TEST AL,AL; JNE past
  // timer restore+user-unpause. The network getter itself is encrypted offline;
  // don't guess its prologue, detour it globally or fake a native network session.
  if (!read(open.at,a.data(),a.size()) || !read(close.at,b.data(),b.size()) ||
      a[0]!=0xE8 || a[5]!=0x84 || a[6]!=0xC0 || a[7]!=0x75 || a[8]!=0x1F ||
      b[0]!=0xE8 || b[5]!=0x5E || b[6]!=0x84 || b[7]!=0xC0 || b[8]!=0x75 || b[9]!=0x22) {
    log::error("Session menu: CE call-site fingerprint mismatch; no pause hooks installed");
    return false;
  }
  std::int32_t da=0, db=0;
  std::memcpy(&da,a.data()+1,4); std::memcpy(&db,b.data()+1,4);
  if (open.at+5+da != network || close.at+5+db != network) {
    log::error("Session menu: existing/unknown call target; refusing to overwrite");
    return false;
  }
  std::memcpy(open.original.data(),a.data(),5); std::memcpy(close.original.data(),b.data(),5);
  g_native_network = reinterpret_cast<NetworkGame>(network);
  // Install at startup, before session/UI execution. Pair is transactional: if
  // the second site fails, restore the first instead of leaving save/restore split.
  if (!write_call(open,redirect(open,reinterpret_cast<std::uintptr_t>(&menu_open_network)))) return false;
  if (!write_call(close,redirect(close,reinterpret_cast<std::uintptr_t>(&menu_close_network)))) {
    if (!write_call(open,open.original)) log::error("Session menu: rollback failed; restart game before use");
    return false;
  }
  g_installed = true;
  log::info("Session menu: verified CE frontend timer guards installed (two call sites only)");
  return true;
}
void set_active(bool active) { g_active.store(active && g_installed, std::memory_order_relaxed); }
} // namespace ivc::session_pause
