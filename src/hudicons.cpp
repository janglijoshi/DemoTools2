// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
// The HUD's weapon list (right side) with changed knives - see hudicons.h.
//
// What CS2 does (found in client.dll): the weapon list keeps one record per weapon - the weapon's handle at +0, its
// slot at +0x1c, its item definition index at +0x34 (offsets are read from the code below, not assumed). The record
// is made when the weapon first shows up, with the definition the weapon had then; the icon is worked out from it
// ("icons/equipment/<definition name>.svg") by one function, and again only when the record's slot changes.
// A knife changed by DemoTools2 a moment later keeps the default knife's icon.
//
// So: both calls of that function go through DemoTools2 first, which puts the weapon's current definition into the
// record; and records made before the change get it too, with their slot reset so the HUD works the icon out again.
#include "hudicons.h"
#include "game.h"
#include "util.h"
#include <climits>
#include <cstring>
#include <mutex>
#include <vector>

namespace HudIcons {

using IconFn = uintptr_t (*)(void* hud, void* out, uint8_t* rec, uintptr_t slot);
static IconFn g_real = nullptr;
static ptrdiff_t g_defOff = 0;                    // the record's definition index (movzx edx, word [rbx+disp8])
static ptrdiff_t g_slotOff = 0;                   // the record's slot (cmp [r8+disp8], ebx)
static ptrdiff_t g_arrOff = 0, g_countOff = 0;    // the HUD's record list and its size
static void* volatile g_hud = nullptr;            // the weapon list HUD (seen when it works out an icon)
static bool g_ok = false;
static int g_fixed = 0;

// The weapon's definition index now (with DemoTools2's knife in place), 0 if not a weapon.
static uint16_t CurrentDef(uint32_t handle) {
    if (!handle || handle == 0xffffffffu) return 0;
    uint8_t* w = (uint8_t*)Game::FromHandle(handle);
    if (!w || !O.econ_AttributeManager) return 0;
    uint8_t* item = w + O.econ_AttributeManager + O.container_Item;
    if (!Readable(item + O.item_DefIndex, 2)) return 0;
    return *(uint16_t*)(item + O.item_DefIndex);
}

// The record's definition = the weapon's current one. true if it was different.
static bool Fix(uint8_t* rec) {
    if (!rec || !Readable(rec, (size_t)g_defOff + 2)) return false;
    const uint16_t now = CurrentDef(*(uint32_t*)rec);
    uint16_t& def = *(uint16_t*)(rec + g_defOff);
    if (!now || now == 0xffff || now == def) return false;
    def = now;
    if (g_fixed++ < 6) Log("HUD weapon list: icon of weapon def %u brought up to date", (unsigned)now);
    return true;
}

static uintptr_t Hook(void* hud, void* out, uint8_t* rec, uintptr_t slot) {
    g_hud = hud;
    Fix(rec);
    return g_real(hud, out, rec, slot);
}

// The second caller walks the HUD's record list: "mov rax, [r12+arr]; mov r8, [rdi+rax]; ... cmp [r8+slot], ebx;
// ... mov [r8+slot], ebx; ... call". Reads the offsets from its bytes (0 if they aren't there).
static void ReadListOffsets(uint8_t* call) {
    for (uint8_t* p = call - 0x60; p < call; ++p) {
        if (!Readable(p, 8)) continue;
        if (p[0] == 0x49 && p[1] == 0x8B && p[2] == 0x84 && p[3] == 0x24) g_arrOff = *(int32_t*)(p + 4);      // mov rax, [r12+disp32]
        if (p[0] == 0x41 && p[1] == 0x3B && p[2] == 0x9C && p[3] == 0x24) g_countOff = *(int32_t*)(p + 4);    // cmp ebx, [r12+disp32]
        if (p[0] == 0x41 && p[1] == 0x39 && p[2] == 0x58) g_slotOff = p[3];                                     // cmp [r8+disp8], ebx
    }
    if (g_arrOff <= 0 || g_countOff <= 0 || g_slotOff <= 0 || g_slotOff >= g_defOff) g_arrOff = g_countOff = g_slotOff = 0;
}

void Init() {
    uint8_t* code = nullptr;
    size_t size = 0;
    if (!Game::ClientCode(code, size)) return;
    // the icon path string and the code that uses it right after looking up the record's definition:
    //   movzx edx, word [rbx+def] ; mov r8b, 1 ; mov rcx, rax ; call GetItemDefinition ; test rax, rax ; je ;
    //   mov ecx, 0xffff ; cmp [rax+0x10], cx ; ... lea rdx, ["file://{images}/icons/equipment/%s.svg"]
    static const uint8_t kSig[] = {0x41, 0xB0, 0x01, 0x48, 0x8B, 0xC8, 0xE8};
    std::vector<uint8_t*> hits;
    for (size_t i = 4; i + 40 <= size; ++i) {
        uint8_t* p = code + i;
        if (p[-4] != 0x0F || p[-3] != 0xB7 || p[-2] != 0x53 || std::memcmp(p, kSig, sizeof kSig) != 0) continue;
        uint8_t* q = p + 11;   // after the call
        if (q[0] != 0x48 || q[1] != 0x85 || q[2] != 0xC0 || q[5] != 0xB9 || *(uint32_t*)(q + 6) != 0xffff) continue;
        // the lea of the icon string within the next 0x40 bytes
        bool icon = false;
        for (uint8_t* l = q; l < q + 0x40 && !icon; ++l) {
            if (l[0] != 0x48 || l[1] != 0x8D || l[2] != 0x15) continue;
            const char* s = (const char*)(l + 7 + *(int32_t*)(l + 3));
            icon = Readable(s, 40) && std::strncmp(s, "file://{images}/icons/equipment/%s.svg", 38) == 0;
        }
        if (icon) hits.push_back(p);
    }
    if (hits.size() != 1) { Log("HUD weapon list: %zu match(es) for its icon code (1 expected) - knife icons not fixed", hits.size()); return; }
    g_defOff = hits[0][-1];
    // the function's start: a 16-byte boundary right after int3 padding; it must take the record in r8 (mov rbx, r8)
    uint8_t* fn = nullptr;
    for (uint8_t* s = hits[0]; s > hits[0] - 0x400 && s > code; --s)
        if (((uintptr_t)s & 15) == 0 && s[-1] == 0xCC) { fn = s; break; }
    bool takesR8 = false;
    for (uint8_t* p = fn; fn && p < fn + 0x40 && !takesR8; ++p) takesR8 = p[0] == 0x49 && p[1] == 0x8B && p[2] == 0xD8;   // mov rbx, r8
    if (!fn || !takesR8) { Log("HUD weapon list: its icon function wasn't recognised - knife icons not fixed"); return; }
    std::vector<uint8_t*> calls;
    for (size_t i = 0; i + 5 <= size; ++i)
        if (code[i] == 0xE8 && code + i + 5 + *(int32_t*)(code + i + 1) == fn) calls.push_back(code + i);
    if (calls.empty() || calls.size() > 4) { Log("HUD weapon list: %zu call(s) of its icon function - knife icons not fixed", calls.size()); return; }
    for (uint8_t* c : calls) if (!g_arrOff) ReadListOffsets(c);
    uint8_t* jump = AllocNear(fn);
    if (!jump) return;
    {   // jmp [rip+0]; dq Hook
        const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
        void* target = (void*)&Hook;
        std::memcpy(jump, j, 6);
        std::memcpy(jump + 6, &target, 8);
        FlushInstructionCache(GetCurrentProcess(), jump, 14);
    }
    g_real = (IconFn)fn;
    int patched = 0;
    for (uint8_t* c : calls) {
        const int64_t rel = (int64_t)(jump - (c + 5));
        if (rel < INT32_MIN || rel > INT32_MAX) continue;
        const int32_t r = (int32_t)rel;
        DWORD old;
        if (!VirtualProtect(c + 1, 4, PAGE_EXECUTE_READWRITE, &old)) continue;
        std::memcpy(c + 1, &r, 4);
        VirtualProtect(c + 1, 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), c, 5);
        ++patched;
    }
    g_ok = patched > 0;
    Log("HUD weapon list: icon function at client.dll+0x%llx (definition +0x%x, slot +0x%x, list +0x%x/+0x%x), %d of %zu call(s) redirected",
        (unsigned long long)(fn - (uint8_t*)GetModuleHandleA("client.dll")), (unsigned)g_defOff, (unsigned)g_slotOff, (unsigned)g_arrOff,
        (unsigned)g_countOff, patched, calls.size());
}

// Records made before a knife was changed: their definition is put right and their slot reset, so the HUD works
// out the icon again the next time it goes through its list. Game thread, a few times a second.
void OnFrame() {
    if (!g_ok || !g_arrOff) return;
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 250;
    uint8_t* hud = (uint8_t*)g_hud;
    if (!hud || !Readable(hud + g_arrOff, 8) || !Readable(hud + g_countOff, 4)) return;
    const int n = *(int*)(hud + g_countOff);
    uint8_t** recs = *(uint8_t***)(hud + g_arrOff);
    if (n <= 0 || n > 64 || !Readable(recs, (size_t)n * 8)) return;
    for (int i = 0; i < n; ++i) {
        uint8_t* rec = recs[i];
        if (!rec || !Readable(rec, (size_t)g_defOff + 2)) continue;
        if (Fix(rec)) *(int32_t*)(rec + g_slotOff) = -1;   // "slot changed": the HUD works the icon out again
    }
}

}  // namespace HudIcons
