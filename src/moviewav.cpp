// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
// CS2's own movie sound (startmovie ... wav), written where DemoTools2 wants it - see moviewav.h.
#include "moviewav.h"
#include "game.h"
#include "util.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>

namespace MovieWav {

// The movie name CS2 is given: only DemoTools2 uses it, so only our file is redirected.
static const wchar_t kKeyW[] = L"demotools2-sound-5d1e7c94.wav";
static const char kKey[] = "demotools2-sound-5d1e7c94";

using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateDirectoryWFn = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
static CreateFileWFn g_createFile = nullptr;
static CreateDirectoryWFn g_createDir = nullptr;
static GetFileAttributesExWFn g_getAttr = nullptr;
static bool g_installed = false;

static std::mutex g_lock;
static std::wstring g_target;                  // where the sound goes
static std::atomic<bool> g_active{false};      // between Begin and End
static std::atomic<ULONGLONG> g_until{0};      // after End: CS2 opens the file once more to finish its header

static bool Redirecting() { return g_active || GetTickCount64() < g_until; }

static bool IsOurs(LPCWSTR name) {
    if (!name) return false;
    const size_t n = wcslen(name), k = wcslen(kKeyW);
    if (n < k) return false;
    for (size_t i = 0; i < k; ++i)
        if (std::towlower(name[n - k + i]) != kKeyW[i]) return false;
    return true;
}
static std::wstring Target() {
    std::lock_guard<std::mutex> g(g_lock);
    return g_target;
}

static HANDLE WINAPI HkCreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    if (Redirecting() && IsOurs(name)) {
        const std::wstring t = Target();
        if (!t.empty()) return g_createFile(t.c_str(), access, share, sa, disp, flags, tmpl);
    }
    return g_createFile(name, access, share, sa, disp, flags, tmpl);
}
static BOOL WINAPI HkGetFileAttributesExW(LPCWSTR name, GET_FILEEX_INFO_LEVELS lvl, LPVOID info) {
    if (Redirecting() && IsOurs(name)) {
        const std::wstring t = Target();
        if (!t.empty()) return g_getAttr(t.c_str(), lvl, info);
    }
    return g_getAttr(name, lvl, info);
}
// CS2 makes its "movie" folder for the file: not while DemoTools2 records (the file goes elsewhere).
static BOOL WINAPI HkCreateDirectoryW(LPCWSTR path, LPSECURITY_ATTRIBUTES sa) {
    if (g_active && path) {
        std::wstring p(path);
        for (auto& c : p) c = (wchar_t)std::towlower(c);
        while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
        if (p.size() >= 11 && (p.compare(p.size() - 11, 11, L"\\csgo\\movie") == 0 || p.compare(p.size() - 11, 11, L"/csgo/movie") == 0)) {
            SetLastError(ERROR_ALREADY_EXISTS);
            return TRUE;
        }
    }
    return g_createDir(path, sa);
}

// One import of tier0.dll, from any KERNEL32 / api-ms-win-core-file DLL it lists, pointed at `hook`.
static bool PatchImport(HMODULE mod, const char* func, void* hook, void** orig) {
    auto base = (uint8_t*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    for (auto d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; ++d) {
        const char* dll = (const char*)(base + d->Name);
        if (_strnicmp(dll, "kernel32", 8) != 0 && _strnicmp(dll, "api-ms-win-core-file", 20) != 0) continue;
        if (!d->OriginalFirstThunk) continue;
        auto names = (IMAGE_THUNK_DATA64*)(base + d->OriginalFirstThunk);
        auto slots = (IMAGE_THUNK_DATA64*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (std::strcmp((const char*)ibn->Name, func) != 0) continue;
            DWORD old;
            if (!VirtualProtect(&slots->u1.Function, 8, PAGE_READWRITE, &old)) return false;
            *orig = (void*)slots->u1.Function;   // also another tool's hook (HLAE patches the same table): it stays in the chain
            slots->u1.Function = (ULONGLONG)hook;
            VirtualProtect(&slots->u1.Function, 8, old, &old);
            return true;
        }
    }
    return false;
}

bool Install() {
    if (g_installed) return true;
    HMODULE t0 = GetModuleHandleA("tier0.dll");
    if (!t0) { Log("sound: tier0.dll not loaded - DTRecord records without game sound"); return false; }
    void *a = nullptr, *b = nullptr, *c = nullptr;
    const bool okA = PatchImport(t0, "CreateFileW", (void*)&HkCreateFileW, &a);
    if (okA) g_createFile = (CreateFileWFn)a;
    const bool okB = PatchImport(t0, "GetFileAttributesExW", (void*)&HkGetFileAttributesExW, &b);
    if (okB) g_getAttr = (GetFileAttributesExWFn)b;
    const bool okC = PatchImport(t0, "CreateDirectoryW", (void*)&HkCreateDirectoryW, &c);
    if (okC) g_createDir = (CreateDirectoryWFn)c;
    g_installed = okA;   // CreateFileW is the one that matters; the others only tidy up
    if (!okB) g_getAttr = (GetFileAttributesExWFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetFileAttributesExW");
    if (!okC) g_createDir = (CreateDirectoryWFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateDirectoryW");
    Log("sound: CS2's movie sound %s (file %s, attributes %s, folder %s)", g_installed ? "can be recorded by DTRecord" : "NOT available to DTRecord",
        okA ? "ok" : "no", okB ? "ok" : "no", okC ? "ok" : "no");
    return g_installed;
}

bool Available(std::string* why) {
    if (!g_installed) { if (why) *why = "CS2's movie sound couldn't be redirected (see DemoTools2.log)"; return false; }
    return true;
}

bool Begin(const std::string& wav, std::string* why) {
    if (!Available(why)) return false;
    if (g_active) End();
    const int n = MultiByteToWideChar(CP_UTF8, 0, wav.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, wav.c_str(), -1, w.data(), n);
    DeleteFileW(w.c_str());   // a file left from an earlier try
    {
        std::lock_guard<std::mutex> g(g_lock);
        g_target = w;
    }
    g_until = 0;
    g_active = true;
    Game::ExecuteCommand((std::string("startmovie ") + kKey + " wav").c_str());
    Log("sound: CS2's movie sound -> %s", wav.c_str());
    return true;
}

void End() {
    if (!g_active) return;
    Game::ExecuteCommand("endmovie");
    g_until = GetTickCount64() + 30000;   // CS2 opens the file again to finish it
    g_active = false;
}

bool Active() { return g_active; }

}  // namespace MovieWav
