#pragma once
#include <cmath>
#include <cstdint>
namespace ivc::sync {
struct VehicleControls {
  static constexpr std::uint8_t kValid=1,kHandbrake=2;
  std::uint8_t flags=0;
  float gas=0,brake=0,steer=0; // signed throttle, brake fraction, actual wheel angle
  std::int16_t gear=0;
  bool available() const { return (flags&kValid)!=0; }
  bool valid() const {
    return !(flags & ~(kValid|kHandbrake)) && (available() || !flags) &&
      std::isfinite(gas) && gas>=-1.0f && gas<=1.0f &&
      std::isfinite(brake) && brake>=0 && brake<=1.0f &&
      std::isfinite(steer) && std::fabs(steer)<=1.8f && gear>=-1 && gear<=16;
  }
  static VehicleControls lerp(const VehicleControls& a,const VehicleControls& b,float k) {
    auto out=b;
    if (a.available() && b.available()) {
      out.gas=a.gas+(b.gas-a.gas)*k;
      out.brake=a.brake+(b.brake-a.brake)*k;
      out.steer=a.steer+(b.steer-a.steer)*k;
    }
    return out;
  }
};
} // namespace ivc::sync
