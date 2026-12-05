// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
//
// The recorder's auto cinematic, on its own: it takes the game's view directly (before, and instead of, the calcs,
// the campath and the DemoTools2 camera - none of those run while it flies, so none of them can hold the view after
// it). It only reads the players (Calc::PlayerEyes) and CS2's world trace.
#include <windows.h>
#include "cine.h"
#include "calc.h"
#include "game.h"
#include "util.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <random>
#include <unordered_map>
#include <vector>

namespace Cine {
using Calc::Vec3;
using Calc::View;

static std::mutex lock;
static Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float Len(Vec3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
static float Wrap180(float a) { a = std::fmod(a + 180.f, 360.f); if (a < 0) a += 360.f; return a - 180.f; }
static float SmoothStep(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3 - 2 * x); }
static double RealSeconds() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
static std::vector<Calc::PlayerEye> g_eyes;   // this frame's players (read once per frame)

// ---- chase cam (third person) while it flies: a scoped AWP doesn't zoom it, and the player's body is in the shot
static bool g_weSetChase = false;
static double g_chaseCheckAt = 0;
static int g_chaseTries = 0;   // in a row; stops after 3 so a demo that has no chase cam isn't sent the command forever
static void KeepThirdPerson(bool want) {
    const double now = RealSeconds();
    if (want) {
        if (now < g_chaseCheckAt) return;
        g_chaseCheckAt = now + 1.0;
        if (!Calc::AnyFirstPersonView()) { g_chaseTries = 0; return; }
        if (g_chaseTries >= 3) return;
        ++g_chaseTries;
        Game::ExecuteCommand("spec_mode 3");
        g_weSetChase = true;
    } else if (g_weSetChase || g_chaseTries) {
        g_chaseTries = 0;
        if (!g_weSetChase) return;
        g_weSetChase = false;
        g_chaseCheckAt = 0;
        Game::ExecuteCommand("spec_mode 2");
    }
}
static float g_unzoomed = 0;   // the last unzoomed field of view the game gave (a scoped AWP doesn't zoom the flight)

// ------------------------------------------------------------------ auto cinematic (Record)
// Before a POV is recorded, the camera flies into the player's eyes: slowly at first, then faster and faster, ending
// exactly in their eyes looking where they look - where the POV takes over.
//
// With CS2's world trace (Game::TraceLine, wall detection): the camera looks around the player from their eyes and
// starts in the most open space behind them; every frame the line out from their eyes is traced, so it is never in or
// behind a wall, and a wider cone plus a look ahead (where they'll be in a moment) make it ease in before a wall comes
// between instead of jumping. Without the trace (an older/newer CS2 where it isn't found) it falls back to:
// "Follow in" (style 0) never goes through walls: it flies along the path the player just walked. Every player's eye
// position is kept for the last seconds (their trail); the camera sits on that trail some distance behind them
// (measured along the path, so around corners too) and that distance shrinks to 0. The player stood at every point of
// the trail, so it is open space. Position and aim go through a soft spring, so steps, strafing and turns don't shake
// the picture. The other styles start at a fixed offset (behind/side/above/front) and can go through walls.
struct TrailPt { double t; Vec3 p; };
static std::unordered_map<uint64_t, std::deque<TrailPt>> g_trails;
static double g_trailLastT = -1;
static void RecordTrails() {
    const double t = Game::CurTime();
    if (t <= 0) return;
    if (g_trailLastT >= 0 && (t < g_trailLastT - 0.01 || t > g_trailLastT + 2.0)) g_trails.clear();   // a jump in the demo
    g_trailLastT = t;
    for (const Calc::PlayerEye& p : g_eyes) {
        if (!p.alive) {   // dead: their path ends
            g_trails.erase(p.xuid);
            continue;
        }
        if (!p.eyeOk) continue;
        const View v = p.eye;
        auto& tr = g_trails[p.xuid];
        if (!tr.empty()) {
            const Vec3 d = v.pos - tr.back().p;
            const float dd = d.x * d.x + d.y * d.y + d.z * d.z;
            if (dd > 300.f * 300.f) tr.clear();   // respawn / teleport: a new trail
            else if (dd < 4.f * 4.f && t - tr.back().t < 0.1) continue;   // hardly moved: no new point
        }
        tr.push_back({t, v.pos});
        while (!tr.empty() && t - tr.front().t > 25.0) tr.pop_front();
        if (tr.size() > 8000) tr.pop_front();
    }
}
// The point `dist` units back along the trail from `now` (the oldest point if the trail is shorter). `got`: how far it is.
static Vec3 TrailBack(const std::deque<TrailPt>& tr, Vec3 now, float dist, float* got) {
    Vec3 cur = now;
    float walked = 0;
    for (auto it = tr.rbegin(); it != tr.rend(); ++it) {
        const Vec3 d = it->p - cur;
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (walked + len >= dist && len > 0.001f) {
            if (got) *got = dist;
            return cur + d * ((dist - walked) / len);
        }
        walked += len;
        cur = it->p;
    }
    if (got) *got = walked;
    return cur;
}

// How far back along the trail the path stays straight - every point of it within `tol` of the straight line from
// there to `now`. That line is open space the player walked along, so a camera anywhere on it sees them (nothing
// between). Around a corner the straight part ends at the corner.
static float StraightRun(const std::deque<TrailPt>& tr, Vec3 now, float maxDist, float tol = 14.f) {
    std::vector<Vec3> pts{now};
    float walked = 0, best = 0;
    Vec3 cur = now;
    for (auto it = tr.rbegin(); it != tr.rend() && walked < maxDist; ++it) {
        const Vec3 d = it->p - cur;
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (len < 0.5f) continue;
        walked += len;
        cur = it->p;
        pts.push_back(cur);
        // every point in between close to the chord now -> cur?
        const Vec3 c = cur - now;
        const float cl2 = c.x * c.x + c.y * c.y + c.z * c.z;
        bool ok = true;
        for (size_t i = 1; i + 1 < pts.size() && ok; ++i) {
            const Vec3 q = pts[i] - now;
            const float f = std::clamp((q.x * c.x + q.y * c.y + q.z * c.z) / std::max(cl2, 1.f), 0.f, 1.f);
            const Vec3 off = q - c * f;
            ok = off.x * off.x + off.y * off.y <= tol * tol && std::fabs(off.z) <= tol * 1.5f;
        }
        if (!ok) break;
        best = std::min(walked, maxDist);
    }
    return best;
}

struct Cine {
    bool on = false;
    uint64_t xuid = 0;
    double t0 = 0, t1 = 0;
    int style = 0;
    float dist = 420, height = 150;
    bool anchored = false;
    float baseYaw = 0;   // the player's view yaw when the shot began
    float startDist = 0; // Follow in: how far back along the trail it starts (what the trail has, up to dist)
    bool third = false;  // asked for the chase camera (the player's body is drawn)
    bool skipped = false;   // Follow in: the player hardly moved before it - no flight (the POV starts right away)
    bool smoothInit = false;
    Vec3 smPos, smLook;  // the springs
    double smT = 0;
    bool traced = false; // wall detection: the camera picks open space with CS2's own traces
    float dirOff = 0, dirPitch = 0;   // the open direction it starts in: degrees round from "behind them", and up
    float dSm = 0;       // how far out it is now (eased)
    float eyeYawSm = 0;  // the player's view yaw, calmed
    float pathYawSm = 0; // the way they came (from their eyes back along their path), calmed
    Vec3 prevEye, vel;   // their movement (for looking ahead)
    double prevEyeT = -1;
    int clamps = 0;      // frames the final check had to pull it in (logged)
    // planned (scouted) flight: a fixed path in the world that ends where their eyes will be when the POV starts
    bool planned = false;
    Vec3 end;            // their eyes at t1 (from scouting)
    float pYaw = 0, pSweep = 0, pElev = 0, pElevEnd = 0, pR = 0;
    bool noChase = false;   // the POV is coming back: no chase cam any more   // start direction from `end`, how far it turns round, up, how far out
};
static Cine g_cine;

// ---- scouting: the player's eyes over the flight's seconds, noted on a fast unrecorded pass before the real one
struct ScoutPt { double t; Vec3 pos, ang; };
static std::vector<ScoutPt> g_scout;
// While scouting, the view hook lets CS2 work out its own first-person camera for the player and reads it ("peek"): that
// is exactly what the POV will show. The model's eye position and angles were off (the flight landed ~30 units low,
// looking another way, then the POV jumped up).
static bool g_peek = false;
static int g_peekUsed = 0, g_peekOff = 0;
static double g_peekDz = 0;
static float g_eyeFixes = 0, g_eyeFixSum = 0;   // scouting: eye positions that had to be lifted off the floor
static uint64_t g_scoutXuid = 0;
static bool g_scouting = false;
void ScoutBegin(uint64_t xuid) {
    std::lock_guard<std::mutex> g(lock);
    g_scout.clear();
    g_peekUsed = g_peekOff = 0;
    g_peekDz = 0;
    g_eyeFixes = g_eyeFixSum = 0;
    g_scoutXuid = xuid;
    g_scouting = true;
}
void ScoutEnd() {
    std::lock_guard<std::mutex> g(lock);
    if (g_scouting) {
        Log("auto cinematic: scouted %d moments of the flight (%.2f-%.2f s)", (int)g_scout.size(),
            g_scout.empty() ? 0.0 : g_scout.front().t, g_scout.empty() ? 0.0 : g_scout.back().t);
        if (g_eyeFixes > 0)
            Log("auto cinematic: the eye position read was too close to the floor in %.0f of them - raised to standing eye "
                "height (on average by %.0f units)", g_eyeFixes, g_eyeFixSum / g_eyeFixes);
        else Log("auto cinematic: eye positions checked against the floor - all fine");
    }
    g_scouting = false;
}
int ScoutSamples() {
    std::lock_guard<std::mutex> g(lock);
    return (int)g_scout.size();
}
// Their eyes can't be at their feet: from a little above the eye position straight down to the floor under it. Less
// than 40 units above that floor (or under it) means the position read isn't their eyes - it is put 64 above the floor
// (standing eye height). Crouching (46) and jumping (more) are left alone. Returns the correction made.
static float FixEyeHeight(Vec3& pos, void* pawn) {
    if (!Game::CanTrace()) return 0.f;
    const float a[3] = {pos.x, pos.y, pos.z + 60.f}, b[3] = {pos.x, pos.y, pos.z - 90.f};
    float f = 1.f;
    if (!Game::TraceLine(a, b, pawn, f) || f >= 1.f) return 0.f;   // nothing under them (in the air)
    const float floorZ = a[2] - f * 150.f;
    const float above = pos.z - floorZ;
    if (above >= 40.f) return 0.f;
    const float fix = floorZ + 64.f - pos.z;
    pos.z = floorZ + 64.f;
    return fix;
}
static void ScoutRecord() {
    if (!g_scouting) return;
    const double t = Game::CurTime();
    if (t <= 0) return;
    if (!g_scout.empty() && t < g_scout.back().t - 0.01) g_scout.clear();   // the demo jumped back: start over
    if (!g_scout.empty() && t <= g_scout.back().t + 0.001) return;
    for (const Calc::PlayerEye& p : g_eyes)
        if (p.xuid == g_scoutXuid && p.pawn) {
            View v = p.eye;
            if (!p.eyeOk) break;
            const float fix = FixEyeHeight(v.pos, p.pawn);
            if (fix != 0.f) { g_eyeFixes += 1; g_eyeFixSum += fix; }
            g_scout.push_back({t, v.pos, v.ang});
            break;
        }
}
// Their eyes at demo time t (between the two nearest notes). False: outside what was scouted.
static bool ScoutAt(double t, Vec3& pos, Vec3* ang = nullptr) {
    if (g_scout.size() < 2 || t < g_scout.front().t - 0.06 || t > g_scout.back().t + 0.06) return false;
    auto it = std::lower_bound(g_scout.begin(), g_scout.end(), t, [](const ScoutPt& a, double v) { return a.t < v; });
    if (it == g_scout.begin()) { pos = it->pos; if (ang) *ang = it->ang; return true; }
    if (it == g_scout.end()) { pos = g_scout.back().pos; if (ang) *ang = g_scout.back().ang; return true; }
    const ScoutPt& b = *it;
    const ScoutPt& a = *(it - 1);
    const float f = (float)std::clamp((t - a.t) / std::max(1e-6, b.t - a.t), 0.0, 1.0);
    pos = a.pos + (b.pos - a.pos) * f;
    if (ang) *ang = {a.ang.x + Wrap180(b.ang.x - a.ang.x) * f, Wrap180(a.ang.y + Wrap180(b.ang.y - a.ang.y) * f), 0.f};
    return true;
}
void CineBegin(uint64_t xuid, double t0, double t1, int style, float dist, float height) {
    std::lock_guard<std::mutex> g(lock);
    g_cine = Cine{};
    g_cine.on = true;
    g_cine.xuid = xuid;
    g_cine.t0 = t0;
    g_cine.t1 = std::max(t1, t0 + 0.2);
    g_cine.style = style;
    g_cine.dist = std::clamp(dist, 50.f, 3000.f);
    g_cine.height = std::clamp(height, -200.f, 2000.f);
    g_chaseCheckAt = 0;   // the chase cam right away (not at the next once-a-second check)
    g_chaseTries = 0;
    g_unzoomed = 0;
}
void CineEnd() {
    std::lock_guard<std::mutex> g(lock);
    g_cine.on = false;
}
bool CineActive() {
    std::lock_guard<std::mutex> g(lock);
    return g_cine.on;
}
void CineDropChase() {
    std::lock_guard<std::mutex> g(lock);
    g_cine.noChase = true;
    g_cine.third = false;
    KeepThirdPerson(false);
}
bool CineSkipped() {
    std::lock_guard<std::mutex> g(lock);
    return g_cine.skipped;
}
// How far along the flight is (0 start, 1 in the eyes): a slow constant drift plus a push that builds up late and
// eases into the eyes - one smooth curve (no seams, so no jolts in speed).
static float CineWeight(float u) {
    u = std::clamp(u, 0.f, 1.f);
    const float drift = 0.1f;
    return drift * u + (1 - drift) * (1 - std::cos(3.14159265f * std::pow(u, 2.2f))) * 0.5f;
}
// Planned flights: a gentle start and a soft arrival (a little speed left at the end, so it still pushes into the eyes).
static float PlanWeight(float u) {
    u = std::clamp(u, 0.f, 1.f);
    const float ss = u * u * u * (u * (u * 6.f - 15.f) + 10.f);   // smootherstep
    return 0.88f * ss + 0.12f * u;
}
static float SmootherStep(float x) {
    x = std::clamp(x, 0.f, 1.f);
    return x * x * x * (x * (x * 6.f - 15.f) + 10.f);
}
static Vec3 AnglesTo(Vec3 from, Vec3 to) {
    const Vec3 d = to - from;
    const float flat = std::sqrt(d.x * d.x + d.y * d.y);
    return {-std::atan2(d.z, flat) * 57.29578f, std::atan2(d.y, d.x) * 57.29578f, 0.f};
}
static Vec3 Forward(Vec3 ang) {
    const float p = ang.x * 0.0174533f, y = ang.y * 0.0174533f;
    return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), -std::sin(p)};
}
static Vec3 Add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
// Direction from the player's eyes: yaw, and elevation above the horizon (degrees).
static Vec3 DirOf(float yaw, float elev) {
    const float y = yaw * 0.0174533f, e = elev * 0.0174533f;
    return {std::cos(e) * std::cos(y), std::cos(e) * std::sin(y), std::sin(e)};
}
// Wall detection: how far from `from` along `dir` (unit) the camera can go - up to `want` - and still be `margin`
// units off anything solid. A narrow cone of five lines (the middle one and four `spread` units out at the far end), so a
// gap thinner than the camera isn't taken and the camera doesn't graze a wall. -1: CS2's trace isn't available.
static float OpenDist(Vec3 from, Vec3 dir, float want, void* ignore, float margin = 16.f, float spread = 12.f) {
    const float len = want + margin;
    if (len < 1.f) return 0.f;
    Vec3 r = {-dir.y, dir.x, 0.f};
    float rl = Len(r);
    if (rl < 0.01f) { r = {1.f, 0.f, 0.f}; rl = 1.f; }
    r = r * (1.f / rl);
    const Vec3 u = {dir.y * r.z - dir.z * r.y, dir.z * r.x - dir.x * r.z, dir.x * r.y - dir.y * r.x};
    const Vec3 end = Add(from, dir * len);
    const Vec3 ends[5] = {end, Add(end, r * spread), Add(end, r * -spread), Add(end, u * spread), Add(end, u * -spread)};
    const float a[3] = {from.x, from.y, from.z};
    float best = len;
    for (int i = 0; i < 5; ++i) {
        const float b[3] = {ends[i].x, ends[i].y, ends[i].z};
        float f = 1.f;
        if (!Game::TraceLine(a, b, ignore, f)) {
            if (i == 0) return -1.f;
            continue;
        }
        best = std::min(best, f * len);
    }
    return std::clamp(best - margin, 0.f, want);
}
// The way the player came: the direction from their eyes to their path 140 units back - only while that part of the path
// is roughly straight (strafing back and forth or standing still has no "way they came"). False: none.
static bool PathYaw(const std::deque<TrailPt>& tr, Vec3 eye, float& yaw) {
    float got = 0;
    const Vec3 p = TrailBack(tr, eye, 140.f, &got);
    const Vec3 d = p - eye;
    const float flat = std::sqrt(d.x * d.x + d.y * d.y);
    if (got < 100.f || flat < 0.75f * got) return false;
    yaw = std::atan2(d.y, d.x) * 57.29578f;
    return true;
}

// ---- planned flight (scouted): a path fixed in the world that ends in their eyes as the POV starts
// The camera starts out from where their eyes will be at the end (`end`) in some direction, and comes in along that
// line, turning round it a little (`sweep`) and coming down to eye level. It does not depend on how they move, so it
// doesn't chase them: they move through the shot and arrive where the camera arrives.
static const float kPlanMargin = 24.f, kPlanSpread = 16.f;   // how far a planned path keeps off walls
static Vec3 PlanPos(Vec3 end, float yaw, float sweep, float elev, float elevEnd, float r, float w) {
    const float sw = SmoothStep(w * 1.15f);
    return Add(end, DirOf(yaw + sweep * sw, elev + (elevEnd - elev) * sw) * (r * (1 - w)));
}
// 1: planned. 0: can't (no scouting, no trace, the demo isn't where scouting saw it) - use the other camera. -1: there is
// no open space around where they end up - no flight.
static int PlanFlight(const View& eye, void* pawn, double now) {
    Vec3 end, endAng, then;
    if (!ScoutAt(g_cine.t1, end, &endAng)) return 0;
    Vec3 thenAng;
    if (!ScoutAt(now, then, &thenAng)) return 0;   // (where they are now - the demo must be where scouting saw it)
    Log("auto cinematic: scouted vs now - %.1f units apart (height %.1f), view %.1f deg apart", Len(then - eye.pos),
        then.z - eye.pos.z, std::fabs(Wrap180(thenAng.y - eye.ang.y)));
    if (Len(then - eye.pos) > 40.f) {   // (scouted and live are both the plain spectator view: they agree closely)
        Log("auto cinematic: the scouted path doesn't match the demo here (%.0f units off) - not planned", Len(then - eye.pos));
        return 0;
    }
    {   // the landing point must be open space at head height: from above it down to it, nothing solid in between
        const float a[3] = {end.x, end.y, end.z + 30.f}, b[3] = {end.x, end.y, end.z};
        float f = 1.f;
        if (Game::TraceLine(a, b, pawn, f) && f < 0.95f) {
            Log("auto cinematic: where the player's eyes will be isn't open space (something %.0f units above it) - no flight for this clip",
                30.f * f);
            return -1;
        }
    }
    const float D = g_cine.dist;
    const float behind = endAng.y + 180.f;
    const Vec3 fwd = Forward(endAng);
    // Shots of different kinds, so the flights don't all look alike: from in front of them (coming round to behind as
    // it closes in), from a side, from behind; low (about their height) or high. Each direction is measured for open
    // space; for every kind the most open direction is kept.
    static const float kYaw[] = {0, 25, -25, 50, -50, 75, -75, 100, -100, 125, -125, 150, -150, 180};
    static const float kElev[] = {5, 14, 26, 40};
    struct Cand { float yo, elev, open; int kind; };
    Cand bestOfKind[6] = {};
    bool haveKind[6] = {};
    float mostOpen = 0;
    for (float e : kElev)
        for (float yo : kYaw) {
            const float o = OpenDist(end, DirOf(behind + yo, e), D, pawn, kPlanMargin, kPlanSpread);
            if (o < 0) return 0;
            mostOpen = std::max(mostOpen, o);
            if (o < 120.f) continue;
            const float ay = std::fabs(yo);
            const int side = ay >= 125.f ? 0 : ay >= 50.f ? 1 : 2;   // front / side / behind
            const int kind = side * 2 + (e >= 26.f ? 1 : 0);          // low / high
            if (!haveKind[kind] || o > bestOfKind[kind].open) { haveKind[kind] = true; bestOfKind[kind] = {yo, e, o, kind}; }
        }
    std::vector<Cand> cands;
    for (int k = 0; k < 6; ++k)
        if (haveKind[k]) cands.push_back(bestOfKind[k]);
    if (cands.empty()) {
        Log("auto cinematic: only %.0f units of open space around where the player ends up - no flight for this clip", mostOpen);
        return -1;
    }
    // Each direction is tried as a few paths: coming round to behind them as it closes in, turning a little, or
    // straight; coming down to their eye level or keeping its height. The straight one that keeps its height is the
    // very line that was found open, so every open direction has at least one path.
    struct Plan { float score; int kind; float yaw, sweep, elev, elevEnd, r; int vis; };
    std::vector<Plan> plans;
    int tried = 0;
    for (const Cand& c : cands) {
        std::vector<float> sweeps = {0.f, 30.f, -30.f};
        if (std::fabs(c.yo) >= 50.f) sweeps.push_back(-c.yo);   // round to behind them
        for (float sweep : sweeps)
            for (int down = 1; down >= 0; --down) {
                ++tried;
                const float elevEnd = down ? std::min(c.elev, 4.f) : c.elev;
                float r = std::min(D, c.open);
                // the whole path in open space: checked every few degrees of the turn (at least sixteen points)
                const int steps = 16 + (int)(std::fabs(sweep) / 6.f);
                if (sweep != 0.f || elevEnd != c.elev)
                    for (int k = 1; k < steps && r >= 120.f; ++k) {
                        const float w = (float)k / steps, sw = SmoothStep(w * 1.15f);
                        const float od = OpenDist(end, DirOf(behind + c.yo + sweep * sw, c.elev + (elevEnd - c.elev) * sw), D * (1 - w), pawn,
                                                  kPlanMargin, kPlanSpread);
                        if (od < 0) return 0;
                        r = std::min(r, od / (1 - w));
                    }
                if (r < 120.f) continue;
                auto at = [&](float u) { return PlanPos(end, behind + c.yo, sweep, c.elev, elevEnd, r, PlanWeight(u)); };
                // how much of the flight they are in the picture (nothing solid between the camera and them)
                int vis = 0;
                for (int k = 0; k < 8; ++k) {
                    const float u = k / 8.f;
                    Vec3 p;
                    if (!ScoutAt(g_cine.t0 + u * (g_cine.t1 - g_cine.t0), p)) continue;
                    p.z -= 14.f;
                    const Vec3 cpos = at(u);
                    const float a[3] = {cpos.x, cpos.y, cpos.z}, b[3] = {p.x, p.y, p.z};
                    float f = 1.f;
                    if (Game::TraceLine(a, b, pawn, f) && f > 0.97f) ++vis;
                }
                // late in the flight it should already look roughly where they will look (no whip at the end)
                Vec3 p8 = end;
                ScoutAt(g_cine.t0 + 0.8 * (g_cine.t1 - g_cine.t0), p8);
                const Vec3 dl = Add(p8, fwd * 150.f) - at(0.8f);
                const float align = (dl.x * fwd.x + dl.y * fwd.y + dl.z * fwd.z) / std::max(1.f, Len(dl));
                // and not in their way (they'd run through the camera)
                float minGap = 1e9f;
                for (int k = 0; k < 25; ++k) {
                    const float u = k / 32.f;
                    Vec3 p;
                    if (!ScoutAt(g_cine.t0 + u * (g_cine.t1 - g_cine.t0), p)) continue;
                    minGap = std::min(minGap, Len(at(u) - p));
                }
                const float score = -0.5f * std::max(0.f, 1.f - minGap / 140.f) + 0.4f * vis / 8.f + 0.25f * std::min(r / D, 1.f) +
                                    0.12f * (align + 1.f) * 0.5f + (sweep != 0.f ? 0.05f : 0.f) + (down ? 0.03f : 0.f) -
                                    (c.elev >= 40.f ? 0.05f : 0.f);
                plans.push_back({score, c.kind, behind + c.yo, sweep, c.elev, elevEnd, r, vis});
            }
    }
    if (plans.empty()) {
        Log("auto cinematic: no clear path into where the player ends up (%d paths tried) - no flight for this clip", tried);
        return -1;
    }
    // Among the good ones (close to the best), take a kind of shot the last clips didn't use.
    float best = -1e9f;
    for (const Plan& pl : plans) best = std::max(best, pl.score);
    static int recent[2] = {-1, -1};
    static std::mt19937 rng((unsigned)GetTickCount64());
    const Plan* pick = nullptr;
    float pickRank = -1e9f;
    for (const Plan& pl : plans) {
        if (pl.score < best - 0.12f) continue;
        float rank = pl.score + std::uniform_real_distribution<float>(0.f, 0.06f)(rng);
        if (pl.kind == recent[0]) rank -= 0.2f;
        else if (pl.kind == recent[1]) rank -= 0.1f;
        if (rank > pickRank) { pickRank = rank; pick = &pl; }
    }
    recent[1] = recent[0];
    recent[0] = pick->kind;
    g_cine.pYaw = pick->yaw;
    g_cine.pSweep = pick->sweep;
    g_cine.pElev = pick->elev;
    g_cine.pElevEnd = pick->elevEnd;
    g_cine.pR = pick->r;
    g_cine.end = end;
    static const char* kKind[] = {"front, low", "front, high", "side, low", "side, high", "behind, low", "behind, high"};
    Log("auto cinematic: planned (%s) - from %.0f units out (%.0f asked), %.0f deg round from behind where they end up, turning "
        "%.0f deg, %.0f -> %.0f deg up; they're in the picture for %d/8 of it (%d paths fit of %d tried, score %.2f, best %.2f)",
        kKind[pick->kind], pick->r, D, Wrap180(pick->yaw - behind), pick->sweep, pick->elev, pick->elevEnd, pick->vis, (int)plans.size(), tried,
        pick->score, best);
    return 1;
}
// The cinematic's view this frame (false: not running, or the player isn't there).
static bool CineView(View& out, bool& third) {
    third = false;
    if (!g_cine.on) return false;
    View eye;
    bool found = false;
    void* pawn = nullptr;
    for (const Calc::PlayerEye& p : g_eyes)
        if (p.xuid == g_cine.xuid && p.pawn) { found = p.eyeOk; eye = p.eye; pawn = p.pawn; break; }
    if (!found) return false;
    FixEyeHeight(eye.pos, pawn);
    const double t = Game::CurTime();
    const float u = (float)std::clamp((t - g_cine.t0) / (g_cine.t1 - g_cine.t0), 0.0, 1.0);
    float w = CineWeight(u);
    const float dtFrame = (float)std::clamp(t - g_cine.smT, 0.0, 0.1);
    Vec3 pos, look;
    static const std::deque<TrailPt> kNoTrail;
    auto trailIt = g_trails.find(g_cine.xuid);
    const std::deque<TrailPt>& trail = trailIt != g_trails.end() ? trailIt->second : kNoTrail;
    if (g_cine.style == 0 && !g_cine.anchored && Game::CanTrace() && !g_scout.empty() && g_scoutXuid == g_cine.xuid) {
        const int plan = PlanFlight(eye, pawn, t);
        if (plan < 0) {
            g_cine.skipped = true;
            g_cine.on = false;
            return false;
        }
        if (plan > 0) {
            g_cine.anchored = true;
            g_cine.planned = true;
        }
    }
    if (g_cine.planned) {
        w = PlanWeight(u);
        // land on what the POV will really show: the game's own camera, as scouted
        Vec3 sp, sa;
        if (ScoutAt(t, sp, &sa)) { eye.pos = sp; eye.ang = sa; }
    }
    if (g_cine.style == 0 && !g_cine.anchored && Game::CanTrace()) {
        // Wall detection: look around the player from their eyes - behind them first (the way they came, or behind where
        // they look if they stood still), then further round, low and higher up - and start where there is the most
        // open space, up to the distance asked for.
        float behind = eye.ang.y + 180.f;
        PathYaw(trail, eye.pos, behind);
        static const float kYaw[] = {0, 20, -20, 40, -40, 65, -65, 90, -90, 120, -120, 150, -150, 180};
        static const float kElev[] = {14, 26, 40, 6};
        float bestScore = -1, bestDist = 0, bestOff = 0, bestElev = 14;
        bool ok = true;
        for (float e : kElev) {
            for (float yo : kYaw) {
                const float d = OpenDist(eye.pos, DirOf(behind + yo, e), g_cine.dist, pawn);
                if (d < 0) { ok = false; break; }
                // open space counts most; behind them and a little above reads best
                const float score = d * (1.f - 0.3f * std::fabs(yo) / 180.f) * (e == 14 ? 1.f : e == 26 ? 0.97f : e == 6 ? 0.93f : 0.9f);
                if (score > bestScore) { bestScore = score; bestDist = d; bestOff = yo; bestElev = e; }
            }
            if (!ok) break;
        }
        if (ok) {
            g_cine.anchored = true;
            g_cine.traced = true;
            g_cine.baseYaw = eye.ang.y;
            g_cine.eyeYawSm = eye.ang.y;
            g_cine.pathYawSm = behind;
            g_cine.prevEye = eye.pos;
            g_cine.prevEyeT = t;
            if (bestDist < 120.f) {
                Log("auto cinematic: only %.0f units of open space around the player - no flight for this clip, the POV starts right away", bestDist);
                g_cine.skipped = true;
                g_cine.on = false;
                return false;
            }
            g_cine.dirOff = bestOff;
            g_cine.dirPitch = bestElev;
            g_cine.startDist = bestDist;
            g_cine.dSm = bestDist;
            Log("auto cinematic: flying in from %.0f units of open space (%.0f asked), %.0f deg round from behind, %.0f deg up",
                bestDist, g_cine.dist, bestOff, bestElev);
        } else Log("auto cinematic: CS2's trace didn't answer - flying along the player's path instead");
    }
    if (g_cine.planned) {
        // the planned path (fixed in the world); the aim is on them while they come, turning to where they look
        pos = PlanPos(g_cine.end, g_cine.pYaw, g_cine.pSweep, g_cine.pElev, g_cine.pElevEnd, g_cine.pR, w);
        {   // safety: the path was checked before the flight; if something is in the way now (a door), keep in front of it
            const Vec3 off = pos - g_cine.end;
            const float have = Len(off);
            if (have > 1.f) {
                const float open = OpenDist(g_cine.end, off * (1.f / have), have, pawn, 12.f, 8.f);
                if (open >= 0 && open < have - 0.5f) {
                    pos = Add(g_cine.end, off * (open / have));
                    if (g_cine.clamps++ == 0) Log("auto cinematic: something was in the planned path - the camera kept in front of it");
                }
            }
        }
        const Vec3 body = eye.pos + Vec3{0, 0, -12.f};
        // (far ahead, at their eye level: aiming at a point close in front of them made the camera dip and look down
        // at the floor as it came in over them)
        const Vec3 ahead = Add(eye.pos, Forward({0.f, eye.ang.y, 0.f}) * 700.f);
        look = body + (ahead - body) * SmoothStep((u - 0.3f) / 0.5f);
    } else if (g_cine.traced) {
        // It keeps to the way they came (so when they walk round a corner it comes round with them), turning to behind
        // where they look for the landing, and down to their eye line. Every frame the line out from their eyes is
        // traced, a wider cone of lines too, and the line from where they will be in a moment: when a wall is about to
        // come between, it eases in early instead of jumping. Whatever happens it is never further out than the clear
        // line from their eyes allows - it can't be in or behind a wall.
        if (t > g_cine.prevEyeT + 0.001 && t - g_cine.prevEyeT < 0.25) {
            const Vec3 v = (eye.pos - g_cine.prevEye) * (1.f / (float)(t - g_cine.prevEyeT));
            if (Len(v) < 600.f) g_cine.vel = g_cine.vel + (v - g_cine.vel) * (1 - std::exp(-(float)(t - g_cine.prevEyeT) / 0.08f));
        }
        g_cine.prevEye = eye.pos;
        g_cine.prevEyeT = t;
        g_cine.eyeYawSm += Wrap180(eye.ang.y - g_cine.eyeYawSm) * (1 - std::exp(-dtFrame / 0.5f));
        float py;
        if (PathYaw(trail, eye.pos, py)) g_cine.pathYawSm += Wrap180(py - g_cine.pathYawSm) * (1 - std::exp(-dtFrame / 0.3f));
        const float base = g_cine.pathYawSm + Wrap180(g_cine.eyeYawSm + 180.f - g_cine.pathYawSm) * SmoothStep((w - 0.6f) / 0.4f);
        const float sw = SmoothStep(w * 1.15f);
        const Vec3 dir = DirOf(base + g_cine.dirOff * (1 - sw), g_cine.dirPitch + (4.f - g_cine.dirPitch) * sw);
        const float want = g_cine.startDist * (1 - w);
        float hard = OpenDist(eye.pos, dir, want, pawn);
        if (hard < 0) hard = want;
        float soft = std::min(hard, std::max(0.f, OpenDist(eye.pos, dir, want, pawn, 16.f, 48.f)));
        const Vec3 ahead = Add(eye.pos, g_cine.vel * 0.7f);
        if (Len(ahead - eye.pos) > 8.f) {   // will a wall be between where they're going and the camera?
            const Vec3 planned = Add(eye.pos, dir * std::min(g_cine.dSm, hard));
            const float a[3] = {ahead.x, ahead.y, ahead.z}, b[3] = {planned.x, planned.y, planned.z};
            float f = 1.f;
            // (from the eye up to where they'll be is checked first: through a wall ahead the guess means nothing)
            const float e0[3] = {eye.pos.x, eye.pos.y, eye.pos.z};
            float fa = 1.f;
            if (Game::TraceLine(e0, a, pawn, fa) && fa > 0.99f && Game::TraceLine(a, b, pawn, f) && f < 0.98f)
                soft = std::min(soft, Len(planned - eye.pos) * f * 0.8f);
        }
        g_cine.dSm += (soft - g_cine.dSm) * (1 - std::exp(-dtFrame / (soft < g_cine.dSm ? 0.1f : 0.35f)));
        g_cine.dSm = std::min(g_cine.dSm, hard + 6.f);   // never closer than 10 units to a wall, even for a frame
        pos = Add(eye.pos, dir * g_cine.dSm);
        look = eye.pos + Forward(eye.ang) * (40.f + 160.f * w) + Vec3{0, 0, -10.f * (1 - w)};
    } else if (g_cine.style == 0) {
        static const std::deque<TrailPt> kNone;
        auto it = g_trails.find(g_cine.xuid);
        const std::deque<TrailPt>& tr = it != g_trails.end() ? it->second : kNone;
        if (!g_cine.anchored) {   // start as far back as the trail goes, up to the distance asked for
            g_cine.anchored = true;
            g_cine.baseYaw = eye.ang.y;
            // only the straight part of their path up to them: from anywhere on it the camera sees them
            const float have = StraightRun(tr, eye.pos, g_cine.dist);
            g_cine.startDist = have;
            if (have < 120.f) {   // they held one spot: a flight of a few units around their head looks wrong
                Log("auto cinematic: the player moved only %.0f units in the seconds before it - no flight for this clip, the POV starts right away", have);
                g_cine.skipped = true;
                g_cine.on = false;
                return false;
            }
            Log("auto cinematic: flying in from %.0f units back along their path (straight part, of %.0f asked)", have, g_cine.dist);
        }
        // if they turn a corner during the flight, the camera comes round it too (stays on the straight part)
        const float d = std::min(g_cine.startDist * (1 - w), StraightRun(tr, eye.pos, g_cine.startDist));
        pos = TrailBack(tr, eye.pos, d, nullptr);
        pos.z += 6.f * (1 - w);   // a touch above their eye line while back
        // aim at the player, a bit ahead of them (what they move into), turning into their own view as it lands
        look = eye.pos + Forward(eye.ang) * (40.f + 160.f * w) + Vec3{0, 0, -10.f * (1 - w)};
    } else {
        if (!g_cine.anchored) { g_cine.anchored = true; g_cine.baseYaw = eye.ang.y; }
        float turn = 30.f, dist = g_cine.dist, up = g_cine.height;
        switch (g_cine.style) {
            case 1: turn = 120.f; break;                          // orbit in: from their side, around to behind them
            case 2: turn = 12.f; dist *= 0.55f; up *= 2.6f; break; // drone: high above, dropping in
            case 3: turn = 180.f; dist *= 0.8f; break;            // front reveal: from in front of them, around
            default: break;
        }
        const float yaw = (g_cine.baseYaw + 180.f + turn * (1 - w)) * 0.0174533f;
        pos = eye.pos + Vec3{std::cos(yaw) * dist, std::sin(yaw) * dist, up} * (1 - w);
        look = eye.pos + Forward(eye.ang) * (60.f * w) + Vec3{0, 0, -8.f * (1 - w)};
    }
    // springs: soft while far, tight near the end (it must land exactly in the eyes)
    const float dt = (float)std::clamp(t - g_cine.smT, 0.0, 0.1);
    g_cine.smT = t;
    if (!g_cine.smoothInit) { g_cine.smoothInit = true; g_cine.smPos = pos; g_cine.smLook = look; }
    else {
        const float tau = 0.08f * (1 - w) + 0.02f;   // (soft enough for steps, tight enough to stay on the path round corners)
        const float k = 1 - std::exp(-dt / tau);
        g_cine.smPos = g_cine.smPos + (pos - g_cine.smPos) * k;
        // the aim is calmer: a flick (an AWP's) turns the camera over a moment instead of whipping it
        const float tauLook = g_cine.planned ? 0.55f * (1 - w) + 0.04f : 0.4f * (1 - w) + 0.03f;
        const float kl = 1 - std::exp(-dt / tauLook);
        g_cine.smLook = g_cine.smLook + (look - g_cine.smLook) * kl;
    }
    const float land = g_cine.planned ? (u - 0.72f) / 0.28f : (u - 0.82f) / 0.18f;
    const float ls = g_cine.planned ? SmootherStep(land) : SmoothStep(land);
    out.pos = g_cine.smPos + (eye.pos - g_cine.smPos) * ls;
    if (g_cine.planned && out.pos.z < eye.pos.z) {   // a planned flight comes in from above or level: never below their eyes
        out.pos.z = eye.pos.z;
        g_cine.smPos.z = std::max(g_cine.smPos.z, eye.pos.z);
    }
    if (g_cine.traced) {
        // the springs lag a little behind the path: check the place it really ends up in, too
        const Vec3 off = out.pos - eye.pos;
        const float have = Len(off);
        if (have > 1.f) {
            const Vec3 dirn = off * (1.f / have);
            const float open = OpenDist(eye.pos, dirn, have, pawn, 8.f, 8.f);
            if (open >= 0 && open < have - 0.5f) {
                out.pos = Add(eye.pos, dirn * open);
                if (ls <= 0) g_cine.smPos = out.pos;
                if (g_cine.clamps++ == 0) Log("auto cinematic: a wall came between - the camera kept to the open side");
            }
        }
    }
    const Vec3 dir = g_cine.smLook - out.pos;
    const Vec3 aimAng = dir.x * dir.x + dir.y * dir.y + dir.z * dir.z > 1.f ? AnglesTo(out.pos, g_cine.smLook) : eye.ang;
    float ks = g_cine.planned ? SmootherStep((u - 0.35f) / 0.65f) : SmoothStep((u - 0.4f) / 0.6f);
    if (g_cine.planned) {   // close to their eyes it already looks the way they look (no dive just before the POV)
        const float close = Len(out.pos - eye.pos);
        ks = std::max(ks, SmootherStep(1.f - close / 160.f));
    }
    out.ang = {aimAng.x + Wrap180(eye.ang.x - aimAng.x) * ks, Wrap180(aimAng.y + Wrap180(eye.ang.y - aimAng.y) * ks), 0.f};
    // the player's body is drawn while the camera is behind them, and hidden before it gets close (no boots and
    // inside-of-the-head frames at the end)
    {
        const Vec3 d = out.pos - eye.pos;
        // planned: third person (chase cam) for the whole flight - a scoped AWP's zoom never shows - until the last
        // few units, hidden in the push
        // (it has to be back in first person well before the POV HUD returns at 92%: switching the POV on while CS2 is
        // still in chase cam left the view frozen where the flight ended, with the player's own body around the camera)
        const float close = g_cine.planned ? 45.f : 75.f;
        third = !g_cine.noChase && u < (g_cine.planned ? 0.84f : 0.9f) && d.x * d.x + d.y * d.y + d.z * d.z > close * close;
    }
    return true;
}


// ---- the view hook's part (game thread): every frame; true when the flight has the view
static View g_out;
static bool g_have = false;
bool ViewValue() {
    std::lock_guard<std::mutex> g(lock);
    g_eyes = Calc::PlayerEyes();
    RecordTrails();   // every player's recent path (the fallback "Follow in" flies along it)
    ScoutRecord();    // the recorder's scouting pass (the flight is planned from it)
    View v;
    bool third = false;
    g_have = CineView(v, third);
    if (g_have) {
        g_out = v;
        g_cine.third = third;
    }
    KeepThirdPerson(g_have && g_cine.third);
    g_peek = false;   // (reading CS2's camera while scouting gave their feet, not their eyes - not used)
    return g_have;
}
void ViewApply(void* setup) {
    std::lock_guard<std::mutex> g(lock);
    uint8_t* s = (uint8_t*)setup;
    if (!g_have) {
        // Scouting: CS2 (or HLAE) works out the view as it would without us, nothing is changed, and that camera -
        // the POV the player will be seen from - is noted for this moment instead of the model's eyes.
        Game::OriginalCalcDemoViewOverride(setup);
        if (!g_peek || g_scout.empty() || !Readable(s + Game::viewOriginOff, 0x18 + 12)) return;
        const float* o = (const float*)(s + Game::viewOriginOff);
        const float* an = (const float*)(s + Game::viewAnglesOff);
        ScoutPt& last = g_scout.back();
        if (std::fabs(last.t - Game::CurTime()) > 0.001 || !std::isfinite(o[0]) || !std::isfinite(an[0])) return;
        const float dx = o[0] - last.pos.x, dy = o[1] - last.pos.y, dz = o[2] - last.pos.z;
        if (dx * dx + dy * dy < 24.f * 24.f && std::fabs(dz) < 48.f) {   // in their head: it is their POV
            last.pos = {o[0], o[1], o[2]};
            last.ang = {an[0], an[1], 0.f};
            ++g_peekUsed;
            g_peekDz += dz;
        } else ++g_peekOff;   // not in their eyes (another view mode): keep the model's
        return;
    }
    if (!Readable(s + Game::viewOriginOff, 0x18 + 12)) return;
    float* o = (float*)(s + Game::viewOriginOff);
    float* an = (float*)(s + Game::viewAnglesOff);
    o[0] = g_out.pos.x; o[1] = g_out.pos.y; o[2] = g_out.pos.z;
    an[0] = g_out.ang.x; an[1] = g_out.ang.y; an[2] = g_out.ang.z;
    // the field of view stays the last unzoomed one (opening a scope doesn't zoom the flight)
    if (Game::viewFovOff > 0 && Readable(s + Game::viewFovOff, 4)) {
        float& f = *(float*)(s + Game::viewFovOff);
        if (f >= 70.f && f <= 140.f) g_unzoomed = f;
        f = g_unzoomed > 0 ? g_unzoomed : 90.f;
    }
}
}  // namespace Cine
