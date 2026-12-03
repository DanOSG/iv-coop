#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include "net/protocol.h"
namespace ivc::sync {
// Binary native outcomes only. This is NOT a crack percentage/decal geometry.
struct VehicleSurface {
  std::uint8_t siren=0,taxi=0,tyres=0,windows=0,doors=0;
  bool operator==(const VehicleSurface&) const=default;
  bool valid() const { return siren<=1 && taxi<=1 && !(tyres&~0x33u) && !(windows&~0x0Fu) && !(doors&~0x3Fu); }
  VehicleSurface broken_since(const VehicleSurface& before) const {
    return {0,0,static_cast<std::uint8_t>(tyres&~before.tyres),
      static_cast<std::uint8_t>(windows&~before.windows),static_cast<std::uint8_t>(doors&~before.doors)};
  }
  bool damage() const { return tyres || windows || doors; }
  void merge_damage(const VehicleSurface& s) { tyres|=s.tyres;windows|=s.windows;doors|=s.doors; }
};
struct VehicleSurfaceMessage {
  static constexpr std::uint8_t kType=55,kState=1,kDamage=3;
  std::uint8_t kind=kState,owner=0;
  std::uint32_t id=0,epoch=0,serial=0,time_ms=0,repair=0;
  VehicleSurface surface;
};
inline std::vector<std::uint8_t> encode_surface(const VehicleSurfaceMessage& m) {
  net::Writer w;
  w.put(VehicleSurfaceMessage::kType).put(std::uint8_t{0}).put(m.kind).put(m.id)
    .put(m.epoch).put(m.owner).put(m.serial).put(m.time_ms).put(m.repair).put(m.surface.siren).put(m.surface.taxi)
    .put(m.surface.tyres).put(m.surface.windows).put(m.surface.doors);
  return std::move(w.data());
}
inline std::optional<VehicleSurfaceMessage> decode_surface(std::span<const std::uint8_t> data) {
  net::Reader r(data);VehicleSurfaceMessage m;std::uint8_t type=0,sender=0;
  r.get(type),r.get(sender),r.get(m.kind),r.get(m.id),r.get(m.epoch),r.get(m.owner),r.get(m.serial),r.get(m.time_ms),r.get(m.repair);
  r.get(m.surface.siren),r.get(m.surface.taxi),r.get(m.surface.tyres),r.get(m.surface.windows),r.get(m.surface.doors);
  if (!r.ok() || r.remaining() || type!=m.kType || sender>=net::kMaxPlayers ||
      (m.kind!=m.kState && m.kind!=m.kDamage) || !m.id || !m.epoch || !m.serial ||
      m.owner>=net::kMaxPlayers || !m.surface.valid() ||
      (m.kind==m.kDamage && (m.surface.siren || m.surface.taxi || !m.surface.damage()))) return {};
  return m;
}
inline bool surface_authorized(const VehicleSurfaceMessage& m,std::uint8_t from,
    std::uint8_t current_owner,std::uint32_t current_epoch,bool connected) {
  if (!connected || from>=net::kMaxPlayers || m.owner!=current_owner || m.epoch!=current_epoch) return false;
  // Host may replay a cached CURRENT owner's state to a late joiner.
  if (m.kind==m.kState) return from==current_owner || from==net::kHostId;
  return m.kind==m.kDamage && from!=current_owner; // owner commits/rebroadcasts
}
} // namespace ivc::sync
