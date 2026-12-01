#pragma once
namespace ivc::sync {
// Player-index natives describe the cinematic protagonist during a replay,
// whereas char natives describe the transmitted/controlled stand-in.
inline bool controlled_body_dead(bool body_dead,bool player_dead,bool standin) {
  return body_dead || (!standin && player_dead);
}
} // namespace ivc::sync
