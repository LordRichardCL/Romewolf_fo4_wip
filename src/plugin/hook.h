#pragma once
// The one change this plugin makes to the game's code: SaveGameWarning, which the game calls for each problem it finds
// while saving or loading and then normally throws away, first tells this plugin what it was called with. The game's own
// function then runs as always, with everything as it was.
#include "f4se.h"

#include <cstdint>
#include <string>

namespace hook {

// `record` gets the address of the message and the values that go with it. It runs on whichever thread the game is on,
// must not throw, and must be quick.
// Returns nothing if it worked, otherwise why not. Then no code was changed.
std::string Install(const F4SEInterface* f4se, void (*record)(uint64_t message, const uint64_t* values));

}  // namespace hook
