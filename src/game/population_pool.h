#pragma once
// CE 1.2.0.59 only, read-only pools. Enumeration must NOT mint script references.
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>
#include "core/game_version.h"
#include "core/log.h"
#include "game/natives.h"

namespace ivc::population {
inline bool read(const void* from, void* to, std::size_t count) {
  SIZE_T copied = 0;
  return ReadProcessMemory(GetCurrentProcess(),from,to,count,&copied) && copied==count;
}
enum class Kind { Ped, Vehicle, RenderNode };
struct Binding { std::uintptr_t pool_global=0,get_ref=0; };
inline Binding binding(Kind kind) {
  static const auto make = [](Kind k) {
    Binding b;
    if (!(query_game_version()==kSupportedVersion)) return b;
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // Ped: BA8324 pool load, BCAB41 GetRef. Vehicle: BCA080 pool load,
    // BC98BF GetRef in CREATE_CAR. All verified offline in the supported EXE.
    const auto load_rva=k==Kind::Ped ? 0x7A8324u : k==Kind::Vehicle ? 0x7CA080u : 0x6E2470u;
    const auto call_rva=k==Kind::Ped ? 0x7CAB41u : k==Kind::Vehicle ? 0x7C98BFu : 0x6E2476u;
    const auto global_rva=k==Kind::Ped ? 0x14B6F1Cu : k==Kind::Vehicle ? 0xEE22A4u : 0xEB4164u;
    const auto expected_fn=k==Kind::RenderNode ? 0x99940u : 0xB7020u;
    std::uint8_t load[6]{},call[5]{};
    if (!read(reinterpret_cast<void*>(base+load_rva),load,sizeof(load)) ||
        !read(reinterpret_cast<void*>(base+call_rva),call,sizeof(call)) ||
        load[0]!=0x8B || load[1]!=0x0D || call[0]!=0xE8) {
      log::warn("Population {} pool: instruction check failed",k==Kind::Ped ? "ped" : k==Kind::Vehicle ? "vehicle" : "render-node");
      return b;
    }
    std::uint32_t global=0; std::int32_t displacement=0;
    std::memcpy(&global,load+2,4); std::memcpy(&displacement,call+1,4);
    const auto fn=base+call_rva+5+displacement;
    if (global!=base+global_rva || fn!=base+expected_fn) {
      log::warn("Population {} pool: target check failed",k==Kind::Ped ? "ped" : k==Kind::Vehicle ? "vehicle" : "render-node");
      return b;
    }
    if (k!=Kind::RenderNode) {
      std::uint8_t at_call[5]{}; std::int32_t at_disp=0;
      if (!read(reinterpret_cast<void*>(base+0x7CAB2A),at_call,5) || at_call[0]!=0xE8) return b;
      std::memcpy(&at_disp,at_call+1,4);
      if (base+0x7CAB2A+5+at_disp!=base+0x99D20) return b;
    }
    b.pool_global=global; b.get_ref=fn;
    log::info("Population {} pool: verified CE enumeration",k==Kind::Ped ? "ped" : k==Kind::Vehicle ? "vehicle" : "render-node");
    return b;
  };
  static const Binding ped=make(Kind::Ped),vehicle=make(Kind::Vehicle),render=make(Kind::RenderNode);
  return kind==Kind::Ped ? ped : kind==Kind::Vehicle ? vehicle : render;
}
struct Snapshot {
  bool valid=false;
  std::uint32_t capacity=0,free_slots=0;
  std::vector<natives::Handle> handles;
};
inline Snapshot snapshot(Kind kind,bool handles=true) {
  Snapshot out;
  const auto b=binding(kind);
  if (!b.pool_global) return out;
  // Generic header verified in constructor C6C5F0: +0 data, +4 flags, +8
  // capacity, +C stride; flag0x80 means free. Render initializer9DE28E passes
  // stride8/capacity80000. No CPed/CVehicle fields or guessed references.
  struct Header { std::uintptr_t data,flags; std::uint32_t count,stride; } h{};
  static_assert(sizeof(Header)==16);
  std::uintptr_t pool=0;
  if (!read(reinterpret_cast<void*>(b.pool_global),&pool,sizeof(pool)) || !pool ||
      !read(reinterpret_cast<void*>(pool),&h,sizeof(h)) || !h.data || !h.flags ||
      !h.count || h.count>(kind==Kind::RenderNode ? 262144u : 4096u) || (kind==Kind::RenderNode ? h.stride!=8 : h.stride<0x100) || h.stride>0x10000 ||
      static_cast<std::uint64_t>(h.data)+static_cast<std::uint64_t>(h.count)*h.stride>0xFFFFFFFFull) return out;
  std::vector<std::uint8_t> flags(h.count);
  if (!read(reinterpret_cast<void*>(h.flags),flags.data(),flags.size())) return out;
  out.valid=true; out.capacity=h.count;
  // Resolve the CURRENT generation from the read-only flag table. Do not call
  // the native script-reference creation path once per actor per scan.
  using GetAt=void*(__thiscall*)(void*,std::uint32_t);
  const auto get_at=reinterpret_cast<GetAt>(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))+0x99D20);
  for (std::uint32_t i=0;i<h.count;++i) {
    if (flags[i]&0x80) { ++out.free_slots; continue; }
    if (!handles || kind==Kind::RenderNode) continue; // allocator is NOT a GetRef function
    const auto ref=static_cast<natives::Handle>((i<<8)|flags[i]);
    // Fail closed on a layout/generation mismatch. Never bind a new entity to
    // an old handle merely because a recycled pool address/model matches.
    if (ref && get_at(reinterpret_cast<void*>(pool),ref)==reinterpret_cast<void*>(h.data+i*h.stride) &&
        (kind==Kind::Ped ? natives::DoesCharExist(ref) : natives::DoesVehicleExist(ref))) out.handles.push_back(ref);
  }
  if (handles && kind!=Kind::RenderNode && !out.handles.empty()) {
    static bool announced[2]{};
    const auto index=kind==Kind::Ped ? 0 : 1;
    if (!announced[index]) {
      announced[index]=true;
      log::info("Population {} pool: read-only generation refs validated by GetAt ({} handles)",index==0 ? "ped" : "vehicle",out.handles.size());
    }
  }
  return out;
}
inline std::vector<natives::Ped> peds() { return snapshot(Kind::Ped).handles; }
inline std::vector<natives::Vehicle> vehicles() { return snapshot(Kind::Vehicle).handles; }
inline std::optional<std::uint32_t> free_slots(Kind kind) {
  const auto s=snapshot(kind,false);
  return s.valid ? std::optional<std::uint32_t>{s.free_slots} : std::nullopt;
}
} // namespace ivc::population
