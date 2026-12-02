// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
// The kill feed while recording a player's POV - see killfeed.h. HLAE's mirv_deathmsg does the drawing:
//   filter add attackerMatch=x<id> lastRule=1    keep their kills
//   filter add victimMatch=x<id> lastRule=1      keep their death
//   filter add assisterMatch=x<id> lastRule=1    keep their assists (optional)
//   filter add block=1                           everything else is hidden
//   localPlayer x<id>                            their notices highlighted as their own
//   lifetime / lifetimeMod / colors ...          as set in the window
#include "killfeed.h"
#include "game.h"
#include "pov.h"
#include "util.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace KillFeed {

std::mutex lock;
Settings set;

// ------------------------------------------------------------------ settings (DemoTools2-killfeed.cfg)
static std::string File() { return DllFolder() + "DemoTools2-killfeed.cfg"; }
static const char* kColorKey[5] = {"ct", "t", "border", "background", "background_local"};
static Color* ColorOf(Settings& s, int i) {
    Color* c[5] = {&s.ct, &s.t, &s.border, &s.background, &s.backgroundLocal};
    return c[i];
}
void Save() {
    Settings s;
    {
        std::lock_guard<std::mutex> g(lock);
        s = set;
    }
    std::ofstream f(File(), std::ios::trunc);
    if (!f) return;
    f << "on=" << s.on << "\nassists=" << s.assists << "\nhighlight=" << s.highlight << "\nown_time=" << s.ownTime
      << "\ndisplay_seconds=" << s.lifetime << "\ntheir_display_seconds=" << s.lifetimeLocal << "\n";
    for (int i = 0; i < 5; ++i) {
        const Color* c = ColorOf(s, i);
        f << "color_" << kColorKey[i] << "=" << (c->use ? 1 : 0) << " " << c->rgba[0] << " " << c->rgba[1] << " " << c->rgba[2] << " " << c->rgba[3] << "\n";
    }
}
void Init() {
    std::ifstream f(File());
    Settings s;
    s.ct.rgba[0] = 0.45f; s.ct.rgba[1] = 0.62f; s.ct.rgba[2] = 1.f;    // the game's CT and T blue / yellow as a start
    s.t.rgba[0] = 0.92f; s.t.rgba[1] = 0.76f; s.t.rgba[2] = 0.30f;
    s.border.rgba[0] = 0.86f; s.border.rgba[1] = 0.12f; s.border.rgba[2] = 0.12f;
    s.background.rgba[0] = s.background.rgba[1] = s.background.rgba[2] = 0.f; s.background.rgba[3] = 0.6f;
    s.backgroundLocal.rgba[0] = 0.35f; s.backgroundLocal.rgba[1] = 0.f; s.backgroundLocal.rgba[2] = 0.f; s.backgroundLocal.rgba[3] = 0.75f;
    std::string line;
    while (std::getline(f, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "on") s.on = std::atoi(v.c_str()) != 0;
        else if (k == "assists") s.assists = std::atoi(v.c_str()) != 0;
        else if (k == "highlight") s.highlight = std::atoi(v.c_str()) != 0;
        else if (k == "own_time") s.ownTime = std::atoi(v.c_str()) != 0;
        else if (k == "display_seconds") s.lifetime = std::clamp((float)std::atof(v.c_str()), 0.5f, 300.f);
        else if (k == "their_display_seconds") s.lifetimeLocal = std::clamp((float)std::atof(v.c_str()), 0.5f, 300.f);
        else
            for (int i = 0; i < 5; ++i)
                if (k == std::string("color_") + kColorKey[i]) {
                    Color* c = ColorOf(s, i);
                    int use = 0;
                    std::sscanf(v.c_str(), "%d %f %f %f %f", &use, &c->rgba[0], &c->rgba[1], &c->rgba[2], &c->rgba[3]);
                    c->use = use != 0;
                    for (float& x : c->rgba) x = std::clamp(x, 0.f, 1.f);
                }
    }
    std::lock_guard<std::mutex> g(lock);
    set = s;
}

bool Available(std::string* why) {
    static int has = -1;
    if (!GetModuleHandleA("AfxHookSource2.dll")) { if (why) *why = "HLAE isn't loaded - the kill feed is changed through HLAE's mirv_deathmsg"; return false; }
    if (has < 0) has = Game::HasModuleString("AfxHookSource2.dll", "mirv_deathmsg") ? 1 : 0;
    if (!has) { if (why) *why = "the loaded HLAE has no mirv_deathmsg - update HLAE"; return false; }
    return true;
}

// ------------------------------------------------------------------ applying (game thread)
static void Cmd(const std::string& c) { Game::ExecuteCommand(c.c_str()); }
static uint64_t g_xuid = 0;          // who it is applied for now (0 = the game's kill feed)
static bool g_recording = false, g_preview = false;
static uint64_t g_previewXuid = 0;
static Settings g_applied;
static bool g_colorsSet[5] = {};     // colours DemoTools2 changed (put back to the game's afterwards)

static bool Same(const Settings& a, const Settings& b) {
    if (a.on != b.on || a.assists != b.assists || a.highlight != b.highlight || a.ownTime != b.ownTime || a.lifetime != b.lifetime ||
        a.lifetimeLocal != b.lifetimeLocal)
        return false;
    Settings x = a, y = b;
    for (int i = 0; i < 5; ++i) {
        const Color *p = ColorOf(x, i), *q = ColorOf(y, i);
        if (p->use != q->use) return false;
        if (p->use) for (int k = 0; k < 4; ++k) if (p->rgba[k] != q->rgba[k]) return false;
    }
    return true;
}

static void Apply(uint64_t xuid, const Settings& s) {
    char b[160];
    const std::string id = "x" + std::to_string((unsigned long long)xuid);
    Cmd("mirv_deathmsg filter clear");
    if (s.on) {
        Cmd("mirv_deathmsg filter add attackerMatch=" + id + " lastRule=1");
        Cmd("mirv_deathmsg filter add victimMatch=" + id + " lastRule=1");
        if (s.assists) Cmd("mirv_deathmsg filter add assisterMatch=" + id + " lastRule=1");
        Cmd("mirv_deathmsg filter add block=1");
    }
    Cmd(s.highlight ? "mirv_deathmsg localPlayer " + id : std::string("mirv_deathmsg localPlayer default"));
    // display time: HLAE takes the seconds for every notice (lifetime) and a factor for the "local" player's own
    // (lifetimeMod) - theirs here, as they are the local player while their POV is recorded
    if (s.ownTime) {
        const float all = std::clamp(s.lifetime, 0.5f, 300.f), theirs = std::clamp(s.lifetimeLocal, 0.5f, 300.f);
        std::snprintf(b, sizeof b, "mirv_deathmsg lifetime %.2f", all);
        Cmd(b);
        std::snprintf(b, sizeof b, "mirv_deathmsg lifetimeMod %.4f", theirs / all);
        Cmd(b);
    } else {
        Cmd("mirv_deathmsg lifetime default");
        Cmd("mirv_deathmsg lifetimeMod default");
    }
    static const char* kName[5] = {"ct", "t", "border", "background", "backgroundLocal"};
    Settings c = s;
    for (int i = 0; i < 5; ++i) {
        const Color* col = ColorOf(c, i);
        if (col->use) {
            std::snprintf(b, sizeof b, "mirv_deathmsg colors %s %d %d %d %d", kName[i], (int)std::lround(col->rgba[0] * 255), (int)std::lround(col->rgba[1] * 255),
                          (int)std::lround(col->rgba[2] * 255), (int)std::lround(col->rgba[3] * 255));
            Cmd(b);
            g_colorsSet[i] = true;
        } else if (g_colorsSet[i]) {
            Cmd(std::string("mirv_deathmsg colors ") + kName[i] + " default");
            g_colorsSet[i] = false;
        }
    }
    g_applied = s;
}

static void Restore() {
    if (!g_xuid) return;
    Cmd("mirv_deathmsg filter clear");
    Cmd("mirv_deathmsg localPlayer default");
    Cmd("mirv_deathmsg lifetime default");
    Cmd("mirv_deathmsg lifetimeMod default");
    static const char* kName[5] = {"ct", "t", "border", "background", "backgroundLocal"};
    for (int i = 0; i < 5; ++i)
        if (g_colorsSet[i]) { Cmd(std::string("mirv_deathmsg colors ") + kName[i] + " default"); g_colorsSet[i] = false; }
    Log("kill feed: the game's own again");
    g_xuid = 0;
}

static void Use(uint64_t xuid) {
    if (!xuid || !Available(nullptr)) { Restore(); return; }
    Settings s;
    {
        std::lock_guard<std::mutex> g(lock);
        s = set;
    }
    if (xuid != g_xuid) {
        Cmd("mirv_deathmsg clear");   // notices of others already on screen go
        Log("kill feed: %s player %llu", s.on ? "only the notices of" : "styled for", (unsigned long long)xuid);
    }
    Apply(xuid, s);
    g_xuid = xuid;
}

void Begin(uint64_t xuid) {
    g_recording = xuid != 0;
    if (g_recording) Use(xuid);
}
void End() {
    g_recording = false;
    if (g_preview && g_previewXuid) Use(g_previewXuid);
    else Restore();
}
// the window asks; the game thread does it (OnFrame)
static std::atomic<int> g_previewReq{-1};
static std::atomic<uint64_t> g_previewReqXuid{0};
static std::atomic<bool> g_previewWant{false};
void Preview(uint64_t xuid, bool on) {
    g_previewReqXuid = xuid;
    g_previewWant = on;
    g_previewReq = on ? 1 : 0;
}
bool PreviewOn() { return g_previewWant; }

void OnFrame() {
    const int req = g_previewReq.exchange(-1);
    if (req >= 0) {
        g_previewXuid = g_previewReqXuid ? (uint64_t)g_previewReqXuid : Pov::WatchedXuid();   // 0: whoever the demo watches
        g_preview = req == 1 && g_previewXuid;
        if (req == 1 && !g_previewXuid) { g_previewWant = false; Log("kill feed: try it - the demo isn't watching a player"); }
        if (!g_recording) {   // while recording, the recording's player stays
            if (g_preview) Use(g_previewXuid);
            else Restore();
        }
    }
    if (!g_xuid) return;
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 300;
    Settings s;
    {
        std::lock_guard<std::mutex> g(lock);
        s = set;
    }
    if (!Same(s, g_applied)) Apply(g_xuid, s);   // the window changed something: live
}

}  // namespace KillFeed
