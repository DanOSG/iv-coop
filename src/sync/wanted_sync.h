#pragma once
// Wanted levels between partners. Each game runs its own police, so apart, every player's wanted level is their own
// (they're chased, and lose them, on their own). Together it's shared, the way GTA treats accomplices: while a partner
// is wanted and we're within kShareRange of them, our wanted level is raised to theirs once we join in, by firing a
// weapon or riding in the same car. Only ever raised (never lowered by a partner), so two games can't fight over it;
// losing the police is each player's own business again. Invaders don't share (they're the opposition).
//
// Police stay per game: each game's cops chase its own player. Letting ours chase a partner's copy too would need
// their hits on the copy to reach the partner (they don't: copies take only player hits), so it isn't done.

#include <cstdint>
#include <vector>

#include "game/natives.h"

namespace ivc::wanted_sync {

struct Partner {
  std::uint8_t id;
  natives::Ped ped; // their copy here
  std::uint8_t wanted;
  bool hostile;     // an invader against us (or us against them)
};

// Game thread, every frame while in a session.
void tick(const std::vector<Partner>& partners);

} // namespace ivc::wanted_sync
