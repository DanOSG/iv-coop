#include "sync/remote_players.h"

#include <cmath>
#include <map>
#include <memory>
#include <filesystem>
#include <mutex>
#include <optional>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <format>
#include <filesystem>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <string>

#include "core/input.h"
#include "core/log_export.h"
#include "game/episode.h"
#include "game/model_swap.h"
#include "game/session_pause.h"
#include "game/phone.h"
#include "net/steam.h"
#include "net/steam_relay.h"
#include "net/upnp.h"
#include "core/log.h"
#include "core/tick_profile.h"
#include "game/script.h"
#include "sync/local_player.h"
#include "sync/player_state.h"
#include "sync/puppet.h"
#include "story/cutscene.h"
#include "sync/cutscene_double.h"
#include "story/scene_cam.h"
#include "sync/downed.h"
#include "sync/episode_sync.h"
#include "sync/activities/activities.h"
#include "sync/activities/darts.h"
#include "sync/activities/races.h"
#include "sync/activity_seats.h"
#include "sync/player_mirror.h"
#include "sync/race_sync.h"
#include "sync/invasion.h"
#include "story/story_protocol.h"
#include "story/fx.h"
#include "sync/attach_sync.h"
#include "sync/bowling_sync.h"
#include "sync/drunk_sync.h"
#include "story/pickups.h"
#include "sync/radio_sync.h"
#include "sync/regroup.h"
#include "sync/session_settings.h"
#include "sync/wallet.h"
#include "sync/character.h"
#include "sync/scream.h"
#include "sync/ped_looks.h"
#include "sync/vehicle_props.h"
#include "sync/team_fire.h"
#include "sync/melee_sync.h"
#include "story/dialogue.h"
#include "story/sounds.h"
#include "story/npc_anims.h"
#include "story/story_sync.h"
#include "sync/ambient_sync.h"
#include "sync/police_sync.h"
#include "game/player_slots.h"
#include "sync/entity_sync.h"
#include "sync/vehicle_boarding.h"

namespace ivc::coop {
namespace {
namespace n = natives;

struct Remote {
  std::string name;
  sync::Interpolator interp;
  sync::Puppet puppet;
  // Latest combat state, for status displays.
  std::uint16_t health = 0;
  std::uint32_t weapon = 0;
  bool dead = false;
  std::uint8_t wanted = 0;
  std::uint32_t vehicle_id = 0; // networked vehicle they're in (sync::kNoVehicle on foot)
  bool downed = false;
  downed::InjuredPose pose; // their puppet lying hurt while they're down
};

Settings g_cfg;
std::unique_ptr<net::Session> g_session; // created on first use, not inside DllMain
std::map<std::uint8_t, Remote> g_remotes;
sync::EntitySync g_entities;
sync::VehicleBoarding g_boarding;
bool g_was_host = false;
std::uint32_t g_my_last_health = 0; // our player's health at the end of last frame

// Invasions (M11): our role in the session (Coop unless we joined as an invader), and the phone's Invade in progress.
net::Role g_my_role = net::Role::Coop;
bool g_invading = false;        // Invade chosen: the Steam search / join that follows is as an invader
bool g_lobby_flag = false;      // host: the lobby's ivc_open as last set
bool g_invasion_finish = false; // invader: the session ended; restore our own game once the model is back
bool invader() { return g_my_role == net::Role::Invader; }

// Client mode (M6d).
bool g_want_client_mode = false; // joined: switch to the joiner character
bool g_client_mode = false;      // switched
bool g_restore_pending = false;  // left: switch back to the original character
std::uint32_t g_original_model = 0;

// Model swaps wait for the model to stream in; returns true once done.
bool swap_player_model(std::uint32_t model) {
  n::RequestModel(model);
  if (!n::HasModelLoaded(model)) return false;
  const n::Player player = n::GetPlayerId();
  if (!model_swap::change_player_model(player, model)) return false; // hidden for a few frames first
  const n::Ped ped = n::GetPlayerChar(player);
  n::SetCharDefaultComponentVariation(ped);
  if (character::is_own_model(model)) character::apply_own(ped); // the joiner's saved character (M9)
  n::MarkModelAsNoLongerNeeded(model);
  return true;
}

// Our own story's blips (contacts, mission starts, ...) were placed by scripts that are now
// frozen; a joiner should only see the host's. Hidden on entering client mode, restored
// exactly on leaving.
struct HiddenBlip {
  n::Blip blip;
  std::uint32_t display;
};
std::vector<HiddenBlip> g_hidden_blips;
constexpr std::uint32_t kBlipSprites = 256; // sprite ids to scan; IV uses fewer, the episodes add their own
constexpr std::uint32_t kSpritePlayer = 6, kSpriteNorth = 7, kSpriteWaypoint = 8;

void hide_own_blips(n::Ped me) {
  g_hidden_blips.clear();
  for (std::uint32_t sprite = 0; sprite < kBlipSprites; ++sprite) {
    for (n::Blip b = n::GetFirstBlipInfoId(sprite); n::DoesBlipExist(b); b = n::GetNextBlipInfoId(sprite)) {
      const std::uint32_t display = n::GetBlipInfoIdDisplay(b);
      if (display == 0) continue;
      const std::uint32_t type = n::GetBlipInfoIdType(b);
      const n::Ped ped = n::GetBlipInfoIdPedIndex(b);
      log::debug("Client mode: own blip {} sprite {} type {} display {} ped {}", b, sprite, type, display, ped);
      // Radar furniture and our own things stay: the player arrow (sprite 6), the north
      // marker (7) and our waypoint (8). The arrow is a coord blip, not one on our ped.
      if (ped == me || sprite == kSpritePlayer || sprite == kSpriteNorth || sprite == kSpriteWaypoint) continue;
      g_hidden_blips.push_back({b, display});
    }
  }
  for (const HiddenBlip& h : g_hidden_blips) n::ChangeBlipDisplay(h.blip, 0);
  log::info("Client mode: hid {} of our own blips", g_hidden_blips.size());
}

void restore_own_blips() {
  std::size_t restored = 0;
  for (const HiddenBlip& h : g_hidden_blips)
    if (n::DoesBlipExist(h.blip)) n::ChangeBlipDisplay(h.blip, h.display), ++restored;
  log::info("Client mode: restored {} of {} hidden blips", restored, g_hidden_blips.size());
  g_hidden_blips.clear();
}

// The character a joiner plays: their own (character creator / ini), or an FBI agent for an invader.
std::uint32_t joiner_model_hash() {
  if (invader())
    if (const std::uint32_t m = invasion::invader_model()) return m;
  return character::joiner_model(n::GetHashKey(g_cfg.joiner_model.c_str()));
}

// joiner_model_hash(), if this episode's image has it; a model that is missing would never finish streaming and leave
// the joiner stuck as the protagonist, so fall back to the stock multiplayer model, else `fallback` (no swap).
std::uint32_t joiner_model_checked(std::uint32_t fallback) {
  const std::uint32_t model = joiner_model_hash();
  if (n::IsModelInCdimage(model) && n::IsThisModelAPed(model)) return model;
  static std::uint32_t warned = 0;
  const std::uint32_t stock = n::GetHashKey("M_Y_MULTIPLAYER");
  const bool have_stock = n::IsModelInCdimage(stock) && n::IsThisModelAPed(stock);
  if (warned != model) {
    warned = model;
    log::warn("Client mode: model 0x{:08X} isn't a ped model in {}; using {}", model, episode::name(episode::current()),
              have_stock ? "M_Y_MULTIPLAYER" : "the protagonist");
  }
  return have_stock ? stock : fallback;
}

DWORD g_want_client_mode_at = 0;
DWORD g_client_frozen_at = 0; // stage one done (scripts frozen, blips hidden); the model swap follows

void update_client_mode(n::Ped me) {
  if (!me) return;
  // Right away on joining (as 0.8 did): delaying the swap by a second or two crashed the renderer in TBoGT.
  if (g_want_client_mode && !g_client_mode && n::invoke<bool>(0x3E251ADE /* IS_PED_RAGDOLL */, me)) return;
  if (g_want_client_mode && !g_client_mode) {
    // Swap the model first, then freeze our story scripts and hide their blips (the order 0.8 used, which held in all
    // three games). Freezing first and swapping later crashed the renderer on joining in TBoGT.
    const std::uint32_t original = n::GetCharModel(me);
    const std::uint32_t model = joiner_model_checked(original);
    if (model == original || swap_player_model(model)) {
      g_original_model = original;
      g_client_mode = true;
      if (g_cfg.freeze_story_scripts) script::set_suppress_predicate(story::is_story_script);
      hide_own_blips(me);
      g_client_frozen_at = GetTickCount();
      log::info("Client mode: playing as {} (was 0x{:08X}); story scripts {}", g_cfg.joiner_model, original,
                g_cfg.freeze_story_scripts ? "frozen" : "left running");
    }
  }
  if (g_restore_pending && g_original_model) {
    if (swap_player_model(g_original_model)) {
      g_restore_pending = false;
      g_client_mode = false;
      restore_own_blips();
      log::info("Client mode ended: back to model 0x{:08X}", g_original_model);
      if (g_invasion_finish) g_invasion_finish = false, invasion::finish();
    }
  }
}
bool g_host_was_down = true, g_join_was_down = true, g_invade_was_down = true;
sync::SendCadence g_player_send_clock;
std::uint16_t g_seq = 0;
struct RateSample {
  bool started = false;
  std::uint32_t at = 0, last_tick = 0, ticks = 0, enqueued = 0, received = 0, max_gap = 0;
  float enqueue_hz = 0, receive_hz = 0, tick_hz = 0;
  std::uint32_t shown_gap = 0;
} g_rate;

std::mutex g_status_mutex;
Status g_status;

net::Session& session() {
  if (!g_session) {
    g_session = std::make_unique<net::Session>();
    g_session->set_logger([](int level, const std::string& text) {
      if (level >= 1) log::warn("[Net] {}", text);
      else log::info("[Net] {}", text);
    });
  }
  return *g_session;
}

Remote& remote(std::uint8_t id) {
  auto [it, inserted] = g_remotes.try_emplace(id);
  if (inserted) {
    it->second.interp.delay_ms = g_cfg.realtime_interp_ms;
    it->second.puppet = sync::Puppet(g_cfg.puppet_model, g_cfg.animated_puppets);
  }
  return it->second;
}

void drop_remote(std::uint8_t id) {
  if (auto it = g_remotes.find(id); it != g_remotes.end()) {
    it->second.puppet.despawn();
    g_remotes.erase(it);
    character::forget(id);
  }
}

void drop_all() {
  for (auto& [id, r] : g_remotes) r.puppet.despawn(), character::forget(id);
  g_remotes.clear();
}

// M4 test bed (host only): spawn networked entities in front of the player.
struct PendingSpawn {
  sync::EntityType type;
  std::uint32_t model;
};
std::optional<PendingSpawn> g_pending_spawn;
bool g_spawn_ped_down = true, g_spawn_car_down = true, g_delete_down = true;

bool g_record_down = true;
std::uint32_t g_record_started_ms = 0;

void handle_entity_keys(bool hosting) {
  if (!hosting) return;
  // Test rig (M6c): record everything we send, for a bot to replay to a client later.
  if (input::pressed_ctrl_shift('R', g_record_down)) {
    if (session().recording()) {
      session().stop_recording();
      log::info("Recording stopped");
    } else {
      SYSTEMTIME t;
      GetLocalTime(&t);
      wchar_t dir[MAX_PATH];
      GetModuleFileNameW(GetModuleHandleW(L"iv-coop.asi"), dir, MAX_PATH);
      std::wstring d(dir);
      d = d.substr(0, d.find_last_of(L"\\/") + 1);
      std::string path;
      for (wchar_t ch : d) path.push_back(static_cast<char>(ch));
      path += std::format("iv-coop-{:02}{:02}{:02}.ivcrec", t.wHour, t.wMinute, t.wSecond);
      if (session().start_recording(path))
        log::info("Recording session to {}", path), g_record_started_ms = net::steady_ms();
      else
        log::error("Could not open recording {}", path);
    }
  }
  if (input::pressed_ctrl_shift('P', g_spawn_ped_down))
    g_pending_spawn = PendingSpawn{sync::EntityType::Ped, n::GetHashKey("F_Y_MULTIPLAYER")};
  if (input::pressed_ctrl_shift('V', g_spawn_car_down))
    g_pending_spawn = PendingSpawn{sync::EntityType::Vehicle, n::GetHashKey("TAXI")};
  if (input::pressed_ctrl_shift('X', g_delete_down)) g_entities.host_delete_all(session());
}

void process_pending_spawn(n::Ped me) {
  if (!g_pending_spawn || !me) return;
  const auto [type, model] = *g_pending_spawn;
  n::RequestModel(model);
  if (!n::HasModelLoaded(model)) return;
  const n::Vector3 at = n::GetOffsetFromCharInWorldCoords(me, {0.0f, type == sync::EntityType::Ped ? 4.0f : 7.0f, 0.0f});
  n::Handle h = type == sync::EntityType::Ped ? n::CreateChar(n::kPedTypeCivMale, model, at) : n::CreateCar(model, at);
  n::MarkModelAsNoLongerNeeded(model);
  g_pending_spawn.reset();
  if (!h) {
    log::error("Test entity spawn failed");
    return;
  }
  if (type == sync::EntityType::Ped) n::TaskWanderStandard(h);
  g_entities.host_register(h, type, model, session());
}

// Save logs (phone: Multiplayer > Save logs, or Ctrl+Shift+L): zipped to the Desktop on a worker thread, the result
// shown on the phone when it's ready.
std::mutex g_logs_mutex;
std::optional<std::string> g_logs_done;
bool g_logs_busy = false;
bool g_logs_key_down = false;

void save_logs() {
  if (g_logs_busy) return;
  g_logs_busy = true;
  phone::notify("Saving logs...");
  log::info("Saving logs to the Desktop");
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const std::filesystem::path game = std::filesystem::path(exe).parent_path();
  std::thread([game] {
    const log_export::Result r = log_export::run(game, IVCOOP_VERSION);
    std::lock_guard lock(g_logs_mutex);
    g_logs_done = r.message;
  }).detach();
}

void poll_save_logs() {
  std::optional<std::string> done;
  {
    std::lock_guard lock(g_logs_mutex);
    done.swap(g_logs_done);
  }
  if (!done) return;
  g_logs_busy = false;
  log::info("{}", *done);
  phone::notify(*done);
}

void handle_hotkeys() {
  if (input::pressed_ctrl_shift('L', g_logs_key_down)) save_logs();
  poll_save_logs();
  const net::Mode mode = session().status().mode;
  handle_entity_keys(mode == net::Mode::Hosting);
  const bool no_phone = phone::unavailable(); // F10/F11 stand in for the phone menu (handle_phone hosts)
  if (!no_phone && input::dev_pressed(g_cfg.host_key, g_host_was_down)) {
    if (mode == net::Mode::Idle) {
      if (session().host(g_cfg.port, g_cfg.name, g_cfg.bind_address)) {
        log::info("Hosting on UDP {} as '{}'", g_cfg.port, g_cfg.name);
        upnp::open(g_cfg.port);
      } else
        log::error("Hosting failed: {}", session().status().last_error);
    } else {
      log::info("Leaving session ({})", net::to_string(mode));
      session().leave();
    }
  }
  if (input::dev_pressed(g_cfg.invade_key, g_invade_was_down)) {
    if (mode == net::Mode::Idle) {
      if (session().join(g_cfg.join_address, g_cfg.port, g_cfg.name, net::Role::Invader))
        log::info("Invading {}:{} as '{}'", g_cfg.join_address, g_cfg.port, g_cfg.name);
      else
        log::error("Invade failed: {}", session().status().last_error);
    } else {
      log::info("Leaving session ({})", net::to_string(mode));
      session().leave();
    }
  }
  if (no_phone ? input::pressed(g_cfg.join_key, g_join_was_down) : input::dev_pressed(g_cfg.join_key, g_join_was_down)) {
    if (mode == net::Mode::Idle) {
      if (session().join(g_cfg.join_address, g_cfg.port, g_cfg.name))
        log::info("Joining {}:{} as '{}'", g_cfg.join_address, g_cfg.port, g_cfg.name);
      else
        log::error("Join failed: {}", session().status().last_error);
    } else {
      log::info("Leaving session ({})", net::to_string(mode));
      session().leave();
    }
  }
}

// This PC's LAN IPv4 (first non-loopback), for the lobby's address until Steam relay
// carries the traffic; falls back to the configured bind address.
std::string local_ipv4() {
  char host[256] = {};
  if (gethostname(host, sizeof(host)) != 0) return g_cfg.bind_address;
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  if (getaddrinfo(host, nullptr, &hints, &res) != 0) return g_cfg.bind_address;
  std::string out = g_cfg.bind_address;
  for (addrinfo* a = res; a; a = a->ai_next) {
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr, buf, sizeof(buf));
    if (std::string(buf).rfind("127.", 0) != 0) {
      out = buf;
      break;
    }
  }
  freeaddrinfo(res);
  return out;
}

// The phone's Multiplayer menu (game/phone) and Steam lobbies (net/steam).
std::string g_password; // of the session we host / are joining
// Host self-check: search for our own lobby by password a few seconds after creating it
// (lobby data takes a moment to be published; an immediate search found nothing).
std::vector<std::uint32_t> g_self_checks;

// Joiners aren't pulled along by the host's mission teleports; this brings them over:
// into a free passenger seat if the host is in a vehicle, else next to them.
void go_to_host() {
  const auto it = g_remotes.find(net::kHostId);
  const n::Ped host = it != g_remotes.end() ? it->second.puppet.ped() : 0;
  const n::Ped me = n::GetPlayerChar(n::GetPlayerId());
  if (!host || !me || !n::DoesCharExist(host)) {
    phone::notify("Can't find the host yet.");
    return;
  }
  if (n::IsCharInAnyCar(me)) n::WarpCharFromCarToCoord(me, n::GetCharCoordinates(me));
  if (n::IsCharInAnyCar(host)) {
    const n::Vehicle car = n::StoreCarCharIsInNoSave(host);
    const std::uint32_t seats = car ? n::GetMaximumNumberOfPassengers(car) : 0;
    for (std::uint32_t seat = 0; seat < seats && seat < 8; ++seat)
      if (n::IsCarPassengerSeatFree(car, seat)) {
        n::WarpCharIntoCarAsPassenger(me, car, seat);
        log::info("Go to host: passenger seat {}", seat);
        return;
      }
  }
  n::SetCharCoordinatesNoOffset(me, n::GetOffsetFromCharInWorldCoords(host, {1.5f, -1.5f, 0.0f}));
  log::info("Go to host: next to them");
}

void handle_phone() {
  // No name set in the ini: use the Steam name (once Steam is up).
  static bool named = false;
  if (!named && steam::available()) {
    named = true;
    if (g_cfg.name == "Player" || g_cfg.name.empty()) {
      const std::string persona = steam::persona_name();
      if (!persona.empty()) g_cfg.name = persona.substr(0, 31);
    }
  }
  net::Session& net = session();
  const net::Mode mode = net.status().mode;
  phone::set_role(mode == net::Mode::Hosting ? phone::Role::Host
                  : mode == net::Mode::Idle  ? phone::Role::None
                  : invader()                ? phone::Role::Invader
                                             : phone::Role::Joiner);
  steam::tick();
  steam_relay::tick();

  // The host is in another episode (message 67): leave and say which one to start.
  if (auto why = episode_sync::take_refusal()) {
    g_invading = false;
    if (mode != net::Mode::Idle) {
      log::info("Leaving session (different episode)");
      net.leave();
    }
    steam_relay::stop();
    steam::leave_lobby();
    upnp::close();
    phone::notify(*why);
  }

  auto req = phone::poll();
  if (!req && phone::unavailable()) {
    // No phone menu in this episode (its script layout isn't mapped or didn't check out): F10 hosts with a random
    // password / leaves, F11 joins [Net] JoinAddress / leaves (handle_hotkeys).
    static bool host_down = true, told = false;
    if (!told) {
      told = true;
      phone::notify(std::format("The co-op phone menu isn't available in {} yet. Press F10 to host (a password is shown) "
                                "or F11 to join the address in iv-coop.ini.",
                                episode::name(episode::current())));
    }
    if (input::pressed(g_cfg.host_key, host_down)) {
      if (mode == net::Mode::Idle) {
        static std::mt19937 rng{std::random_device{}()};
        req = phone::Request{phone::Action::Host, std::format("{:06}", 100000 + rng() % 900000)};
      } else {
        req = phone::Request{phone::Action::Leave, {}};
      }
    }
  }
  if (req) {
    switch (req->action) {
      case phone::Action::Host:
        if (mode != net::Mode::Idle) break;
        if (!net.host(g_cfg.port, g_cfg.name, g_cfg.bind_address)) {
          phone::notify("Couldn't host: " + net.status().last_error);
          break;
        }
        g_password = req->password;
        log::info("Hosting on UDP {} as '{}' (phone, password {})", g_cfg.port, g_cfg.name, g_password);
        if (steam::available()) {
          steam::host_lobby(g_password, std::format("{}:{}", local_ipv4(), g_cfg.port));
          steam_relay::start_host(g_cfg.port);
          phone::notify("Starting co-op...");
        } else {
          upnp::open(g_cfg.port); // direct joins only: ask the router to forward the port
          phone::notify("Hosting co-op (Steam unavailable: friends join by address). Opening the port on your router...");
        }
        break;
      case phone::Action::Join:
        if (mode != net::Mode::Idle) break;
        if (!steam::available()) {
          phone::notify("Joining by password needs Steam.");
          break;
        }
        g_password = req->password;
        steam::find_lobby(g_password);
        phone::notify("Looking for a co-op game with password " + g_password + "...");
        break;
      case phone::Action::Leave:
        g_invading = false;
        if (mode != net::Mode::Idle) {
          log::info("Leaving session ({}, phone)", net::to_string(mode));
          net.leave();
        }
        steam_relay::stop();
        steam::leave_lobby();
        upnp::close();
        phone::notify("Left co-op.");
        break;
      case phone::Action::GoToHost:
        go_to_host();
        break;
      case phone::Action::SaveLogs:
        save_logs();
        break;
      case phone::Action::Invade:
        if (mode != net::Mode::Idle) break;
        if (!steam::available()) {
          phone::notify("Invading needs Steam.");
          break;
        }
        g_invading = true;
        steam::find_open_lobby();
        phone::notify("Looking for a game to invade...");
        break;
    }
  }

  if (const auto msg = upnp::poll()) phone::notify(*msg);

  if (!g_self_checks.empty() && GetTickCount() >= g_self_checks.front()) {
    g_self_checks.erase(g_self_checks.begin());
    if (net.status().mode == net::Mode::Hosting) steam::find_lobby(g_password);
  }

  while (auto r = steam::poll()) {
    switch (r->kind) {
      case steam::LobbyResult::Created: {
        g_lobby_flag = false; // new lobbies start closed to invasion
        phone::notify("Co-op ready. Friends join with password " + g_password + ".");
        const std::uint32_t now = GetTickCount();
        g_self_checks = {now + 5000, now + 15000};
        break;
      }
      case steam::LobbyResult::CreateFailed:
        phone::notify("Co-op is hosting, but Steam couldn't list it.");
        break;
      case steam::LobbyResult::Found:
        if (net.status().mode == net::Mode::Hosting) {
          log::info("Steam self-check: our lobby is findable by its password");
          break;
        }
        // Enter the host's lobby: it then accepts our P2P traffic (see steam_relay).
        steam::join_lobby(r->lobby);
        phone::notify(g_invading ? "Found " + r->host_name + "'s game. Invading..." : "Found " + r->host_name + "'s game. Connecting...");
        break;
      case steam::LobbyResult::Joined: {
        const auto port = steam_relay::start_join(r->owner);
        const bool as_invader = std::exchange(g_invading, false);
        if (port && net.join("127.0.0.1", *port, g_cfg.name, as_invader ? net::Role::Invader : net::Role::Coop)) {
          log::info("{} host {} through the Steam relay (local port {})", as_invader ? "Invading" : "Joining", r->owner, *port);
        } else {
          phone::notify("Couldn't connect: " + net.status().last_error);
          steam_relay::stop();
          steam::leave_lobby();
        }
        break;
      }
      case steam::LobbyResult::JoinFailed:
        g_invading = false;
        phone::notify("Couldn't enter that game's lobby.");
        break;
      case steam::LobbyResult::NotFound:
        if (net.status().mode == net::Mode::Hosting)
          log::warn("Steam self-check: our own lobby wasn't found by its password");
        else if (std::exchange(g_invading, false))
          phone::notify("No game is open to invasion right now.");
        else
          phone::notify("No co-op game found with password " + g_password + ".");
        break;
    }
  }
}

// Joiner during a replicated cutscene: IV casts the local player as the protagonist, so
// switch to the protagonist's model for it, and put the player back where they were.
bool g_deferred_cutscene_restore = false, g_cutscene_release_pending = false;
std::uint32_t cutscene_restore_model() {
  return g_client_mode && !g_restore_pending ? joiner_model_checked(g_original_model) : g_original_model;
}
n::Vector3 cutscene_car_side(n::Ped ped,float side=3.0f) {
  auto at=n::GetOffsetFromCharInWorldCoords(ped,{side,0.0f,0.5f});
  float ground=at.z;
  if (n::invoke<bool>(0x6D902EE3 /* GET_GROUND_Z_FOR_3D_COORD */,at.x,at.y,at.z+2.0f,&ground) &&
      std::fabs(ground-at.z)<3.0f) at.z=ground+0.5f;
  return at;
}
bool detach_cutscene_actor(n::Ped me) {
  if (!n::IsCharInAnyCar(me)) return true;
  const auto car=n::StoreCarCharIsInNoSave(me);
  if (!car || !n::DoesVehicleExist(car)) return false;
  n::invoke(0x3DA4533F /* REMOVE_CHAR_FROM_CAR_MAINTAIN_POSITION */,me,car);
  if (n::IsCharInAnyCar(me)) return false;
  model_swap::note_reposition();
  return true;
}
bool cutscene_begin() {
  if (!g_client_mode || g_restore_pending) return false;
  if (!sync::cutscene_double::active() && model_swap::busy()) return false;
  const n::Ped me = n::GetPlayerChar(n::GetPlayerId());
  if (!me || !n::DoesCharExist(me) || n::IsCharDead(me) || g_cutscene_release_pending) return false;
  // Our own character stays behind as a separate ped the player keeps steering (and that
  // the others see); the player ped becomes the cutscene's actor.
  if (!sync::cutscene_double::begin()) return false;
  if (n::IsCharInAnyCar(me)) {
    // An entry task may have completed while OUR requested swap was waiting.
    // Cancel only its pending marker; the actual post-swap quiet gate survives.
    model_swap::cancel_pending();
    if (model_swap::busy()) return false;
    const auto side=cutscene_car_side(me,-3.0f);
    const auto ss=session().status();
    if (ss.mode==net::Mode::Joined)
      g_boarding.handoff_local_actor(ss.my_id,me,sync::cutscene_double::ped(),g_entities);
    // Even an unshared/scripted car must not be moved by model replacement or
    // native START. Only our own actor is detached; no seat is invented for the clone.
    if (!detach_cutscene_actor(me)) return false;
    n::SetCharCoordinatesNoOffset(me,side);
    n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */,me,0.0f,0.0f,0.0f);
    model_swap::note_reposition();
  }
  if (n::GetCharModel(me) != episode::protagonist_model()) {
    if (!swap_player_model(episode::protagonist_model())) return false;
  } else model_swap::cancel_pending();
  return !model_swap::busy(); // native START can teleport the actor too: wait after a successful swap
}
bool restore_cutscene_model() {
  const auto me = n::GetPlayerChar(n::GetPlayerId());
  if (!me || !n::DoesCharExist(me)) return false;
  const auto model = cutscene_restore_model();
  if (model && n::GetCharModel(me) != model) {
    if (n::IsCharInAnyCar(me)) {
      model_swap::cancel_pending();
      if (g_deferred_cutscene_restore || model_swap::busy()) return false;
      // Normal restore still owns the cinematic actor, not the walking/driving
      // stand-in. Don't replace its model while attached to a shared story car.
      const auto side=cutscene_car_side(me,-3.0f);
      if (!detach_cutscene_actor(me)) return false;
      n::SetCharCoordinatesNoOffset(me,side);
      n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */,me,0.0f,0.0f,0.0f);
      model_swap::note_reposition();
    }
    if (!swap_player_model(model)) return false;
  } else model_swap::cancel_pending();
  return !model_swap::busy(); // do not teleport/delete the double in the model-swap frame
}
void release_cutscene_double() {
  if (model_swap::busy()) { g_cutscene_release_pending=true; return; }
  g_cutscene_release_pending=false;
  if (!sync::cutscene_double::active()) return; // no clone: don't even reposition the real actor
  const auto standin=sync::cutscene_double::ped();
  const auto me=n::GetPlayerChar(n::GetPlayerId());
  if (!standin || !me || !n::DoesCharExist(me) || n::IsCharDead(me)) {
    sync::cutscene_double::end();
    log::warn("Cutscene return: missing stand-in/live actor; no player teleport");
    return;
  }
  const bool in_car=n::IsCharInAnyCar(standin);
  const auto back=in_car ? cutscene_car_side(standin) : n::GetCharCoordinates(standin);
  const auto heading=n::GetCharHeading(standin);
  // Coordinate setters on a seated protagonist can move the ENTIRE story/shared
  // car. Detach only our own actual actor, and verify before any warp/teleport.
  const bool detached=detach_cutscene_actor(me);
  bool seated=false;
  const auto ss=session().status();
  if (detached && in_car && ss.mode==net::Mode::Joined)
    seated=g_boarding.handoff_local_actor(ss.my_id,standin,me,g_entities);
  sync::cutscene_double::end(); // delete only after the handoff attempt; never somebody else's occupant
  if (seated) {
    model_swap::note_reposition();
    return; // keep the native seat and car velocity; NO root-coordinate teleport
  }
  // A failed native warp may itself have seated the actor elsewhere. Recheck;
  // if it cannot be detached, keep its present position instead of moving a car.
  if (!detached || !detach_cutscene_actor(me) || !std::isfinite(back.x) || !std::isfinite(back.y) || !std::isfinite(back.z)) {
    log::warn("Cutscene return: foot fallback skipped; actor position/car preserved");
    return;
  }
  n::SetCharCoordinatesNoOffset(me,back);
  n::invoke(0x07C76803 /* SET_CHAR_VELOCITY */,me,0.0f,0.0f,0.0f);
  if (std::isfinite(heading)) n::SetCharHeading(me,heading);
  model_swap::note_reposition(); // deferred model restore can run later in this SAME tick
  log::info("Cutscene return: foot fallback (stand-in was seated={})",in_car);
}
bool cutscene_end() {
  if (!restore_cutscene_model()) return false;
  const auto model = cutscene_restore_model();
  if (model && character::is_own_model(model)) character::apply_own(n::GetPlayerChar(n::GetPlayerId()));
  release_cutscene_double();
  g_deferred_cutscene_restore = false;
  return true;
}
void cutscene_abort() {
  // Do not bypass the render-safety quiet gate or keep the player black/locked
  // forever just because a model swap did not settle. Later retry at CURRENT
  // position, never teleport them back again after they have resumed playing.
  model_swap::cancel_pending();
  if (model_swap::busy()) g_cutscene_release_pending = true;
  else release_cutscene_double();
  g_deferred_cutscene_restore = true;
}

// While a cutscene plays on a joiner, the host's puppet would double the protagonist (our player
// ped is cast as him), so it is hidden. Partners stay visible where they really are: the
// host's own cutscene has no stand-in for them, and each joiner's stream is their double's.
std::map<std::uint8_t, std::pair<n::Ped, bool>> g_puppet_vis; // last visibility applied, per puppet
void hide_puppets_in_cutscenes() {
  const bool in_cutscene = story::cutscene::playing() && session().status().mode == net::Mode::Joined;
  for (auto& [id, r] : g_remotes) {
    const n::Ped p = r.puppet.ped();
    if (!p || !n::DoesCharExist(p)) continue;
    const bool hide = in_cutscene && id == net::kHostId;
    auto& [last_ped, last_hidden] = g_puppet_vis[id];
    if (last_ped == p && last_hidden == hide) continue;
    if (last_ped != p && !hide) { last_ped = p, last_hidden = false; continue; } // new puppet: visible by default
    last_ped = p, last_hidden = hide;
    n::SetCharVisible(p, !hide);
  }
}

// DPatch 2: mission cars are shared entities too. Do not auto-spawn duplicate
// cars or warp partners into another joiner's duplicate; use the seat coordinator.

void configure_cutscenes() {
  story::cutscene::set_callbacks({cutscene_begin, cutscene_end, cutscene_abort});
}

} // namespace

void configure(const Settings& s) {
  g_cfg = s;
  g_cfg.realtime_hz=std::clamp(g_cfg.realtime_hz,1u,20u);
  g_cfg.send_hz=std::clamp(g_cfg.send_hz,1u,10u);
  g_cfg.realtime_interp_ms=std::clamp(g_cfg.realtime_interp_ms,100u,500u);
  if (!session_pause::install()) log::error("Realtime: native menu pause protection unavailable; inspect CE/hooks");
  configure_cutscenes();
  story::dialogue::set_host_ped_provider([] {
    const auto it = g_remotes.find(net::kHostId);
    return it != g_remotes.end() ? it->second.puppet.ped() : 0;
  });
  story::sounds::set_host_ped_provider([] {
    const auto it = g_remotes.find(net::kHostId);
    return it != g_remotes.end() ? it->second.puppet.ped() : 0;
  });
  g_entities.interp_delay_ms = s.interp_delay_ms;
  g_entities.send_hz = g_cfg.send_hz;
  g_entities.realtime_send_hz = g_cfg.realtime_hz;
  g_entities.realtime_interp_ms = g_cfg.realtime_interp_ms;
  log::info("Shared traffic: players/police {} Hz, buffer {} ms; host budget 20..64 cars including 8 police, 32 crew/cops/walkers; interest 320/50m, factories <=4/tick",g_cfg.realtime_hz,g_cfg.realtime_interp_ms);
  g_entities.vehicle_physics_follow = s.physics_follow;
  g_entities.vehicle_force_type = s.vehicle_force_type;
  g_entities.vehicle_driver = [](std::uint32_t id) { return g_boarding.driver(id); };
  g_entities.vehicle_in_use = [](std::uint32_t id) { return g_boarding.in_use(id); };
  g_entities.player_seat_claimed = [](std::uint32_t id, std::int8_t seat) { return g_boarding.seat_claimed(id, seat); };
  g_entities.player_has_seat = [](std::uint8_t id) { return g_boarding.claim(id).has_value(); };
}

void tick() {
  TickProfile profile;
  episode::tick();
  model_swap::tick();
  {
    const net::SessionStatus s0 = session().status();
    session_pause::set_active(s0.mode != net::Mode::Idle); // includes connection setup
    g_my_role = s0.mode == net::Mode::Idle || s0.mode == net::Mode::Hosting ? net::Role::Coop : s0.my_role;
    // The episode's own protagonist model, measured while nothing of ours has changed the player.
    if (s0.mode == net::Mode::Idle && !g_client_mode && !g_restore_pending && !character::editor_active())
      if (const n::Ped me = n::GetPlayerChar(n::GetPlayerId()); me && n::DoesCharExist(me))
        episode::note_player_model(n::GetCharModel(me));
  }
  handle_hotkeys();
  handle_phone();
  story::sounds::client_tick();
  story::cutscene::client_tick(); // also after leaving, to finish a restore
  if (g_cutscene_release_pending && !model_swap::busy()) release_cutscene_double();
  if (g_deferred_cutscene_restore && !g_cutscene_release_pending && !story::cutscene::playing() && restore_cutscene_model()) {
    const auto model = cutscene_restore_model();
    if (model && character::is_own_model(model)) character::apply_own(n::GetPlayerChar(n::GetPlayerId()));
    g_deferred_cutscene_restore = false;
    log::info("Cutscene: deferred model restoration complete");
  }
  sync::cutscene_double::tick();
  story::scene_cam::client_tick(session_settings::current().scenes_watch); // likewise
  hide_puppets_in_cutscenes();
  {
    downed::Frame f;
    const net::SessionStatus st = session().status();
    f.invader = st.mode != net::Mode::Idle && st.my_role == net::Role::Invader;
    f.in_session = st.mode == net::Mode::Hosting || st.mode == net::Mode::Joined;
    f.hosting = st.mode == net::Mode::Hosting;
    f.my_id = st.my_id;
    for (const auto& [id, r] : g_remotes)
      for (const auto& p : st.players)
        if (p.id == id && id != st.my_id && p.role == st.my_role) // invaders and the invaded aren't teammates
          f.teammates.push_back({id, r.name, r.puppet.ped(), r.downed});
    session_settings::tick(f.in_session, f.hosting, session());
    {
      std::string host_name;
      for (const auto& p : st.players)
        if (p.id == net::kHostId) host_name = p.name;
      wallet::tick(st.mode == net::Mode::Joined && !f.invader, host_name); // invaders keep their own money
    }
    {
      character::Frame cf;
      cf.in_session = f.in_session;
      cf.joiner_active = st.mode == net::Mode::Joined && g_client_mode && !g_restore_pending && !f.invader;
      cf.my_id = st.my_id;
      for (const auto& p : st.players) cf.players.push_back(p.id);
      character::tick(cf, session());
    }
    const session_settings::Settings& settings = session_settings::current();
    const bool session_live = f.in_session;
    f.in_session = f.in_session && (settings.downed || f.invader); // off: deaths are normal (invaders are always downed/revived)
    downed::tick(f, session());
    f.in_session = session_live;

    radio_sync::Frame rf;
    rf.in_session = f.in_session && settings.radio_sync && !f.invader, rf.hosting = f.hosting, rf.my_id = f.my_id;
    const n::Ped me = n::GetPlayerChar(n::GetPlayerId());
    if (me && n::DoesCharExist(me) && n::IsCharInAnyCar(me)) {
      const n::Vehicle car = n::StoreCarCharIsInNoSave(me);
      const n::Ped driver = n::GetDriverOfCar(car), front = n::GetCharInCarPassengerSeat(car, 0);
      rf.in_car = true, rf.front_seat = driver == me || front == me;
      for (const auto& [id, r] : g_remotes) {
        if (driver && driver != me && r.puppet.ped() == driver) rf.driver_id = id;
        if (front && front != me && r.puppet.ped() == front) rf.front_id = id;
      }
    }
    radio_sync::tick(rf, session());
    scream::tick(f.in_session, session());
    {
      regroup::Frame gf;
      gf.in_session = session_live && !f.invader, gf.hosting = f.hosting, gf.my_id = f.my_id;
      if (const auto it = g_remotes.find(net::kHostId); it != g_remotes.end() && !f.hosting)
        gf.host_puppet = it->second.puppet.ped();
      regroup::tick(gf, session());
    }
    {
      drunk_sync::Frame df;
      df.in_session = session_live && !f.invader, df.hosting = f.hosting, df.my_id = f.my_id;
      for (const auto& [id, r] : g_remotes)
        if (id != f.my_id) df.mates.push_back({id, r.puppet.ped()});
      if (const auto it = g_remotes.find(net::kHostId); it != g_remotes.end() && !f.hosting)
        df.host_puppet = it->second.puppet.ped();
      drunk_sync::tick(df, session());
    }
    player_mirror::tick(f.hosting && session_live, session(), f.hosting || g_client_mode || !g_want_client_mode);
    race_sync::tick(f.hosting && session_live, session());
    {
      bowling_sync::Frame bf;
      bf.in_session = session_live && !f.invader, bf.hosting = f.hosting, bf.my_id = f.my_id;
      for (const auto& p : st.players) {
        const auto it = g_remotes.find(p.id);
        bf.players.push_back({p.id, p.name, p.id != f.my_id && it != g_remotes.end() ? it->second.puppet.ped() : 0});
      }
      bowling_sync::tick(bf, session());
      activity_seats::tick(bf.in_session, bf.hosting, bf.my_id, session(),
                           bf.hosting || (g_client_mode && !model_swap::busy()) || !g_want_client_mode);
      activities::Frame af;
      af.hosting = bf.hosting && bf.in_session, af.my_id = bf.my_id;
      for (const auto& p : bf.players) af.players.push_back({p.id, p.name, p.ped});
      activities::tick(af);
      if (af.hosting) activities::darts::host_send(session()), activities::races::host_send(session());
      activities::darts::client_tick();
      activities::races::client_tick(bf.my_id);
    }
    {
      // Invaders and the invaded fight whatever the Team fire setting says (melee's switch is session-wide).
      bool invaders = f.invader;
      for (const auto& p : st.players) invaders |= p.role == net::Role::Invader;
      melee_sync::tick(f.in_session, f.in_session && (session_settings::damage_allowed() || invaders), session());
    }
  }
  net::Session& net = session();

  for (const auto& e : net.drain_events()) {
    using K = net::SessionEvent::Kind;
    switch (e.kind) {
      case K::Joined:
        log::info("Player {} '{}' joined", e.id, e.text);
        remote(e.id).name = e.text;
        if (net.status().mode == net::Mode::Hosting) {
          g_entities.on_player_joined(e.id, net);
          g_boarding.on_joined(net);
          story::host_on_player_joined(e.id, net);
          attach_sync::host_on_player_joined(net);
          ped_looks::host_on_player_joined(net);
          vehicle_props::host_on_player_joined(net);
          episode_sync::host_on_player_joined(net);
          race_sync::host_on_player_joined(net);
        }
        break;
      case K::Left:
        log::info("Player {} '{}' left", e.id, e.text);
        drop_remote(e.id);
        g_boarding.on_left(e.id, net.status().mode == net::Mode::Hosting, net);
        g_entities.on_player_left(e.id);
        sync::police::on_player_left(e.id);
        break;
      case K::Connected:
        log::info("Connected; we are player {} ({})", e.id, e.role == net::Role::Invader ? "invader" : "co-op");
        g_player_send_clock.reset();
        g_rate = {};
        g_want_client_mode = true;
        g_want_client_mode_at = GetTickCount();
        episode_sync::on_connected(net);
        if (e.role == net::Role::Invader) {
          const n::Ped p = n::GetPlayerChar(n::GetPlayerId());
          invasion::begin(p && n::DoesCharExist(p) ? p : 0); // where we were, to go back to
        }
        break;
      case K::Disconnected:
        log::info("Disconnected: {}", e.text);
        g_player_send_clock.reset();
        g_rate = {};
        upnp::close();
        // Tell the player why (version mismatch, session full, host gone, ...); a deliberate
        // leave already said so.
        if (e.text != "left the session") phone::notify("Disconnected: " + e.text);
        drop_all();
        episode_sync::clear();
        race_sync::clear();
        g_boarding.clear();
        g_entities.clear(g_was_host);
        attach_sync::clear();
        story::clear();
        ped_looks::clear();
        vehicle_props::clear();
        steam_relay::stop();
        steam::leave_lobby();
        g_invading = false;
        if (g_want_client_mode || g_client_mode) {
          script::set_suppress_predicate(nullptr); // our story scripts resume where they were
          g_want_client_mode = false;
          g_restore_pending = g_client_mode;
          if (g_client_frozen_at && !g_client_mode) restore_own_blips(); // left between the freeze and the swap
          g_client_frozen_at = 0;
        }
        if (invasion::active()) {
          if (g_restore_pending) g_invasion_finish = true; // put things back once our own model is
          else invasion::finish();
        }
        if (e.text.find("invasion") != std::string::npos) phone::notify("That game isn't open to invasion (any more).");
        break;
    }
  }

  const std::uint32_t now = net::steady_ms();
  const net::SessionStatus ss = net.status();
  session_pause::set_active(ss.mode != net::Mode::Idle); // host/join may have started in handle_phone
  const bool active = ss.mode == net::Mode::Hosting || ss.mode == net::Mode::Joined;
  if (active) g_was_host = ss.mode == net::Mode::Hosting;
  {
    const n::Ped p = n::GetPlayerChar(n::GetPlayerId());
    update_client_mode(p && n::DoesCharExist(p) ? p : 0);
  }
  auto local = sync::capture_local(now);
  const n::Ped me = local ? sync::capture_ped() : 0;

  // DPatch 2: all cars use EntitySync. Seats are reliable host decisions rather
  // than an instruction to warp a puppet into whatever seat a snapshot claims.
  g_entities.player_ped = [my_id = ss.my_id](std::uint8_t id) -> n::Ped {
    if (id == my_id) return sync::capture_ped();
    const auto it = g_remotes.find(id);
    return it != g_remotes.end() ? it->second.puppet.ped() : 0;
  };
  g_boarding.tick(active, g_was_host, ss.my_id, me, now, g_entities, net);
  if (local) g_boarding.capture(me, ss.my_id, *local, g_entities);

  // Fractional wall-clock cadence:30Hz even with quantized/uneven frame times,
  // no catch-up packet burst after a stall. This is snapshot rate, not GTA physics TPS.
  if (!active) { g_player_send_clock.reset(); g_rate = {}; }
  else {
    if (!g_rate.started) g_rate.started = true, g_rate.at = g_rate.last_tick = now;
    g_rate.max_gap = std::max(g_rate.max_gap, now - g_rate.last_tick);
    g_rate.last_tick = now;
    ++g_rate.ticks;
  }
  if (active && local && g_player_send_clock.due(now, g_cfg.realtime_hz)) {
    local->seq = ++g_seq;
    net.send_state(*local);
    ++g_rate.enqueued;
  }

  // Only players currently in the session count. Packets from a player who just left can
  // still be queued behind their "left" event; accepting them would resurrect a frozen
  // ghost of that player (and keep entities it owned from being reassigned).
  const auto in_session = [&ss](std::uint8_t id) {
    for (const auto& p : ss.players)
      if (p.id == id) return true;
    return false;
  };
  const auto role_of = [&ss](std::uint8_t id) {
    for (const auto& p : ss.players)
      if (p.id == id) return p.role;
    return net::Role::Coop;
  };
  for (auto it = g_remotes.begin(); it != g_remotes.end();) {
    if (!in_session(it->first)) {
      it->second.puppet.despawn();
      it = g_remotes.erase(it);
    } else {
      ++it;
    }
  }
  profile.mark(0);
  for (const auto& u : net.drain_states())
    if (in_session(u.id)) {
      remote(u.id).interp.push(u.state, u.arrival_ms);
      ++g_rate.received;
    }
  // Protocol v7 uses entity states for every car. Drain the legacy lane, but never
  // instantiate a second vehicle from it (headless tools may still emit it).
  net.drain_vehicles();

  // Everyone's position, for entity sim-ownership decisions (host).
  std::vector<sync::PlayerPos> positions;
  if (local) positions.push_back({ss.my_id, {local->x, local->y, local->z}});

  std::vector<RemoteStatus> remotes;
  std::vector<invasion::Player> inv_players; // for sync/invasion
  team_fire::tick(); // rounds we fired this frame (hits on player-ped partners)
  for (auto& [id, r] : g_remotes) {
    float dist = 0;
    bool owner_burning = false;
    // Invaders and the invaded are enemies: team fire is always on between them, whatever the setting says.
    const net::Role their_role = role_of(id);
    const bool enemy = invasion::hostile(ss.my_role, their_role);
    invasion::Player ip{id, their_role};
    ip.ped = r.puppet.ped();
    if (auto smp = r.interp.sample(now)) { // once per frame: sampling advances the timeline
      const n::Vector3 at{smp->x, smp->y, smp->z};
      owner_burning = (smp->flags & sync::PlayerState::kOnFire) != 0;
      positions.push_back({id, at});
      ip.known_pos = true, ip.pos = at;
      r.puppet.set_model(smp->model); // their real model (host: Niko); 0 -> configured fallback
      if (r.puppet.ensure(at)) {
        r.puppet.apply_outfit(*smp);
        character::on_puppet(id, r.puppet.ped());
        const bool down = (smp->flags & sync::PlayerState::kDowned) != 0;
        const auto claim = g_boarding.claim(id);
        const n::Vehicle veh = claim ? g_entities.vehicle_handle(claim->vehicle) : 0;
        ip.ped = r.puppet.ped(), ip.car = veh;
        if (veh) {
          r.pose.up(r.puppet.ped());
          g_entities.prepare_player_seat(claim->vehicle, claim->seat, r.puppet.ped());
          const bool same_pose_seat=smp->in_vehicle && smp->vehicle_id==claim->vehicle && smp->seat==claim->seat;
          r.puppet.sit_in(veh, claim->seat, claim->confirmed && same_pose_seat);
        } else if (smp->in_vehicle && r.puppet.in_vehicle()) {
          // Reliable seat-release may precede the delayed visual snapshot.
          // Hold the existing seat until the rendered owner actually exits;
          // never steer/walk an in-car pose through the car's chassis.
          r.pose.up(r.puppet.ped());
        } else {
          // On foot, or their car hasn't arrived here yet: follow their position on foot.
          if (r.puppet.in_vehicle()) r.puppet.leave_vehicle(at);
          if (down) {
            r.puppet.unlock_ragdoll();
            r.pose.update(r.puppet.ped(), now); // fall, then lie hurt where they are
          } else {
            r.pose.up(r.puppet.ped());
            r.puppet.mirror_body((smp->flags & sync::PlayerState::kRagdoll) != 0,
                                 (smp->flags & sync::PlayerState::kOnFire) != 0, now);
            if (activity_seats::owns(r.puppet.ped())) {
              // seated in the host's activity: its script moves and animates the puppet
            } else if (!melee_sync::playing(r.puppet.ped())) r.puppet.drive(*smp, now);
            else n::SetCharHeading(r.puppet.ped(), smp->heading); // a mirrored melee move runs; keep facing as they do
          }
        }
        if (!down || veh) r.puppet.apply_combat(*smp, now);
        r.puppet.show_health(smp->health);
        r.health = smp->health, r.weapon = smp->weapon, r.dead = (smp->flags & sync::PlayerState::kDead) != 0;
        r.wanted = smp->wanted;
        const bool police_active = sync::police::host_active() && their_role == net::Role::Coop && !r.dead;
        std::uint8_t native_wanted = 0;
        if (police_active && player_slots::police_wanted_increase(r.puppet.ped(), native_wanted))
          sync::police::observe_native_wanted(id, native_wanted, net);
        player_slots::police_interest(r.puppet.ped(), sync::police::wanted_for(id), police_active);
        r.vehicle_id = claim ? claim->vehicle : sync::kNoVehicle;
        r.downed = down;
        r.puppet.set_downed_marker(r.downed);
        {
          // Blips: invaders see the target (the host) and their own team; the invaded group sees its partners
          // (the setting) but not the invaders.
          bool blip = session_settings::current().partner_blips;
          if (ss.my_role == net::Role::Invader) blip = their_role == net::Role::Invader || id == net::kHostId;
          else if (their_role == net::Role::Invader) blip = false;
          r.puppet.apply_settings(enemy || session_settings::targeting_allowed(), blip,
                                  enemy || session_settings::damage_allowed());
        }
        {
          // ALLOW_LOCKON_TO_FRIENDLY_PLAYERS switched lock-on to players only (no NPCs) - IV multiplayer's
          // targeting. Keep it off; make sure it is off for anyone who ran the build that set it.
          static bool reset = false;
          if (!reset) n::invoke(0x362B5D1B, n::GetPlayerId(), false), reset = true;
        }
      }
      if (local) dist = std::hypot(smp->x - local->x, smp->y - local->y, smp->z - local->z);
    }
    // Our hits on their puppet go to them; they apply the damage to themselves.
    if (active && me) {
      std::uint16_t dmg = r.puppet.take_hits_from(me, !r.downed); // a downed copy keeps its pose
      std::uint32_t weapon = local ? local->weapon : 0;
      if (r.puppet.is_player_ped() && !r.puppet.engine_damageable()) {
        const team_fire::Hit hit = team_fire::hits_on(r.puppet.ped());
        if (hit.amount) dmg = static_cast<std::uint16_t>(dmg + hit.amount), weapon = hit.weapon;
      }
      if (!dmg && r.puppet.is_player_ped() && team_fire::fire_hit(r.puppet.ped(), owner_burning))
        dmg = team_fire::fire_damage(), weapon = team_fire::kWeaponFire;
      if (dmg && (enemy || session_settings::damage_allowed())) {
        net.send_game(sync::encode_damage({sync::DamageTarget::Player, id, dmg, weapon}), true);
        log::info("Hit player #{} '{}' for {} (weapon {})", id, r.name, dmg, weapon);
      }
    }
    const auto& st = r.interp.stats();
    const unsigned frames = st.interpolated + st.extrapolated;
    std::uint32_t rtt = 0;
    for (const auto& p : ss.players)
      if (p.id == id) rtt = p.rtt_ms;
    remotes.push_back({id, r.name, rtt, r.puppet.spawned(),
                       frames ? 100.0f * static_cast<float>(st.extrapolated) / static_cast<float>(frames) : 0.0f,
                       dist, r.puppet.phase(), r.puppet.error_m(), r.puppet.snaps(), r.health, r.weapon, r.dead,
                       r.wanted});
    ip.dead = r.dead, ip.downed = r.downed;
    inv_players.push_back(ip);
  }

  // Combat: damage our player took from a puppet's local bullets is undone; the shooter
  // reports the real hit (which arrives as a Damage message below).
  if (active && me) {
    bool by_puppet = false;
    for (const auto& [id, r] : g_remotes)
      if (r.puppet.ped() && n::HasCharBeenDamagedByChar(me, r.puppet.ped())) by_puppet = true;
    if (by_puppet && g_my_last_health) {
      n::SetCharHealth(me, g_my_last_health);
      n::ClearCharLastDamageEntity(me);
    }
  }

  // Networked entities (M4) and combat messages (M5).
  profile.mark(1);
  if (active) {
    process_pending_spawn(me);
    const bool is_invader = ss.my_role == net::Role::Invader;
    // Capture physical hits BEFORE posing followers or processing a newer HP
    // snapshot. NPC hits use reliable, serialised host arbitration (message82).
    vehicle_props::collect_damage(true,g_entities,net);
    for (const auto& hit : g_entities.collect_hits(me, ss.my_id, g_was_host, net)) {
      net.send_game(sync::encode_damage(hit), true);
      log::info("Hit vehicle entity {} for {}", hit.target, hit.amount);
    }
    profile.mark(2);
    for (const auto& m : net.drain_game()) {
      if (!in_session(m.from)) continue;
      if (sync::police::is_msg(m.data)) {
        sync::police::on_message(m, g_was_host, net);
        continue;
      }
      if (sync::is_seat_message(m.data)) {
        g_boarding.on_message(m, g_was_host, ss.my_id, g_entities, net);
        continue;
      }
      if (!in_session(m.from)) continue;
      if (episode_sync::is_msg(m.data)) {
        episode_sync::on_message(m, ss.mode == net::Mode::Hosting);
        continue;
      }
      if (invasion::is_msg(m.data)) {
        invasion::on_message(m);
        continue;
      }
      // Invaders take no part in the host's story: its objectives, text, blips, payouts, cutscenes, scenes,
      // sounds, radio and regroups are dropped. The world itself (entities, vehicles, players) still arrives.
      if (is_invader && (story::is_story_msg(m.data) || story::sounds::is_msg(m.data) || story::pickups::is_msg(m.data) ||
                         story::scene_cam::is_msg(m.data) || story::fx::is_msg(m.data) ||
                         story::npc_anims::is_msg(m.data) || regroup::is_msg(m.data) || radio_sync::is_msg(m.data) ||
                         drunk_sync::is_msg(m.data) || bowling_sync::is_msg(m.data) ||
                         player_mirror::is_msg(m.data) || race_sync::is_msg(m.data) ||
                         activity_seats::is_msg(m.data) || activities::darts::is_msg(m.data) ||
                         activities::races::is_msg(m.data)))
        continue;
      if (melee_sync::is_msg(m.data)) {
        const auto it = g_remotes.find(m.from);
        melee_sync::on_message(m, ss.my_id, it != g_remotes.end() ? it->second.puppet.ped() : 0);
        continue;
      }
      if (regroup::is_msg(m.data)) {
        regroup::on_message(m);
        continue;
      }
      if (scream::is_msg(m.data)) {
        if (auto it = g_remotes.find(m.from); it != g_remotes.end()) scream::on_message(m, it->second.puppet.ped());
        continue;
      }
      if (drunk_sync::is_msg(m.data)) {
        drunk_sync::on_message(m);
        continue;
      }
      if (player_mirror::is_msg(m.data)) {
        player_mirror::on_message(m);
        continue;
      }
      if (race_sync::is_msg(m.data)) {
        race_sync::on_message(m);
        continue;
      }
      if (activity_seats::is_msg(m.data)) {
        activity_seats::on_message(m);
        continue;
      }
      if (activities::darts::is_msg(m.data)) {
        activities::darts::on_message(m);
        continue;
      }
      if (activities::races::is_msg(m.data)) {
        activities::races::on_message(m);
        continue;
      }
      if (bowling_sync::is_msg(m.data)) {
        bowling_sync::on_message(m);
        continue;
      }
      if (story::sounds::is_msg(m.data)) {
        if (m.from == net::kHostId) story::sounds::client_apply(m.data, g_entities);
        continue;
      }
      if (character::is_msg(m.data)) {
        character::on_message(m);
        continue;
      }
      if (session_settings::is_msg(m.data)) {
        session_settings::on_message(m);
        continue;
      }
      if (story::pickups::is_msg(m.data)) {
        story::pickups::on_message(m, ss.mode == net::Mode::Hosting);
        continue;
      }
      if (vehicle_props::is_msg(m.data)) {
        vehicle_props::on_message(m,g_entities,net);
        continue;
      }
      if (radio_sync::is_msg(m.data)) {
        radio_sync::on_message(m);
        continue;
      }
      if (ped_looks::is_msg(m.data)) {
        ped_looks::on_message(m);
        continue;
      }
      if (downed::is_msg(m.data)) {
        downed::on_message(m, ss.my_id);
        continue;
      }
      const auto msg = sync::decode_entity_msg(m.data);
      if (msg && msg->type == sync::GameMsg::Damage) {
        const auto& d = msg->damage;
        if (d.kind == sync::DamageTarget::Player && d.target == ss.my_id && me && !n::IsCharDead(me) &&
            (session_settings::damage_allowed() || invasion::hostile(ss.my_role, role_of(m.from)))) {
          const std::uint32_t h = n::GetCharHealth(me);
          const std::uint32_t left = h > d.amount ? h - d.amount : 0;
          n::SetCharHealth(me, downed::floor_health(left));
          if (d.weapon <= 3) { // a melee hit: stagger
            const auto attacker = g_remotes.find(m.from);
            melee_sync::react_to_melee(attacker != g_remotes.end() ? attacker->second.puppet.ped() : 0);
          }
          if (d.weapon == team_fire::kWeaponFire && !n::invoke<bool>(0x358E21C5, me)) // IS_CHAR_ON_FIRE
            n::invoke(0x5FB31295, me); // START_CHAR_FIRE: we burn from here on (the engine does the rest)
          if (d.weapon == team_fire::kWeaponVehicle || d.weapon == team_fire::kWeaponExplosion)
            n::invoke(0x1A0F56C5, me, 0, 2000, 1, 1, 1, 0); // knocked over (SWITCH_PED_TO_RAGDOLL)
          log::info("Took {} damage from player #{} (weapon {}), health {} -> {}", d.amount, m.from, d.weapon, h,
                    h > d.amount ? h - d.amount : 0);
        } else if (d.kind == sync::DamageTarget::Entity) {
          g_entities.apply_damage(d,m.from,net);
        }
        continue;
      }
      if (attach_sync::is_msg(m.data)) {
        attach_sync::on_message(m, g_entities);
        continue;
      }
      if (story::scene_cam::is_msg(m.data)) {
        if (m.from == net::kHostId) story::scene_cam::client_apply(m.data);
        continue;
      }
      if (story::fx::is_msg(m.data)) {
        story::fx::client_on_message(m);
        continue;
      }
      if (story::npc_anims::is_msg(m.data)) {
        if (m.from == net::kHostId) story::npc_anims::client_apply(m.data, g_entities);
        continue;
      }
      if (story::client_on_message(m, g_entities)) continue; // story text/blips from the host
      g_entities.on_message(m, ss.my_id, g_was_host, net);
    }
    profile.mark(3);
    // Story (M6): the host sends what its story scripts did this frame; clients retry
    // blips whose entity copy wasn't there yet.
    story::host_tick(g_was_host, net, g_entities);
    ped_looks::host_tick(g_was_host, net, g_entities);
    if (!g_was_host) {
      const auto host_remote = g_remotes.find(net::kHostId);
      if (!is_invader) story::client_tick(g_entities, host_remote != g_remotes.end() ? host_remote->second.puppet.ped() : 0);
      ped_looks::client_tick(g_entities);
    }
    {
      // Invasions: the host's window; an invader's spawn and hunt.
      invasion::Frame inv;
      inv.in_session = true, inv.hosting = g_was_host, inv.my_id = ss.my_id, inv.my_role = ss.my_role;
      inv.ready = is_invader && g_client_mode && !g_restore_pending;
      for (const auto& p : ss.players)
        if (p.id == net::kHostId) inv.host_name = p.name;
      inv.players = std::move(inv_players);
      invasion::tick(inv, net);
      if (auto why = invasion::take_leave()) {
        log::info("Leaving the invasion: {}", *why);
        net.leave();
        steam_relay::stop();
        steam::leave_lobby();
        phone::notify(*why);
      }
      // The Steam lobby advertises the window (a lobby made after it opened is caught up here).
      if (g_was_host && steam::available() && invasion::open() != g_lobby_flag) {
        g_lobby_flag = invasion::open();
        steam::set_lobby_open(g_lobby_flag);
      }
    }
    g_entities.player_ped = [my_id = ss.my_id](std::uint8_t id) -> n::Ped {
      if (id == my_id) return sync::capture_ped();
      const auto it = g_remotes.find(id);
      return it != g_remotes.end() ? it->second.puppet.ped() : 0;
    };
    attach_sync::host_tick(g_was_host, net, g_entities);
    if (!g_was_host) attach_sync::client_tick(g_entities);
    sync::ambient::tick(now, true, g_was_host, session_settings::current().ambient_sync, ss.my_id, positions,
                        g_entities, net);
    profile.mark(4);
    g_entities.tick(now, ss.my_id, g_was_host, positions, net);
    profile.mark(5);
    vehicle_props::tick(true, g_was_host, g_entities, net);
    profile.mark(6);
  }
  if (!active) {
    invasion::Frame none;
    invasion::tick(none, net); // closes the window
    g_lobby_flag = false;
  }
  if (!active) story::host_tick(false, net, g_entities), ped_looks::host_tick(false, net, g_entities); // no session: capture stays off
  if (!active) vehicle_props::tick(false, false, g_entities, net);
  if (!active) sync::ambient::tick(now, false, false, false, 0, {}, g_entities, net); // restores density
  sync::police::update_blips(active,g_was_host,session_settings::current().ambient_sync,g_entities,net);
  if (me) g_my_last_health = n::GetCharHealth(me);
  const auto entities = g_entities.status();
  static std::uint32_t last_elog = now;
  if (!entities.empty() && now - last_elog >= 10000) {
    last_elog = now;
    for (const auto& e : entities)
      log::info("Entity {} ({}): sim owner #{}{}, at {:.1f} {:.1f} {:.1f}, {} migrations, RX {:.1f} Hz, age {} ms, extrap {:.1f}%", e.id,
                e.type == sync::EntityType::Ped ? "ped" : "vehicle", e.sim_owner, e.live ? " (live here)" : "", e.x,
                e.y, e.z, e.migrations, e.receive_hz, e.packet_age_ms, e.extrapolated_pct);
  }

  static std::uint32_t last_log = now;
  if (!remotes.empty() && now - last_log >= 10000) {
    last_log = now;
    for (const auto& r : remotes)
      log::info("Remote #{} '{}': {} err {:.1f} m, {} snaps, {:.1f} m away, extrap {:.1f}%, hp {}{}, weapon {}, "
                "wanted {}",
                r.id, r.name, r.action, r.error_m, r.snaps, r.distance_m, r.extrapolated_pct, r.health,
                r.dead ? " (DEAD)" : "", r.weapon, r.wanted);
  }

  std::vector<sync::RemoteVehicleStatus> vehicles;
  for (const auto& e : entities)
    if (e.type == sync::EntityType::Vehicle && !e.live)
      vehicles.push_back({e.id,e.sim_owner,e.spawned,e.error_m,e.snaps,e.gain,e.blocked,e.steer,e.traffic_playback,e.traffic_rebases});
  static std::uint32_t last_vlog = now;
  if (!vehicles.empty() && now - last_vlog >= 10000) {
    last_vlog = now;
    for (const auto& v : vehicles)
      log::info("Remote vehicle 0x{:08X} (owner #{}): {} err {:.1f} m, {} snaps, gain {:.3f}, steer {:+.2f}{}, mode {} rebases {}",
                v.vehicle_id,v.owner,v.spawned ? "spawned" : "loading",v.error_m,v.snaps,v.gain,v.steer,
                v.blocked ? ", BLOCKED" : "",v.traffic_playback ? "trajectory" : "physics",v.traffic_rebases);
  }

  if (active && g_rate.started && now - g_rate.at >= 5000) {
    const float seconds = static_cast<float>(now - g_rate.at) / 1000.0f;
    g_rate.enqueue_hz = g_rate.enqueued / seconds;
    g_rate.receive_hz = g_rate.received / seconds;
    g_rate.tick_hz = g_rate.ticks / seconds;
    g_rate.shown_gap = g_rate.max_gap;
    log::info("Realtime: target {} Hz, player enqueue {:.1f}/s, receive(sum) {:.1f}/s, game ticks {:.1f}/s, max gap {} ms",
              g_cfg.realtime_hz, g_rate.enqueue_hz, g_rate.receive_hz, g_rate.tick_hz, g_rate.shown_gap);
    g_rate.at = now;
    g_rate.ticks = g_rate.enqueued = g_rate.received = g_rate.max_gap = 0;
  }
  std::lock_guard lock(g_status_mutex);
  g_status.session = ss;
  g_status.state_enqueue_hz = g_rate.enqueue_hz;
  g_status.state_receive_hz = g_rate.receive_hz;
  g_status.game_tick_hz = g_rate.tick_hz;
  g_status.max_tick_gap_ms = g_rate.shown_gap;
  g_status.last_game_tick_ms = now;
  g_status.remotes = std::move(remotes);
  g_status.vehicles = vehicles;
  g_status.entities = entities;
  g_status.recording = net.recording();
  g_status.recording_ms = g_status.recording ? now - g_record_started_ms : 0;
  g_status.story_messages = story::status().messages;
}

Status status() {
  std::lock_guard lock(g_status_mutex);
  return g_status;
}

bool host() {
  if (session().status().mode != net::Mode::Idle) return session().status().mode == net::Mode::Hosting;
  if (!session().host(g_cfg.port, g_cfg.name, g_cfg.bind_address)) {
    log::error("Hosting failed: {}", session().status().last_error);
    return false;
  }
  log::info("Hosting on UDP {} as '{}' (mission runner)", g_cfg.port, g_cfg.name);
  return true;
}

bool join(const std::string& address) {
  if (session().status().mode != net::Mode::Idle) return false;
  if (!session().join(address, g_cfg.port, g_cfg.name)) {
    log::error("Joining failed: {}", session().status().last_error);
    return false;
  }
  log::info("Joining {}:{} as '{}' (self-test)", address, g_cfg.port, g_cfg.name);
  return true;
}

natives::Ped puppet_ped(std::uint8_t id) {
  const auto it = g_remotes.find(id);
  return it != g_remotes.end() ? it->second.puppet.ped() : 0;
}

natives::Vehicle puppet_vehicle(std::uint8_t id) {
  const auto it = g_remotes.find(id);
  if (it == g_remotes.end() || it->second.vehicle_id == sync::kNoVehicle) return 0;
  return g_entities.vehicle_handle(it->second.vehicle_id);
}

void leave() {
  if (session().status().mode == net::Mode::Idle) return;
  log::info("Leaving session (self-test)");
  session().leave();
}

bool start_recording(const std::string& path) {
  if (session().recording()) session().stop_recording();
  if (!session().start_recording(path)) return false;
  log::info("Recording session to {}", path);
  g_record_started_ms = net::steady_ms();
  return true;
}

void stop_recording() {
  if (session().recording()) session().stop_recording(), log::info("Recording stopped");
}

} // namespace ivc::coop
