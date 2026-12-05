// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
// The HUD's weapon list (right side) with changed knives - see hudicons.h.
//
// What CS2 does (found in client.dll, build 14201 and older):
//   Add(list, weaponHandle, itemView, ...)  - puts one weapon into the list. Its icon is chosen right there, once, from
//       the item's definition ("icons/equipment/<name>.svg"); the function is recognised by the
//       "weapon-selection-item--rarity-%d" text it uses.
//   Sync(list, pawn)  - runs on a short timer: entries whose weapon is gone (handle -1, entity missing, other owner)
//       are removed, then every weapon the pawn has that isn't in the list is added. Its entries: count at +C, array at
//       +A, 0x48 bytes each, the weapon's handle at +H (read from Sync's code:
//       movsxd rax,edi; lea rcx,[rax+8*rax]; mov rax,[r15+A]; mov edx,[rax+8*rcx+H]).
// A knife DemoTools2 changes keeps its handle, so it is never added again and keeps the icon of the knife it was added
// as (the demo's default knife) - in the POV HUD and in the GOTV HUD alike.
//
// So: the calls to Add go through DemoTools2, which notes which knife each entry was made for. When a knife is a
// different one now, its entry's handle is set to -1; the next Sync removes it and adds the knife again, with the new
// icon. (2.2 - 2.2.6 changed records of another function by mistake: that one is the kill feed's.)
#include "hudicons.h"
#include "game.h"
#include "util.h"
#include <climits>
#include <cstring>
#include <mutex>
#include <vector>

namespace HudIcons {

using AddFn = uintptr_t (*)(void* list, uintptr_t handle, uint8_t* item, uintptr_t a4);
static AddFn g_add = nullptr;
static int g_countOff = 0, g_arrOff = 0, g_handleOff = 0;
static const int kStride = 0x48;
static bool g_ok = false;

struct Entry { void* list; uint32_t handle; uint16_t def; };
static std::mutex g_lock;
static std::vector<Entry> g_entries;   // what each list entry was made for
static void* g_lists[8] = {};
static int g_redone = 0;

static bool IsKnifeDef(uint16_t d) { return d == 41 || d == 42 || d == 59 || (d >= 500 && d < 600); }

// The weapon's definition index now (with DemoTools2's knife in place); 0 if the handle isn't exactly a weapon.
static uint16_t CurrentDef(uint32_t handle) {
    if (!handle || handle >= 0xfffffffeu) return 0;
    uint8_t* w = (uint8_t*)Game::FromHandleExact(handle);
    if (!w || !O.econ_AttributeManager) return 0;
    const char* dn = Game::DesignerName(w);
    if (!dn || std::strncmp(dn, "weapon_", 7) != 0) return 0;
    uint8_t* item = w + O.econ_AttributeManager + O.container_Item;
    if (!Readable(item + O.item_DefIndex, 2)) return 0;
    const uint16_t def = *(uint16_t*)(item + O.item_DefIndex);
    return def >= 1 && def < 1000 ? def : 0;
}

static uintptr_t AddHook(void* list, uintptr_t handle, uint8_t* item, uintptr_t a4) {
    const uint32_t h = (uint32_t)handle;
    if (list && h < 0xfffffffeu && item && O.item_DefIndex && Readable(item + O.item_DefIndex, 2)) {
        const uint16_t def = *(uint16_t*)(item + O.item_DefIndex);
        std::lock_guard<std::mutex> g(g_lock);
        bool known = false;
        for (void*& l : g_lists) {
            if (l == list) { known = true; break; }
            if (!l) { l = list; known = true; break; }
        }
        if (!known) g_lists[0] = list;
        bool found = false;
        for (Entry& e : g_entries)
            if (e.list == list && e.handle == h) { e.def = def; found = true; break; }
        if (!found) {
            if (g_entries.size() > 512) g_entries.erase(g_entries.begin(), g_entries.begin() + 256);
            g_entries.push_back({list, h, def});
        }
    }
    return g_add(list, handle, item, a4);
}

static uint8_t* FindAddFunction(uint8_t* code, size_t size) {
    // the text, then the code that uses it (lea r, [rip+text]), then the function's start (after int3 padding)
    static const char kText[] = "weapon-selection-item--rarity-%d";
    HMODULE mod = GetModuleHandleA("client.dll");
    if (!mod) return nullptr;
    const uint8_t* base = (const uint8_t*)mod;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const uint8_t* text = nullptr;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections && !text; ++i, ++sec) {
        if (std::memcmp(sec->Name, ".rdata", 6) != 0) continue;
        const uint8_t* s = base + sec->VirtualAddress;
        const size_t n = sec->Misc.VirtualSize;
        for (size_t k = 0; k + sizeof kText <= n; ++k)
            if (s[k] == 'w' && std::memcmp(s + k, kText, sizeof kText) == 0) { text = s + k; break; }
    }
    if (!text) return nullptr;
    static const uint8_t kStart[] = {0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x4C, 0x24, 0x08};
    for (size_t i = 0; i + 7 <= size; ++i) {
        uint8_t* p = code + i;
        if ((p[0] != 0x48 && p[0] != 0x4C) || p[1] != 0x8D || (p[2] & 0xC7) != 0x05) continue;   // lea r, [rip+x]
        if (p + 7 + *(int32_t*)(p + 3) != text) continue;
        for (uint8_t* s = p; s > p - 0x2000 && s > code; --s)
            if (((uintptr_t)s & 15) == 0 && s[-1] == 0xCC) {   // mov [rsp+20],r9; mov [rsp+18],r8; mov [rsp+8],rcx
                if (std::memcmp(s, kStart, sizeof kStart) == 0) return s;
                break;
            }
    }
    return nullptr;
}

void Init() {
    uint8_t* code = nullptr;
    size_t size = 0;
    if (!Game::ClientCode(code, size)) return;
    uint8_t* fn = FindAddFunction(code, size);
    if (!fn) { Log("HUD weapon list: its add function wasn't found - knife icons not fixed"); return; }
    std::vector<uint8_t*> calls;
    for (size_t i = 0; i + 5 <= size; ++i)
        if (code[i] == 0xE8 && code + i + 5 + *(int32_t*)(code + i + 1) == fn) calls.push_back(code + i);
    if (calls.empty() || calls.size() > 4) { Log("HUD weapon list: %zu call(s) of its add function - knife icons not fixed", calls.size()); return; }
    // the list's layout, from Sync (the caller that walks the list before adding)
    for (uint8_t* c : calls)
        for (uint8_t* b = c - 0x500; b < c && !g_arrOff; ++b)
            if (b[0] == 0x48 && b[1] == 0x63 && b[2] == 0xC7 && b[3] == 0x48 && b[4] == 0x8D && b[5] == 0x0C && b[6] == 0xC0 && b[7] == 0x49 &&
                b[8] == 0x8B && b[9] == 0x47 && b[11] == 0x8B && b[12] == 0x54 && b[13] == 0xC8) {
                g_arrOff = b[10];
                g_handleOff = b[14];
                for (uint8_t* q = b; q < b + 0xC0; ++q)   // cmp edi, [r15+C]
                    if (q[0] == 0x41 && q[1] == 0x3B && q[2] == 0x7F) { g_countOff = q[3]; break; }
            }
    if (!g_arrOff || !g_countOff || g_handleOff + 4 > kStride) {
        Log("HUD weapon list: its entries weren't recognised - knife icons not fixed");
        g_arrOff = g_countOff = g_handleOff = 0;
        return;
    }
    g_add = (AddFn)fn;
    uint8_t* jump = AllocNear(fn);
    if (!jump) return;
    {   // jmp [rip+0]; dq AddHook
        const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
        void* target = (void*)&AddHook;
        std::memcpy(jump, j, 6);
        std::memcpy(jump + 6, &target, 8);
        FlushInstructionCache(GetCurrentProcess(), jump, 14);
    }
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
    g_ok = patched == (int)calls.size();
    Log("HUD weapon list: add function at client.dll+0x%llx (entries: count +0x%x, array +0x%x, handle +0x%x), %d of %zu call(s) redirected",
        (unsigned long long)(fn - (uint8_t*)GetModuleHandleA("client.dll")), (unsigned)g_countOff, (unsigned)g_arrOff, (unsigned)g_handleOff,
        patched, calls.size());
}

// Entries made for a knife that is another one now: handle -1, so the list's next update removes the entry and adds
// the knife again with its icon. Game thread, a few times a second.
void OnFrame() {
    if (!g_ok) return;
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 200;
    std::lock_guard<std::mutex> g(g_lock);
    for (void*& listPtr : g_lists) {
        uint8_t* list = (uint8_t*)listPtr;
        if (!list) continue;
        if (!Readable(list + g_countOff, 4) || !Readable(list + g_arrOff, 8)) { listPtr = nullptr; continue; }
        const int n = *(int*)(list + g_countOff);
        uint8_t* arr = *(uint8_t**)(list + g_arrOff);
        if (n <= 0 || n > 64 || !arr || !Readable(arr, (size_t)n * kStride)) continue;
        for (int i = 0; i < n; ++i) {
            uint32_t& h = *(uint32_t*)(arr + i * kStride + g_handleOff);
            if (h >= 0xfffffffeu) continue;
            for (auto e = g_entries.begin(); e != g_entries.end(); ++e) {
                if (e->list != list || e->handle != h) continue;
                const uint16_t cur = CurrentDef(h);
                if (cur && cur != e->def && (IsKnifeDef(cur) || IsKnifeDef(e->def))) {
                    if (g_redone++ < 6) Log("HUD weapon list: knife %u was shown as %u - its entry is made again", (unsigned)cur, (unsigned)e->def);
                    h = 0xffffffffu;   // "weapon gone": removed and added again by the list's next update
                    g_entries.erase(e);
                }
                break;
            }
        }
    }
}

}  // namespace HudIcons
