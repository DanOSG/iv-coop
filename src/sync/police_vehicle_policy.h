#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ivc::sync::police_vehicle {
constexpr std::uint32_t model_hash(std::string_view text) {
  std::uint32_t h=0;
  for (const char c:text) {h+=static_cast<unsigned char>(c);h+=h<<10;h^=h>>6;}
  h+=h<<3;h^=h>>11;h+=h<<15;return h;
}
inline bool stock_model(std::uint32_t hash) {
  static constexpr std::array models{model_hash("police"),model_hash("police2"),model_hash("police3"),
    model_hash("police4"),model_hash("policeb"),model_hash("polpatriot"),model_hash("noose"),
    model_hash("fbi"),model_hash("nstockade"),model_hash("pstockade"),model_hash("apc")};
  return std::find(models.begin(),models.end(),hash)!=models.end();
}
// Single classifier for discovery AND entity metadata. The native police
// predicate takes a PED, never a vehicle handle (DP15 host crash BA88A1).
// Injectable adapter keeps handle routing regression-testable without the game.
template<class Api> bool classify_road_vehicle(Api& api,std::int32_t car,std::uint32_t model) {
  if (!car || !api.vehicle_exists(car) || !api.road_model(model)) return false;
  if (stock_model(model)) return true;
  const auto driver=api.driver(car);
  if (!driver || !api.ped_exists(driver)) return false;
  return api.ped_type(driver)==6 || api.in_police_vehicle(driver);
}
// Close, active police cars keep the EXISTING realtime cadence/jitter buffer.
// Hysteresis avoids repeatedly freezing/unfreezing a pursuit at a distance edge.
inline bool priority(bool police,bool siren,float vx,float vy,float vz,float distance,bool previous) {
  if (!police || !std::isfinite(distance) || distance>(previous?400.0f:350.0f)) return false;
  const float speed2=vx*vx+vy*vy+vz*vz;
  return siren || (std::isfinite(speed2) && speed2>(previous?0.25f:1.0f));
}
struct Motion {std::array<float,3> position,velocity;};
inline std::optional<Motion> curve(const std::array<float,3>& a,const std::array<float,3>& b,
    std::array<float,3> va,std::array<float,3> vb,float span,float k) {
  if (!std::isfinite(span) || span<=0 || span>0.25f || !std::isfinite(k) || k<0 || k>1) return {};
  for (unsigned i=0;i<3;++i)
    if (!std::isfinite(a[i]) || !std::isfinite(b[i]) || !std::isfinite(va[i]) || !std::isfinite(vb[i])) return {};
  const auto length=[](const auto& v){return std::hypot(v[0],v[1],v[2]);};
  const std::array delta{b[0]-a[0],b[1]-a[1],b[2]-a[2]};
  const float chord=length(delta), sa=length(va), sb=length(vb);
  // Don't invent a fast curve through a pause, teleport, long gap or corrupt tangent.
  if (chord<0.01f || chord/span>std::max(10.0f,2*std::max(sa,sb)+1)) return {};
  const float cap=(chord+0.3f)/span;
  if (sa>cap) for (auto& v:va) v*=cap/sa;
  if (sb>cap) for (auto& v:vb) v*=cap/sb;
  const float k2=k*k,k3=k2*k;
  Motion out{};
  for (unsigned i=0;i<3;++i) {
    out.position[i]=a[i]+(-2*k3+3*k2)*delta[i]+(k3-2*k2+k)*span*va[i]+(k3-k2)*span*vb[i];
    out.velocity[i]=(-6*k2+6*k)*delta[i]/span+(3*k2-4*k+1)*va[i]+(3*k2-2*k)*vb[i];
    if (!std::isfinite(out.position[i]) || !std::isfinite(out.velocity[i])) return {};
  }
  return out;
}
}
