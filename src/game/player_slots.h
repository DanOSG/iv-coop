#pragma once
// Extra *player* peds (player slots 1..7) for remote players. Only player peds may wear the
// protagonist model ("player": Niko, Johnny, Luis; CREATE_CHAR with it crashes), and player peds
// react to hits like a player (no NPC knockdowns), so every remote player gets one while slots last. The script native CREATE_PLAYER only (re)creates the local
// player, so this calls the engine function behind it with a slot of our own, the way the
// native netcode creates remote players. Engine internals by static address
// (GTAIV.exe 1.2.0.59); see the .cpp for each one and why.
//
// Slots are never freed: the engine only frees player slots safely at session teardown
// (freeing one mid-game crashed on a queued job still referencing the ped). A released
// slot is parked hidden and frozen, and the next acquire reuses it.

#include "game/natives.h"

namespace ivc::player_slots {

constexpr std::uint32_t kProtagonistModel = 0x6F0783F5; // joaat("player")

// Game thread, script context. A player ped wearing `model` (loaded; CHANGE_PLAYER_MODEL) at `at`, ready
// to be driven with tasks (no input, ignored by police and peds), with a valid private ped group
// for the engine's vehicle-entry queries, or 0 on failure / all slots in use.
natives::Ped acquire(const natives::Vector3& at, float heading, std::uint32_t model = kProtagonistModel);
// Parks a ped returned by acquire. Anything else is ignored.
void release(natives::Ped ped);
bool owns(natives::Ped ped);
// Read-only snapshot of the native police-ignore bit (CE BB5120), including the local player.
bool police_ignored(natives::Ped ped, bool& ignored);
// Host-only shared police: make an active remote slot visible to police/NPCs.
// Restores the slot's original ignored state when disabled/parked.
void police_interest(natives::Ped ped, std::uint8_t wanted, bool enabled);
// A native crime committed by this slot above the last level we assigned.
bool police_wanted_increase(natives::Ped ped, std::uint8_t& level);
// The engine's can-be-damaged check (0xCA3360) refuses all damage to a player ped whose CPlayerInfo lacks
// flag 0x10 at +0x70+0x3D0; the local player has it, our slots are created without it. Setting it lets the
// engine damage a partner's copy natively - melee (contact, blocks, reactions, sounds), bullets, cars,
// explosions - the way IV multiplayer damages remote players. Returns the flag's previous state.
bool set_damageable(natives::Ped ped, bool damageable);
// The CPed* is one of our slots' (for the health hooks).
bool is_slot_object(const void* ped_object);

} // namespace ivc::player_slots
