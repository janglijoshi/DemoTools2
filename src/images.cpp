// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
// Item pictures for the window - see images.h.
#include "images.h"
#include "images.gen.h"
#include "util.h"
#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <GL/gl.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <iterator>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Images {

bool enabled = true;

// ------------------------------------------------------------------ where the pictures are
static std::string Expand(const char* u) {
    if (!u || !*u) return {};
    if (*u >= '0' && *u <= '9') {
        const int p = *u - '0';
        if (p >= (int)(sizeof kImgPrefix / sizeof kImgPrefix[0])) return {};
        std::string url = std::string(kImgPrefix[p]) + (u + 1);
        if (p <= 1) url += "/256fx192f";   // Steam's economy images: a small one is enough
        return url;
    }
    return u;
}
static const char* Find(const ImgKey* t, int n, uint32_t key) {
    const ImgKey* e = std::lower_bound(t, t + n, key, [](const ImgKey& a, uint32_t k) { return a.key < k; });
    return e != t + n && e->key == key ? e->url : nullptr;
}
std::string Skin(uint16_t def, int paint) { return paint > 0 ? Expand(Find(kImgSkins, kNumImgSkins, ((uint32_t)def << 16) | (uint32_t)paint)) : Weapon(def); }
std::string Weapon(uint16_t def) { return Expand(Find(kImgWeapons, kNumImgWeapons, def)); }
std::string Sticker(int id) { return id > 0 ? Expand(Find(kImgStickers, kNumImgStickers, (uint32_t)id)) : std::string(); }
std::string Charm(int id) { return id > 0 ? Expand(Find(kImgCharms, kNumImgCharms, (uint32_t)id)) : std::string(); }
std::string Agent(const std::string& model) {
    std::string m = model;
    for (char& ch : m) ch = (char)std::tolower((unsigned char)ch);
    for (int i = 0; i < kNumImgAgents; ++i)
        if (m == kImgAgents[i].name) return Expand(kImgAgents[i].url);
    return {};
}

// ------------------------------------------------------------------ download, cache, decode (background thread)
struct Pic {
    enum State { Queued, Ready, Failed, Uploaded } state = Queued;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    GLuint tex = 0;
    uint64_t lastUse = 0;
};
static std::mutex g_lock;
static std::condition_variable g_wake;
static std::unordered_map<std::string, Pic> g_pics;
static std::deque<std::string> g_queue;      // newest first: what the mouse is on now
static std::thread g_thread;
static std::atomic<bool> g_started{false};
static uint64_t g_frame = 0;
static int g_failLogged = 0;

static std::string CachePath(const std::string& url) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : url) { h ^= ch; h *= 1099511628211ull; }
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.img", (unsigned long long)h);
    return DllFolder() + "cache\\pictures\\" + name;
}

static bool Download(const std::string& url, std::vector<uint8_t>& out) {
    std::wstring w(url.begin(), url.end());
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) return false;
    static HINTERNET session = WinHttpOpen(L"DemoTools2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 5000, 5000, 8000, 10000);
    bool ok = false;
    HINTERNET con = WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, size = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail)) { ok = false; break; }
                if (!avail) break;
                const size_t at = out.size();
                out.resize(at + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, out.data() + at, avail, &got)) { ok = false; break; }
                out.resize(at + got);
                if (out.size() > (8u << 20)) { ok = false; break; }
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    return ok && !out.empty();
}

// PNG / JPEG / WebP... -> RGBA, at most 320 px wide (WIC, built into Windows)
static bool Decode(const std::vector<uint8_t>& data, std::vector<uint8_t>& rgba, int& w, int& h) {
    static IWICImagingFactory* f = nullptr;
    if (!f && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    bool ok = false;
    IWICStream* st = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* sc = nullptr;
    IWICFormatConverter* conv = nullptr;
    if (SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory((BYTE*)data.data(), (DWORD)data.size())) &&
        SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) && SUCCEEDED(dec->GetFrame(0, &frame))) {
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        IWICBitmapSource* src = frame;
        if (fw > 320 && fh) {
            const UINT nw = 320, nh = std::max<UINT>(1, (UINT)((uint64_t)fh * 320 / fw));
            if (SUCCEEDED(f->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(frame, nw, nh, WICBitmapInterpolationModeFant))) { src = sc; fw = nw; fh = nh; }
        }
        if (fw && fh && fw <= 4096 && fh <= 4096 && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            rgba.resize((size_t)fw * fh * 4);
            if (SUCCEEDED(conv->CopyPixels(nullptr, fw * 4, (UINT)rgba.size(), rgba.data()))) { w = (int)fw; h = (int)fh; ok = true; }
        }
    }
    if (conv) conv->Release();
    if (sc) sc->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (st) st->Release();
    return ok;
}

static void Worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CreateDirectoryA((DllFolder() + "cache").c_str(), nullptr);
    CreateDirectoryA((DllFolder() + "cache\\pictures").c_str(), nullptr);
    for (;;) {
        std::string url;
        {
            std::unique_lock<std::mutex> g(g_lock);
            g_wake.wait(g, [] { return !g_queue.empty(); });
            url = g_queue.front();
            g_queue.pop_front();
        }
        std::vector<uint8_t> data, rgba;
        int w = 0, h = 0;
        const std::string file = CachePath(url);
        {
            std::ifstream in(file, std::ios::binary);
            if (in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        bool fresh = false;
        if (data.empty()) fresh = Download(url, data);
        bool ok = !data.empty() && Decode(data, rgba, w, h);
        if (!ok && !fresh) {   // a broken cached file: get it again
            data.clear();
            fresh = Download(url, data);
            ok = fresh && Decode(data, rgba, w, h);
        }
        if (ok && fresh) {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.write((const char*)data.data(), (std::streamsize)data.size());
        }
        std::lock_guard<std::mutex> g(g_lock);
        Pic& p = g_pics[url];
        if (ok) { p.rgba = std::move(rgba); p.w = w; p.h = h; p.state = Pic::Ready; }
        else {
            p.state = Pic::Failed;
            if (g_failLogged++ < 5) Log("item pictures: couldn't get %s (no internet, or Steam's image servers unreachable?)", url.c_str());
        }
    }
}

static void Request(const std::string& url, Pic& p) {
    if (p.state != Pic::Queued) return;
    auto it = std::find(g_queue.begin(), g_queue.end(), url);
    if (it != g_queue.end()) g_queue.erase(it);
    g_queue.push_front(url);   // newest first
    while (g_queue.size() > 48) {   // the mouse moved on: forget the oldest requests
        g_pics.erase(g_queue.back());
        g_queue.pop_back();
    }
    if (!g_started.exchange(true)) g_thread = std::thread(Worker), g_thread.detach();
    g_wake.notify_one();
}

void Prefetch(const std::string& url) {
    if (!enabled || url.empty()) return;
    std::lock_guard<std::mutex> g(g_lock);
    auto it = g_pics.find(url);
    if (it == g_pics.end()) Request(url, g_pics[url]);
}

uint64_t Texture(const std::string& url, int* w, int* h) {
    if (!enabled || url.empty()) return 0;
    std::lock_guard<std::mutex> g(g_lock);
    ++g_frame;
    auto it = g_pics.find(url);
    if (it == g_pics.end()) { Request(url, g_pics[url]); return 0; }
    Pic& p = it->second;
    p.lastUse = g_frame;
    if (p.state == Pic::Ready) {   // upload (this thread has the window's OpenGL context)
        glGenTextures(1, &p.tex);
        glBindTexture(GL_TEXTURE_2D, p.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p.w, p.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p.rgba.data());
        p.rgba.clear();
        p.rgba.shrink_to_fit();
        p.state = Pic::Uploaded;
        // keep at most ~250 pictures on the graphics card: free the ones not used for the longest time
        int uploaded = 0;
        for (auto& kv : g_pics) uploaded += kv.second.state == Pic::Uploaded;
        while (uploaded > 250) {
            auto oldest = g_pics.end();
            for (auto q = g_pics.begin(); q != g_pics.end(); ++q)
                if (q->second.state == Pic::Uploaded && &q->second != &p && (oldest == g_pics.end() || q->second.lastUse < oldest->second.lastUse)) oldest = q;
            if (oldest == g_pics.end()) break;
            glDeleteTextures(1, &oldest->second.tex);
            g_pics.erase(oldest);
            --uploaded;
        }
        it = g_pics.find(url);
        if (it == g_pics.end()) return 0;
    }
    Pic& q = it->second;
    if (q.state != Pic::Uploaded) return 0;
    if (w) *w = q.w;
    if (h) *h = q.h;
    return (uint64_t)q.tex;
}

bool Failed(const std::string& url) {
    std::lock_guard<std::mutex> g(g_lock);
    auto it = g_pics.find(url);
    return it != g_pics.end() && it->second.state == Pic::Failed;
}

}  // namespace Images
