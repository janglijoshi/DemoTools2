// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

struct GunSkin {
    int paint = 0;          // paint kit index
    float wear = 0.01f;
    int seed = 0;
    int stattrak = -1;      // -1 = off
    std::string nametag;
    int stickers[5] = {};   // sticker kit id per slot, 0 = empty (guns only)
    int charm = 0;          // keychain (charm) id, 0 = none (guns only)
    int charmSeed = 0;
};

struct ItemRule {           // knife or gloves: which model, and its finish
    uint16_t def = 0;       // 0 = not set
    GunSkin skin;
};

// What a player gets on one side (or on both).
struct Loadout {
    std::map<uint16_t, GunSkin> guns;   // weapon definition index -> skin
    ItemRule knife;
    ItemRule gloves;
    std::string agent;                  // agent model path ("agents/models/....vmdl"), empty = keep
    bool Empty() const { return guns.empty() && !knife.def && !gloves.def && agent.empty(); }
};

enum Side { Side_Both = 0, Side_T = 1, Side_CT = 2 };

// Which team can buy a gun: 2 = T only, 3 = CT only, 0 = both.
inline int WeaponTeam(uint16_t def) {
    switch (def) {
        case 4: case 30: case 7: case 13: case 39: case 11: case 17: case 29: return 2;   // Glock, Tec-9, AK, Galil, SG, G3SG1, MAC-10, Sawed-Off
        case 32: case 61: case 3: case 10: case 16: case 60: case 8: case 38: case 34: case 27: return 3;   // P2000, USP-S, Five-SeveN, FAMAS, M4A4, M4A1-S, AUG, SCAR-20, MP9, MAG-7
        default: return 0;
    }
}

// The "both sides" loadout is the PlayerRules itself; t / ct override it item by item while the player is on that team.
struct PlayerRules : Loadout {
    std::string name;                   // last name seen, for the menu only
    Loadout t, ct;
    Loadout& For(int side) { return side == Side_T ? t : side == Side_CT ? ct : *this; }
    const Loadout* Team(int team) const { return team == 2 ? &t : team == 3 ? &ct : nullptr; }
    bool Empty() const { return Loadout::Empty() && t.Empty() && ct.Empty(); }
};

struct PlayerInfo {         // a player in the demo right now (snapshot for the menu)
    uint64_t xuid = 0;
    std::string name;
    int team = 0;
    std::vector<uint16_t> guns;   // definition indexes of the weapons they hold
    uint16_t knife = 0;           // their knife's definition index
    uint16_t gloves = 0;          // their gloves' definition index (0 = default gloves)
    std::string agent;            // their player model
};

enum RefreshMode { Refresh_InPlace = 1, Refresh_Seek = 2, Refresh_Both = 3 };

struct Settings {
    int menuKey = 0x2D;     // VK_INSERT
    int refresh = Refresh_InPlace;
    bool enabled = true;
    bool knifeModels = true;   // change the knife model (not just the finish)
    bool gloves = true;
    bool agents = true;        // change player models (agents)
    bool anyModel = true;      // allow knife/glove models the demo never loaded (switches CS2 to local animation data)
    bool anyModelOldDemos = false;   // ...also in demos from ANY older CS2 version (CS2 crashes on most of those)
    int anyModelVersionsBack = 5;    // ...in demos at most this many CS2 versions older (each version is tried once, see README)
    bool mixOldDemos = true;         // older demos: the demo's own animation data for its models, CS2's own only for the
                                     // models DemoTools2 adds (any version; each version is tried once, see README)
};

namespace Skins {
extern std::mutex lock;                      // guards everything below
extern std::map<uint64_t, PlayerRules> rules;
extern std::vector<PlayerInfo> players;
extern Settings settings;
extern bool demoPlaying;
extern std::string lastStatus;
extern std::string knifeNote;                // why a knife rule is waiting, if it is
extern std::vector<uint16_t> knivesInDemo;   // knife models some player in this demo really has
extern std::vector<uint16_t> glovesInDemo;   // glove types some player in this demo really wears
extern std::vector<std::string> agentsInDemo; // player models some player in this demo really has
extern int demoCurrent;                      // 1: demo from this CS2 version, 0: older version, -1: unknown
extern bool anyModelBlocked;                 // this demo can't use knife/glove models it doesn't have

// Loadouts: named sets of skins (both sides, T side, CT side - like a player's), saved in DemoTools2-loadouts.cfg and
// copied onto any player in any demo. The first start with loadouts makes two random ones.
extern std::vector<PlayerRules> loadouts;   // name = the loadout's name
void SaveLoadouts();
void AssignLoadout(const PlayerRules& loadout, uint64_t xuid, const std::string& playerName);   // replaces their skins
PlayerRules RandomLoadout(const std::string& name);

bool IsKnife(uint16_t def);
bool IsGloves(uint16_t def);

void Load();
void Save();
void RequestSeek();

void OnFrameStage(int stage);                // game thread, every FrameStageNotify
}
