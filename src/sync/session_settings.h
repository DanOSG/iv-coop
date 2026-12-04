#pragma once
// Co-op session settings (phone: Multiplayer > Co-op Settings).
//
// The host's settings are the session's: the host (or a player before hosting) changes them in the
// phone menu, they're saved to iv-coop.ini [Session], and the host sends them to joiners every few
// seconds and on every change. Everything that depends on one reads current().

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

#include "net/session.h"

namespace ivc::session_settings {

enum class FriendlyFire : std::uint8_t {
  Off = 0,        // partners can't be locked on to and take no damage from each other
  On = 1,         // lock-on and damage
  DamageOnly = 2, // no lock-on, but shots and blows still hurt
};

struct Settings {
  FriendlyFire friendly_fire = FriendlyFire::DamageOnly; // the default: damage, no lock-on
  bool downed = true;         // downed/revive on missions (off: deaths are normal)
  bool shared_payouts = true; // joiners get the host's mission payouts
  bool radio_sync = true;
  bool world_sync = true;     // clock and weather follow the host
  bool partner_blips = true;
  bool scenes_watch = true;   // host's scripted-camera scenes: joiners see the host's camera (off: their own); they always keep control
  bool invasions = false;     // other groups may invade while the host is on a mission or has 3+ stars (M11)
  bool ambient_sync = false;  // city peds and traffic near several players are shared (off until proven in play)
  std::uint8_t ambient_level = 2; // with ambient_sync: how much is shared, 1 (Low) .. 4 (Max); see ambient_cars()
  bool operator==(const Settings&) const = default;
};

constexpr std::uint8_t kMsg = 44;

// The settings in force: the host's while joined, our own otherwise.
const Settings& current();
inline bool targeting_allowed() { return current().friendly_fire == FriendlyFire::On; }
inline bool damage_allowed() { return current().friendly_fire != FriendlyFire::Off; }
// Ambient sync's budget: shared cars (Low 8, Mid 12, High 20, Max 32), and peds (drivers included) four more.
inline std::size_t ambient_cars() {
  constexpr std::size_t kCars[] = {8, 12, 20, 32};
  const std::uint8_t l = current().ambient_level;
  return kCars[l >= 1 && l <= 4 ? l - 1 : 1];
}
inline std::size_t ambient_peds() { return ambient_cars() + 4; }

// Loads our own settings (iv-coop.ini [Session]). Once, at startup.
void load(const std::filesystem::path& ini);

// The phone menu: one entry per setting; cycle(i) steps setting i to its next value and saves.
int count();
std::string label(int i);          // e.g. "Friendly fire: Off"
std::string label_key(int i);      // a game-text key unique to the setting's current value
void all_labels(void (*add)(const std::string& key, const std::string& text));
void cycle(int i);

// Game thread, every frame: the host sends, a joiner switches to the host's settings.
void tick(bool in_session, bool hosting, net::Session& net);
inline bool is_msg(std::span<const std::uint8_t> d) { return !d.empty() && d[0] == kMsg; }
void on_message(const net::GameMessage& m);

} // namespace ivc::session_settings
