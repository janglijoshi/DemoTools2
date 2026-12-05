// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once
#include <cstdint>

// The recorder's auto cinematic (beta): from game time t0 to t1 the camera flies from a wide shot into a player's eyes,
// where the POV takes over. It has the game's view on its own while it flies - the calcs, the campath and the
// DemoTools2 camera don't run then - and gives it back when it ends.
namespace Cine {
// style 0 (the only one used); dist: how far out it may start; height: unused by the planned flight.
void CineBegin(uint64_t xuid, double t0, double t1, int style, float dist, float height);
void CineEnd();
bool CineActive();
void CineDropChase();   // back to the first-person spectator view now (before the POV HUD comes back), for the rest of the flight
bool CineSkipped();     // no open space around the player: no flight for this clip
// Scouting (game thread): the recorder plays the flight's seconds once, fast and unrecorded, and every frame the game's
// first-person camera for the player is noted. With that the flight is planned ahead: it lands exactly where the POV
// will be, on a path that doesn't depend on how they move, checked against walls before it starts.
void ScoutBegin(uint64_t xuid);
void ScoutEnd();
int ScoutSamples();

// The view hook (game thread, called by the camera's hook before anything else): true = the flight has the view this
// frame; then ViewApply writes it into the view set-up.
bool ViewValue();
void ViewApply(void* setup);
}
