#include "sync/puppet.h"
#include "game/weapon_probe.h"
#include "sync/shot_policy.h"
#include "sync/downed.h"
#include "sync/player_motion_policy.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "game/player_slots.h"

namespace ivc::sync {
namespace n = natives;
namespace {
constexpr std::uint32_t kUnlockRagdoll = 0x2F2F51E9, kIsPedRagdoll = 0x3E251ADE, kSwitchPedToRagdoll = 0x1A0F56C5,
                        kAllowReactionAnims = 0x0FEA6230,
                        kClearCharTasksImmediately = 0x3C116620, kIsCharGettingUp = 0x4A906237, kIsCharOnFire = 0x358E21C5, kStartCharFire = 0x5FB31295, kExtinguishCharFire = 0x5D786EEE,
                        kStartPtfxOnPed = 0x381C1F1C, kRemovePtfxFromPed = 0x2FC9782A;

// Tuning for animated mode.
constexpr float kSnapDist = 5.0f;       // m of horizontal error before we teleport
constexpr float kSnapDz = 4.0f;         // m of vertical error before we teleport (floors, falls)
constexpr std::uint32_t kAnimReleaseMs = 700; // target walking this long ends a held scripted animation
constexpr float kSettleDist = 0.6f;     // m: standing remote, but we're not on the spot yet
constexpr float kWalkMax = 2.5f;        // m/s: walk below, run above
constexpr float kRunMax = 5.5f;         // m/s: run below, sprint above
constexpr float kCatchUpDist = 2.0f;    // m behind: move one gait faster
constexpr float kLeadSeconds = 0.6f;    // aim this far ahead along the remote's velocity
constexpr float kRegoalDist = 0.75f;    // m the goal must move before we reissue the task
constexpr std::uint32_t kReissueMs = 300;
constexpr float kTurnThresholdDeg = 15.0f;
constexpr std::uint32_t kPartnerBlipColour = 2;

float angle_diff(float a, float b) { return std::fabs(std::fmod(a - b + 540.0f, 360.0f) - 180.0f); }

n::MoveState faster(n::MoveState m) {
  return m == n::MoveState::Walk ? n::MoveState::Run : n::MoveState::Sprint;
}

} // namespace

void Puppet::adopt(n::Ped ped) {
  ped_ = ped, adopted_ = true, animated_ = true, is_player_ped_ = false;
  dead_ = false, weapon_ = 0, have_shots_ = false, vehicle_ = entry_vehicle_ = 0, seat_ = -1;
  entry_since_ = exit_since_ = 0;
  action_ = Action::None, mirroring_ragdoll_ = false;
  n::SetBlockingOfNonTemporaryEvents(ped_, true);
  n::SetCharKeepTask(ped_, true);
  n::SetPedDontDoEvasiveDives(ped_, true);
  // NPC copies must receive local impacts: collect_hits forwards their damage
  // to the authority. Player-copy knockdown suppression must NOT apply here.
  n::SetDontActivateRagdollFromPlayerImpact(ped_, false);
  n::SetCharWillMoveWhenInjured(ped_, true);
  n::invoke(kUnlockRagdoll, ped_, true);
  n::invoke(kAllowReactionAnims, ped_, true);
  ragdoll_locked_ = false;
  phase_ = "adopted";
}

bool Puppet::ensure(const n::Vector3& at) {
  if (adopted_) return ped_ && n::DoesCharExist(ped_);
  if (ped_ && n::DoesCharExist(ped_)) return true;
  if (ped_) {
    log::warn("Puppet ped {} vanished; respawning", ped_);
    player_slots::release(ped_);
    ped_ = 0;
    blip_ = 0; // the game removes blips attached to deleted peds
    targetable_ = true, settings_applied_ = false;
  }
  model_ = model_override_ ? model_override_ : n::GetHashKey(model_name_.c_str());
  n::RequestModel(model_);
  if (!n::HasModelLoaded(model_)) {
    phase_ = "loading model";
    return false;
  }
  // A player ped (an extra player slot) reacts to hits like a player; only it can wear the protagonist
  // model. Out of slots, other models fall back to an ordinary ped.
  ped_ = animated_ ? player_slots::acquire(at, 0.0f, model_) : 0;
  is_player_ped_ = ped_ != 0;
  if (is_player_ped_) settle_until_ms_ = GetTickCount() + 500;
  if (!ped_ && model_ == player_slots::kProtagonistModel) {
    phase_ = "no player slot";
    return false;
  }
  if (!ped_) {
    ped_ = n::CreateChar(n::kPedTypeCivMale, model_, at);
    n::MarkModelAsNoLongerNeeded(model_);
    if (!ped_) {
      phase_ = "CREATE_CHAR failed";
      return false;
    }
  }
  n::SetBlockingOfNonTemporaryEvents(ped_, true);
  n::invoke(0x2E5C36C0 /* SET_CHAR_CANT_BE_DRAGGED_OUT */, ped_, true);
  // Not invincible (hits must register so we can report them), but on a big health buffer
  // that is refilled every frame, so a local hit can never kill it: only its owner decides.
  // A player ped takes no damage from us (team_fire detects our hits), so it carries the partner's real
  // health (a player's 100..200) and its lock-on health bar reads like a player's. An ordinary ped can be
  // hurt here, so it sits on a big buffer refilled every frame.
  const std::uint32_t max_health = is_player_ped_ ? 200 : kPuppetHealthBuffer;
  n::SetCharMaxHealth(ped_, max_health);
  n::SetCharHealth(ped_, max_health);
  shown_health_ = max_health;
  n::SetCharAccuracy(ped_, 100); // its shots go where the remote player aimed
  dead_ = false, weapon_ = 0, have_shots_ = false, outfit_applied_ = false;
  if (animated_) {
    // A real, physical ped that walks on the ground and keeps the tasks we give it.
    n::SetCharKeepTask(ped_, true);
    n::SetPedDontDoEvasiveDives(ped_, true);
    n::SetDontActivateRagdollFromPlayerImpact(ped_, true);
    n::SetCharWillMoveWhenInjured(ped_, true);
    // Hits don't knock a partner over here; they ragdoll when their owner does (mirror_body). A player
    // ped already shrugs off hits like a player; an ordinary ped is ragdoll-locked and has its reaction
    // anims off (and take_hits_from cancels canned knockdowns).
    mirroring_ragdoll_ = false;
    if (!is_player_ped_) {
      n::invoke(kUnlockRagdoll, ped_, false);
      n::invoke(kAllowReactionAnims, ped_, false);
      ragdoll_locked_ = true;
    } else {
      ragdoll_locked_ = false;
    }
  } else {
    n::SetCharCollision(ped_, false);
    n::FreezeCharPosition(ped_, true);
  }
  blip_ = n::AddBlipForChar(ped_);
  blip_visible_ = true;
  // Friendly green (IV: 1 red, 2 green, 3 blue, 5 yellow), not the default red that reads
  // as an enemy and not blue/yellow, which missions use for targets and destinations.
  if (blip_) n::ChangeBlipColour(blip_, kPartnerBlipColour);
  downed_marker_ = false;
  action_ = Action::None;
  phase_ = "spawned";
  log::info("Puppet spawned: ped {} model {} (0x{:08X}), {}", ped_, model_override_ ? "(peer's)" : model_name_.c_str(), model_,
            animated_ ? "animated" : "frozen");
  return true;
}

void Puppet::snap_to(const PlayerState& t) {
  n::SetCharCoordinatesNoOffset(ped_, {t.x, t.y, t.z});
  n::SetCharHeading(ped_, t.heading);
  action_ = Action::None; // the teleport cancels whatever we were doing
  ++snaps_;
}

void Puppet::hold_scripted_anim(bool on, bool ignore_motion) {
  anim_hold_ = on, anim_hold_ignores_motion_ = on && ignore_motion, anim_move_since_ = 0;
  action_ = Action::None; // whatever comes next (stand, walk) is issued afresh
}

void Puppet::mirror_body(bool ragdoll, bool on_fire, std::uint32_t now_ms) {
  if (!ped_ || dead_ || !n::DoesCharExist(ped_)) return;
  const bool is_ragdoll = n::invoke<bool>(kIsPedRagdoll, ped_);
  if (ragdoll) {
    // Keep it down for as long as the owner is; re-trigger when the engine stands it up.
    if (!mirroring_ragdoll_ || (!is_ragdoll && now_ms - ragdoll_since_ > 300)) {
      n::invoke(kUnlockRagdoll, ped_, true);
      n::invoke(kSwitchPedToRagdoll, ped_, 0, 1500, 1, 1, 1, 0);
      mirroring_ragdoll_ = true, ragdoll_locked_ = false, ragdoll_since_ = now_ms;
    }
  } else if (mirroring_ragdoll_ || (!ragdoll_locked_ && !is_player_ped_)) {
    if (!is_ragdoll) {
      if (!is_player_ped_ && !adopted_) n::invoke(kUnlockRagdoll, ped_, false), ragdoll_locked_ = true;
      mirroring_ragdoll_ = false;
    }
  }
  mirror_fire(on_fire, now_ms);
}

// Flames on the copy while its owner burns. START_CHAR_FIRE is the real thing; if the engine refuses it for
// a player ped or puts it out again straight away (we see that as not burning shortly after a start), we draw
// the burning-prop particle effect from the game's scripts on the ped instead. Only fire we started is put out:
// a copy lit by our own molotov is left to burn (team_fire reports that to the owner). Fire damage on the copy
// is undone like any other (take_hits_from refills it; downed.cpp floors copies above 100).
void Puppet::mirror_fire(bool on_fire, std::uint32_t now_ms) {
  const bool burning = n::invoke<bool>(kIsCharOnFire, ped_);
  if (on_fire) {
    if (burning) {
      fire_failed_ = 0; // lit (by us or the engine): the real effect works
    } else if (now_ms - fire_try_ms_ > 400) {
      if (fire_started_ && ++fire_failed_ >= 2 && !fire_fx_) {
        // START_PTFX_ON_PED: name, ped, offset xyz, rotation xyz, flags (the scripts pass 1.0f as bits here)
        fire_fx_ = n::invoke<std::uint32_t>(kStartPtfxOnPed, "fire_hotdog_blaze", ped_, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                            0.0f, 1065353216u);
        log::info("Puppet: START_CHAR_FIRE didn't hold on the copy; using the fire particle effect");
      }
      fire_try_ms_ = now_ms;
      n::invoke(kStartCharFire, ped_);
      fire_started_ = true;
    }
  } else {
    if (fire_started_ && burning) n::invoke(kExtinguishCharFire, ped_);
    fire_started_ = false, fire_failed_ = 0;
    if (fire_fx_) n::invoke(kRemovePtfxFromPed, ped_), fire_fx_ = 0;
  }
}

void Puppet::unlock_ragdoll() {
  if (!ped_ || !ragdoll_locked_) return;
  n::invoke(kUnlockRagdoll, ped_, true);
  ragdoll_locked_ = false;
}

void Puppet::drive(const PlayerState& t, std::uint32_t now_ms) {
  if (!ped_) return;
  if (t.flags & PlayerState::kDead) {phase_="owner dead";return;}
  if (exit_since_ && n::IsCharInAnyCar(ped_)) { phase_ = "leaving vehicle"; return; }
  if (exit_since_) vehicle_ = entry_vehicle_ = 0, entry_since_ = exit_since_ = 0;
  if (settle_until_ms_ && static_cast<std::int32_t>(GetTickCount() - settle_until_ms_) < 0) {
    phase_ = "settling slot";
    return;
  }
  if (settle_until_ms_) {
    // Recycled slots were parked hidden/frozen. Thaw only after the factory's
    // settling window; moving them in the acquisition frame is unsafe.
    n::FreezeCharPosition(ped_, false);
    n::SetCharCollision(ped_, true);
    n::SetCharVisible(ped_, true);
    settle_until_ms_ = 0;
  }
  if (mirroring_ragdoll_ || (!ragdoll_locked_ && n::invoke<bool>(kIsPedRagdoll, ped_))) {
    phase_ = "ragdoll";
    return; // tasks would fight the ragdoll; it gets up when the owner does
  }
  if (!animated_) {
    n::SetCharCoordinatesNoOffset(ped_, {t.x, t.y, t.z});
    n::SetCharHeading(ped_, t.heading);
    phase_ = "frozen";
    return;
  }
  drive_animated(t, now_ms);
}

void Puppet::drive_animated(const PlayerState& t, std::uint32_t now_ms) {
  if (dead_) return;
  const n::Vector3 cur = n::GetCharCoordinates(ped_);
  const float dx = t.x - cur.x, dy = t.y - cur.y;
  error_m_ = std::hypot(dx, dy);

  if (error_m_ > kSnapDist || std::fabs(t.z - cur.z) > kSnapDz) {
    snap_to(t);
    phase_ = "snapped";
    return;
  }

  const float speed = std::hypot(t.vx, t.vy);
  const float still_speed=replica_still_speed(adopted_); // do not turn slow analogue/crouch walking into stop/start

  // A scripted animation owns the ped until the target really walks off.
  if (anim_hold_) {
    if (speed < still_speed) anim_move_since_ = 0;
    else if (!anim_move_since_) anim_move_since_ = now_ms ? now_ms : 1;
    if (!anim_hold_ignores_motion_ && anim_move_since_ && now_ms - anim_move_since_ >= kAnimReleaseMs) {
      hold_scripted_anim(false);
    } else {
      phase_ = "scripted anim";
      return;
    }
  }

  // Standing with a gun up: the aim task (apply_combat) owns the ped; don't fight it.
  if ((t.flags & PlayerState::kAiming) && t.weapon && speed < still_speed && error_m_ < kSettleDist) {
    motor_history_=false;motor_ratio_=1;
    phase_ = "aiming";
    return;
  }

  // --- remote player is standing still ---
  if (speed < still_speed) {
    motor_history_=false;motor_ratio_=1;
    n::SetCharMoveAnimSpeedMultiplier(ped_, 1.0f);
    if (error_m_ > kSettleDist) {
      // Walk the last bit onto their spot.
      if (action_ != Action::Moving || now_ms - last_issue_ms_ > kReissueMs) {
        n::TaskGoStraightToCoord(ped_, {t.x, t.y, t.z}, n::MoveState::Walk, 2000);
        action_ = Action::Moving, move_ = n::MoveState::Walk, last_issue_ms_ = now_ms;
      }
      phase_ = "settling";
      return;
    }
    if (!adopted_ && (t.flags&PlayerState::kDucking)) {
      // Do not repeatedly destroy duck locomotion just to turn a stationary
      // crouching player by a few degrees. End our old movement once only.
      if (action_!=Action::Standing) n::ClearCharTasks(ped_);
      if (action_!=Action::Standing || angle_diff(t.heading,last_heading_)>3.0f) {
        n::SetCharHeading(ped_,t.heading);last_heading_=t.heading;
      }
      action_=Action::Standing;
    } else if (action_ != Action::Standing || angle_diff(t.heading, last_heading_) > (adopted_ ? kTurnThresholdDeg : 3.0f)) {
      n::ClearCharTasks(ped_);
      n::TaskAchieveHeading(ped_, t.heading);
      action_ = Action::Standing, last_heading_ = t.heading;
    }
    phase_ = "standing";
    return;
  }

  // --- remote player is moving: pick the gait from their speed ---
  n::MoveState ms = speed < kWalkMax ? n::MoveState::Walk : speed < kRunMax ? n::MoveState::Run : n::MoveState::Sprint;
  if (!adopted_ && t.render_gait>=1 && t.render_gait<=3)
    ms=t.render_gait==1 ? n::MoveState::Walk : t.render_gait==2 ? n::MoveState::Run : n::MoveState::Sprint;
  if (!adopted_ && (t.flags&PlayerState::kDucking)) ms=n::MoveState::Walk;
  else if (error_m_ > kCatchUpDist && ms != n::MoveState::Sprint) ms = faster(ms);

  // Aim ahead along their velocity, so the task never runs out before we refresh it.
  const float lead=adopted_ ? kLeadSeconds : player_lookahead_m(speed,false)/speed;
  const n::Vector3 goal{t.x + t.vx * lead, t.y + t.vy * lead, t.z};
  const bool continuing=action_==Action::Moving && ms==move_;
  const float goal_moved = std::hypot(goal.x - last_goal_.x, goal.y - last_goal_.y);
  // Every reissue restarts the task (and, for the aiming one, its aim-up animation), so the
  // aiming variant aims further ahead and is refreshed much less eagerly.
  const bool aiming = (t.flags & PlayerState::kAiming) && t.weapon;
  const n::Vector3 aim{t.ax, t.ay, t.az};
  const float regoal = aiming ? 2.5f : kRegoalDist;
  const std::uint32_t reissue = aiming ? 1200 : kReissueMs;
  const float aim_moved = std::hypot(aim.x - last_aim_.x, aim.y - last_aim_.y, aim.z - last_aim_.z);
  if (action_ != Action::Moving || ms != move_ || goal_moved > regoal || now_ms - last_issue_ms_ > reissue ||
      aiming != moving_aimed_ || (aiming && aim_moved > 3.0f)) {
    if (aiming) { // gun up while moving: walk/run and aim at their aim point at the same time
      const float aim_lead=adopted_ ? 1.5f : player_lookahead_m(speed,true)/speed;
      const n::Vector3 far_goal{t.x + t.vx * aim_lead, t.y + t.vy * aim_lead, t.z};
      n::TaskGoToCoordWhileAiming(ped_, far_goal, ms, aim);
      last_aim_ = aim;
    } else {
      n::TaskGoStraightToCoord(ped_, goal, ms, 2000);
    }
    action_ = Action::Moving, move_ = ms, last_goal_ = goal, last_issue_ms_ = now_ms, moving_aimed_ = aiming;
  }

  // Fine speed match: hurry if the true position is ahead of us along the direction of
  // travel, ease off if we've overtaken it.
  const float along = (dx * t.vx + dy * t.vy) / speed;
  if (adopted_) n::SetCharMoveAnimSpeedMultiplier(ped_,std::clamp(1.0f+along*0.15f,0.8f,1.3f));
  else {
    if (!continuing || !motor_history_) {
      motor_history_=false;
      motor_ratio_=player_motor_start(speed,ms==n::MoveState::Walk ? 1.5f : ms==n::MoveState::Run ? 3.5f : 6.5f);
    }
    const float dt=static_cast<float>(now_ms-motor_time_)/1000.0f;
    if (motor_history_ && dt>0) {
      const float observed=((cur.x-motor_position_.x)*t.vx+(cur.y-motor_position_.y)*t.vy)/(speed*dt);
      motor_ratio_=player_motor_step(motor_ratio_,speed,along,observed,dt);
    }
    motor_position_=cur;motor_time_=now_ms;motor_history_=true;
    n::SetCharMoveAnimSpeedMultiplier(ped_,motor_ratio_);
  }

  phase_ = ms == n::MoveState::Walk ? "walking" : ms == n::MoveState::Run ? "running" : "sprinting";
}

bool Puppet::sit_in(n::Vehicle vehicle, std::int8_t seat, bool committed) {
  if (!ped_ || !vehicle || !n::DoesVehicleExist(vehicle) || seat < -1 || seat >= 8) return false;
  if (settle_until_ms_ && static_cast<std::int32_t>(GetTickCount() - settle_until_ms_) < 0) return false;
  if (settle_until_ms_) {
    n::FreezeCharPosition(ped_, false);
    n::SetCharCollision(ped_, true);
    n::SetCharVisible(ped_, true);
    settle_until_ms_ = 0;
  }
  if (seat >= 0 && static_cast<std::uint32_t>(seat) >= n::GetMaximumNumberOfPassengers(vehicle)) return false;
  const n::Ped occupant = seat == n::kDriverSeat ? n::GetDriverOfCar(vehicle)
      : n::GetCharInCarPassengerSeat(vehicle, static_cast<std::uint32_t>(seat));
  if (occupant == ped_) {
    vehicle_ = vehicle, seat_ = seat;
    entry_vehicle_ = 0, entry_since_ = exit_since_ = 0;
    phase_ = seat == n::kDriverSeat ? "driving" : "passenger";
    return true; // verify the actual seat, not just a cached car handle
  }
  if (occupant) {
    phase_ = "seat occupied";
    return false; // never warp a network copy over the real local driver/passenger
  }
  const auto local = n::GetPlayerChar(n::GetPlayerId());
  if (adopted_ && local && n::DoesCharExist(local) && n::invoke<bool>(0x5C8C2E39 /* IS_CHAR_GETTING_IN_TO_A_CAR */, local)) {
    n::Vehicle entering = 0;
    n::invoke(0x1B067237 /* GET_CAR_CHAR_IS_USING */, local, &entering);
    if (!entering) n::invoke(0x20430265 /* GET_VEHICLE_PLAYER_WOULD_ENTER */, n::GetPlayerId(), &entering);
    if (entering == vehicle) {
      phase_ = "local entry in progress";
      return false; // an ejected NPC must not warp back while the native carjack is finishing
    }
  }
  const auto now = GetTickCount();
  if (animated_ && !adopted_ && !committed) {
    if (entry_vehicle_ != vehicle || entry_seat_ != seat) {
      entry_vehicle_ = vehicle, entry_seat_ = seat, entry_since_ = now, exit_since_ = 0;
      n::ClearCharTasks(ped_);
      if (seat < 0 && n::IsCharInCar(ped_, vehicle))
        n::invoke(0x011D360D /* TASK_SHUFFLE_TO_NEXT_CAR_SEAT */, ped_, vehicle);
      else if (seat < 0) n::invoke(0x5BF03315 /* TASK_ENTER_CAR_AS_DRIVER */, ped_, vehicle, 6000u);
      else n::invoke(0x0A2C70AF /* TASK_ENTER_CAR_AS_PASSENGER */, ped_, vehicle, 6000u, static_cast<std::uint32_t>(seat));
      action_ = Action::None;
    }
    // Reservation animates entry. A matching authoritative COMMIT means the
    // owner is ALREADY seated: never replay another 1.5/6 seconds of entry.
    phase_ = seat < 0 ? "entering driver seat" : "entering passenger seat";
    return false;
  }
  if (!animated_) {
    // Frozen puppets can't be seated; thaw first.
    n::FreezeCharPosition(ped_, false);
    n::SetCharCollision(ped_, true);
  }
  n::ClearCharTasks(ped_);
  if (seat == n::kDriverSeat)
    n::WarpCharIntoCar(ped_, vehicle);
  else
    n::WarpCharIntoCarAsPassenger(ped_, vehicle, static_cast<std::uint32_t>(seat));
  const bool ok = n::IsCharInCar(ped_, vehicle) && (seat < 0 ? n::GetDriverOfCar(vehicle)
      : n::GetCharInCarPassengerSeat(vehicle, static_cast<std::uint32_t>(seat))) == ped_;
  if (ok) {
    entry_vehicle_ = 0, entry_since_ = exit_since_ = 0;
    vehicle_ = vehicle, seat_ = seat;
    action_ = Action::None;
    phase_ = seat == n::kDriverSeat ? "driving" : "passenger";
  } else {
    phase_ = "seat taken";
  }
  return ok;
}

void Puppet::leave_vehicle(const n::Vector3& at) {
  if (!ped_ || (!vehicle_ && !entry_vehicle_)) return;
  if (!n::IsCharInAnyCar(ped_)) {
    if (entry_vehicle_) n::ClearCharTasks(ped_);
    vehicle_ = entry_vehicle_ = 0, entry_since_ = exit_since_ = 0;
    action_ = Action::None;
    return;
  }
  if (animated_ && !adopted_) {
    const auto now = GetTickCount();
    if (!exit_since_) {
      exit_since_ = now;
      n::invoke(0x6B85214E /* TASK_LEAVE_CAR */, ped_, n::StoreCarCharIsInNoSave(ped_));
    }
    if (now - exit_since_ < 5000) { phase_ = "leaving vehicle"; return; }
  }
  n::WarpCharFromCarToCoord(ped_, at); // stuck door / NPC pose correction only
  vehicle_ = entry_vehicle_ = 0, entry_since_ = exit_since_ = 0, seat_ = -1;
  action_ = Action::None;
  if (!animated_) {
    n::SetCharCollision(ped_, false);
    n::FreezeCharPosition(ped_, true);
  }
}

void Puppet::set_model(std::uint32_t model_hash) {
  // The protagonist model ("player") is spawned as an extra player ped (see ensure).
  // Anything that is not a ped model in the image (a bad hash from a peer) would crash
  // CREATE_CHAR, so it falls back to the default.
  if (model_hash && model_hash != player_slots::kProtagonistModel &&
      !(n::IsModelInCdimage(model_hash) && n::IsThisModelAPed(model_hash))) {
    if (model_hash != rejected_model_) log::info("Puppet model 0x{:08X} can't be a ped; using the default", model_hash);
    rejected_model_ = model_hash;
    model_hash = 0;
  }
  if (model_hash == model_override_) return;
  model_override_ = model_hash;
  if (ped_) {
    log::info("Puppet model -> 0x{:08X}; respawning", model_hash);
    despawn(); // ensure() spawns the new model next frame
  }
}

void Puppet::apply_outfit(const PlayerState& s) {
  if (!ped_ || dead_) return;
  for (std::uint32_t c = 0; c < n::kPedComponents; ++c) {
    if (outfit_applied_ && worn_drawable_[c] == s.drawable[c] && worn_texture_[c] == s.texture[c]) continue;
    n::SetCharComponentVariation(ped_, c, s.drawable[c], s.texture[c]);
    worn_drawable_[c] = s.drawable[c], worn_texture_[c] = s.texture[c];
  }
  outfit_applied_ = true;
}

std::uint16_t Puppet::take_hits_from(n::Ped attacker, bool cancel_knockdowns) {
  if (!ped_ || dead_ || !n::DoesCharExist(ped_)) return 0;
  const std::uint32_t h = n::GetCharHealth(ped_);
  const std::uint32_t lost = h < shown_health_ ? shown_health_ - h : 0;
  const bool by_attacker = attacker && n::HasCharBeenDamagedByChar(ped_, attacker);
  if (lost) n::SetCharHealth(ped_, shown_health_);
  // With its ragdoll locked, a hit that would knock it over plays a canned fall instead; cancel whatever the
  // hit started this frame (before it shows) and let drive() hand it its movement again.
  if (cancel_knockdowns && animated_ && !is_player_ped_ && !mirroring_ragdoll_ && !vehicle_ && // (clearing would pull it out of a car)
      (lost || n::invoke<bool>(kIsCharGettingUp, ped_))) {
    n::invoke(kClearCharTasksImmediately, ped_);
    action_ = Action::None;
  }
  n::ClearCharLastDamageEntity(ped_);
  return by_attacker ? static_cast<std::uint16_t>(std::min<std::uint32_t>(lost, 0xFFFF)) : 0;
}

void Puppet::apply_combat(const PlayerState& s, std::uint32_t now_ms) {
  if (!ped_) return;

  // Death: follow the owner's state. Dying here is cosmetic (ragdoll); when they're alive
  // again (respawned at a hospital) the dead puppet is replaced by a fresh one.
  if (s.flags & PlayerState::kDead) {
    weapon_probe::discard_replica_shots(ped_);
    driveby_task_=false; // never clear a corpse's death/ragdoll task
    if (!dead_ || (n::DoesCharExist(ped_) && !n::IsCharDead(ped_))) {
      unlock_ragdoll(); // a death falls like one
      dead_ = downed::replica_owner_death(ped_);
      phase_ = dead_ ? "dead" : "owner death pending";
    }
    return;
  }
  if (dead_ || n::IsCharDead(ped_)) {
    if (!adopted_) despawn(); // ensure() respawns it next frame at their current position
    return;
  }

  // Weapon in hand.
  if (s.weapon != weapon_) {
    if (s.weapon) n::GiveWeaponToChar(ped_, s.weapon, 9999);
    n::SetCurrentCharWeapon(ped_, s.weapon);
    weapon_probe::discard_replica_shots(ped_);
    weapon_ = s.weapon, weapon_slot_ = 0;
    if (weapon_) n::invoke(0x5E4F6DE3 /* GET_WEAPONTYPE_SLOT */,static_cast<std::int32_t>(weapon_),&weapon_slot_);
  }

  // Our copy knocked over locally (e.g. hit by a car here): no shooting or aiming visuals
  // until it's back up. Shots during that time are dropped, not saved up; the real damage
  // still comes from the shooter's own Damage messages.
  const bool down = n::IsPedRagdoll(ped_) || n::IsCharGettingUp(ped_);

  // Shots: fire the difference of their cumulative counter (wraps at 16 bits), so lost
  // packets never lose shots. Cap per frame so a long stall doesn't empty a magazine.
  const n::Vector3 aim{s.ax, s.ay, s.az};
  const auto observed=observe_shots(s.shots,last_shots_,have_shots_);
  const std::uint16_t rounds = weapon_ && !down ? observed : 0;
  const bool seated = n::IsCharInAnyCar(ped_);
  const bool filtered = seated && weapon_ && weapon_probe::queue_replica(ped_,aim,rounds);
  const bool gun_pose = filtered && !adopted_ && weapon_slot_>=2 && weapon_slot_<=5 && seat_>=0 &&
      vehicle_ && n::DoesVehicleExist(vehicle_) && n::IsCharInCar(ped_,vehicle_) && n::GetDriverOfCar(vehicle_)!=ped_;
  // C5E430 has a vehicle-bound fallback (B796A0); it is NOT proven pose-only.
  // Don't install that tree on a replica DRIVER competing with CarFollower.
  // Driver shots keep the explicit budgeted path; exact driver pose isn't claimed.
  // NPC snapshots only pulse kShooting, not a held drive-by state. Keep their
  // existing explicit-shot path; don't start/abort a gun animation every frame.
  if (!seated) {
    weapon_probe::clear_replica(ped_);
    driveby_task_=false;
  }
  if (gun_pose) {
    // Native task supplies vehicle gun IK/animation. BOTH its callbacks and
    // explicit source shots share the same central budget; no double emission.
    const bool pose_wanted = !down && ((s.flags & (PlayerState::kDriveby | PlayerState::kAiming)) || rounds);
    if (!pose_wanted && driveby_task_) {
      if (!down) n::ClearCharTasks(ped_); // non-immediate: native preserves its in-car idle task
      weapon_probe::discard_replica_shots(ped_);
      driveby_task_=false, action_=Action::None;
    }
    const float moved=std::hypot(aim.x-last_aim_.x,aim.y-last_aim_.y,aim.z-last_aim_.z);
    // TASK_DRIVE_BY ignores coordinate refresh while a matching simple gun
    // task exists (BBDD60). Explicitly replace OUR task, at most once per 600ms.
    if (pose_wanted && (!driveby_task_ || (moved>5.0f && now_ms-driveby_since_>=600))) {
      if (driveby_task_) n::ClearCharTasks(ped_);
      n::invoke(0x2C9E0483 /* SET_CHAR_WILL_DO_DRIVEBYS */,ped_,true);
      n::invoke(0x6E7C6687 /* SET_PED_ALLOW_MISSION_ONLY_DRIVEBY_USE */,ped_,true);
      n::invoke(0x3FB22EE2 /* TASK_DRIVE_BY */,ped_,n::Ped{0},std::uint32_t{0},
          aim.x,aim.y,aim.z,500.0f,8,true,250);
      // 8/true/250 are the documented IV call shape, NOT a GTA V duration.
      driveby_task_=true, driveby_since_=now_ms, last_aim_=aim;
      phase_="drive-by";
    }
    if (rounds) {
      n::SetCharAmmo(ped_,weapon_,9999);
      // Extra-player slots deliberately have an idle pad: do not rely on an
      // autonomous gun task to pull the trigger. The filter spends each source
      // token once, so a later animation callback cannot emit the same shot.
      for (std::uint16_t i=0;i<rounds;++i) n::FirePedWeapon(ped_,aim);
    }
  } else {
    if (driveby_task_) {
      if (!down) n::ClearCharTasks(ped_);
      driveby_task_=false, action_=Action::None;
    }
    if (rounds) {
      n::SetCharAmmo(ped_,weapon_,9999);
      for (std::uint16_t i=0;i<rounds;++i) n::FirePedWeapon(ped_,aim);
    }
  }

  // Aiming while standing (on foot): keep the aim task fresh while their gun is up. While
  // moving, drive() already uses the move-while-aiming task.
  // Long task, refreshed only when it's about to run out or the aim point really moved
  // (reissuing restarts the aim-up animation, which reads as jitter).
  // Must match drive_animated: otherwise slow crouch movement installs a
  // move task there and replaces it with a stationary aim task here EVERY frame.
  const bool standing = replica_standing(s.vx,s.vy,adopted_);
  const float aim_moved = std::hypot(aim.x - last_aim_.x, aim.y - last_aim_.y, aim.z - last_aim_.z);
  if ((s.flags & PlayerState::kAiming) && weapon_ && !vehicle_ && standing && !down &&
      (action_ != Action::Aiming || now_ms - last_aim_ms_ > 2500 || aim_moved > 2.0f)) {
    n::TaskAimGunAtCoord(ped_, aim, 3000);
    last_aim_ms_ = now_ms, last_aim_ = aim;
    action_ = Action::Aiming;
  }
  // Stance is reconciled AFTER movement/weapon/aim tasks, never immediately
  // before a task reset that can undo it. Respect body/seat/downed ownership.
  if (!adopted_ && !down && !seated && !mirroring_ragdoll_ && !(s.flags&PlayerState::kDowned) &&
      (!settle_until_ms_ || static_cast<std::int32_t>(GetTickCount()-settle_until_ms_)>=0)) {
    const bool duck=(s.flags&PlayerState::kDucking)!=0;
    if (n::invoke<bool>(0x495D6021,ped_)!=duck) n::invoke(0x64302F16,ped_,duck);
  }
}

void Puppet::set_downed_marker(bool downed) {
  if (downed == downed_marker_ || !blip_) return;
  downed_marker_ = downed;
  n::ChangeBlipColour(blip_, downed ? 1 : kPartnerBlipColour);
  n::invoke(0x4DFE09D6, blip_, downed); // FLASH_BLIP
}

void Puppet::apply_settings(bool targetable, bool blip_visible, bool damageable) {
  if (!ped_) return;
  if (is_player_ped_ && (!settings_applied_ || damageable != damageable_)) {
    const bool was = player_slots::set_damageable(ped_, damageable);
    if (!settings_applied_) log::info("Puppet ped {}: engine damage {} (slot flag was {})", ped_, damageable ? "on" : "off", was);
    damageable_ = damageable;
  }
  if (!settings_applied_ || targetable != targetable_) {
    settings_applied_ = true;
    n::invoke(0x5EA84115, ped_, !targetable); // SET_CHAR_NEVER_TARGETTED
    // Lock-on skips player peds in a group friendly to ours (0xA29F94), and a partner's player ped is in the
    // player group. Relationship group 30 (MISSION_8, unused by the scripts, which use 0-28) has no
    // relationships at all, so there they're lockable like any other ped - without the multiplayer
    // players-first targeting that ALLOW_LOCKON_TO_FRIENDLY_PLAYERS turns on.
    if (is_player_ped_) n::invoke(0x61822A3C, ped_, targetable ? 30 : 0); // SET_CHAR_RELATIONSHIP_GROUP
    targetable_ = targetable;
  }
  if (blip_ && blip_visible != blip_visible_) {
    n::ChangeBlipDisplay(blip_, blip_visible ? 2 : 0);
    blip_visible_ = blip_visible;
  }
}

void Puppet::show_health(std::uint32_t health) {
  if (!ped_ || dead_) return;
  // Player health runs 100 (dead) .. 200. Scale that onto the buffer so the lock-on health bar (health /
  // max) reads the same, but never below kMinShown: one local hit must not kill the copy here.
  constexpr std::uint32_t kMinShown = 300;
  const std::uint32_t above = health > 100 ? std::min<std::uint32_t>(health - 100, 100) : 0;
  // A player ped shows it as is (101 at least: at 100 it would die here).
  const std::uint32_t shown = is_player_ped_ ? 100 + std::max<std::uint32_t>(above, 1)
                                             : std::max(kMinShown, 100 + above * (kPuppetHealthBuffer - 100) / 100);
  if (shown == shown_health_) return;
  shown_health_ = shown;
  n::SetCharHealth(ped_, shown);
}

void Puppet::despawn() {
  if (ped_ && driveby_task_ && n::DoesCharExist(ped_) && !n::IsCharDead(ped_) && !n::IsPedRagdoll(ped_)) n::ClearCharTasks(ped_);
  weapon_probe::clear_replica(ped_);
  driveby_task_ = false, driveby_since_ = 0;
  entry_vehicle_ = 0, entry_since_ = exit_since_ = 0;
  if (adopted_) { // not ours to delete
    ped_ = 0, vehicle_ = 0, action_ = Action::None, dead_ = false;
    return;
  }
  if (blip_) n::RemoveBlip(blip_), blip_ = 0;
  if (player_slots::owns(ped_)) player_slots::release(ped_);
  else if (ped_ && n::DoesCharExist(ped_)) n::DeleteChar(ped_);
  ped_ = 0;
  vehicle_ = 0;
  targetable_ = blip_visible_ = true, settings_applied_ = false;
  action_ = Action::None;
  dead_ = false;
  phase_ = "idle";
}

} // namespace ivc::sync
