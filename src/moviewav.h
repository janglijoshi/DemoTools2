// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once
#include <string>

// Game sound for DTRecord, the way HLAE records it: CS2's own "startmovie <name> wav" writes the mixed game sound
// frame by frame at the game's fixed step (host_framerate), so it is in exact sync with the picture whatever the
// recording speed. CS2 would write it into its own folder (csgo\movie); DemoTools2 sends the file where it wants it
// instead (tier0.dll's CreateFileW / GetFileAttributesExW, found by a name only DemoTools2 uses) and doesn't let CS2
// make its movie folder meanwhile - nothing is written into CS2's folders.
namespace MovieWav {

bool Install();                                     // start-up: tier0.dll's file functions go through DemoTools2
bool Available(std::string* why);
// Game thread. Starts writing CS2's sound to `wav` (from the next frame on). false: why says why.
bool Begin(const std::string& wav, std::string* why);
void End();                                         // game thread: stops it (CS2 finishes the file a moment later)
bool Active();

}  // namespace MovieWav
