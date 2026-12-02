// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>

// The kill feed (death notices) while a player's POV is recorded - every recorder (Record tab, Record the path /
// from here, Free record): only that player's notices (their kills, their death, optionally their assists), shown as
// their own (highlighted like in their own game), with your colours and how long they stay. Done through HLAE's
// mirv_deathmsg (DemoTools2 sends its commands; HLAE draws the HUD), and put back when the recording ends.
namespace KillFeed {

struct Color { bool use = false; float rgba[4] = {1, 1, 1, 1}; };
struct Settings {
    bool on = true;                  // only the recorded player's notices while recording their POV
    bool assists = true;             // ... also the kills they assisted
    bool highlight = true;           // their notices look like the local player's (red border, own background)
    bool ownTime = true;             // use the display times below (off: the game's)
    float lifetime = 8.f;            // seconds each notice is displayed
    float lifetimeLocal = 8.f;       // seconds the recorded player's own notices are displayed
    Color ct, t, border, background, backgroundLocal;
};
extern std::mutex lock;              // guards `set`
extern Settings set;
void Save();                         // DemoTools2-killfeed.cfg
void Init();

bool Available(std::string* why);    // HLAE with mirv_deathmsg is loaded

// game thread
void Begin(uint64_t xuid);           // a recording of this player's POV starts (0: not a POV - nothing changes)
void End();                          // ... it ended: the kill feed is the game's again
void Preview(uint64_t xuid, bool on);   // any thread: the window's "Try it now" (xuid 0: the player the demo watches)
bool PreviewOn();
void OnFrame();                      // applies changed settings while active

}  // namespace KillFeed
