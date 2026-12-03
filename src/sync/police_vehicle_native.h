#pragma once
#include "game/natives.h"
#include "sync/police_vehicle_policy.h"
namespace ivc::sync {
struct PoliceVehicleNativeApi {
  bool vehicle_exists(natives::Vehicle car) {return natives::DoesVehicleExist(car);}
  bool road_model(std::uint32_t model) {
    return natives::invoke<bool>(0x6EA92FD5,model) || natives::invoke<bool>(0x57F46B33,model);
  }
  natives::Ped driver(natives::Vehicle car) {return natives::GetDriverOfCar(car);}
  bool ped_exists(natives::Ped ped) {return natives::DoesCharExist(ped);}
  std::uint32_t ped_type(natives::Ped ped) {std::uint32_t type=0;natives::invoke(0x18F477E1,ped,&type);return type;}
  bool in_police_vehicle(natives::Ped ped) {
    return natives::invoke<bool>(0x4414660B /* IS_CHAR_IN_ANY_POLICE_VEHICLE: PED argument */,ped);
  }
};
inline bool police_road_vehicle(natives::Vehicle car,std::uint32_t model) {
  PoliceVehicleNativeApi api;
  return police_vehicle::classify_road_vehicle(api,car,model);
}
}
