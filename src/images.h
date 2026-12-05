// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once
#include <cstdint>
#include <string>

// Pictures of items for the window (finishes, knives, gloves, stickers, charms, agents). Where each picture is comes
// from images.gen.h; the picture is downloaded from Steam's image servers the first time it is shown (a background
// thread) and kept in <DemoTools2>\cache\pictures, so it is only downloaded once.
namespace Images {
extern bool enabled;                          // "Item pictures" (DemoTools2.cfg: item_pictures)

// Where the picture is ("" if there is none).
std::string Skin(uint16_t def, int paint);    // a finish
std::string Weapon(uint16_t def);             // a gun, knife or glove type without finish
std::string Sticker(int id);
std::string Charm(int id);
std::string Agent(const std::string& model);  // "agents/models/....vmdl"

// Window thread (OpenGL context current). The picture's texture, or 0 while it is downloaded / if it failed;
// asking for it starts the download. w/h: its size.
uint64_t Texture(const std::string& url, int* w = nullptr, int* h = nullptr);
bool Failed(const std::string& url);          // couldn't be downloaded or read
void Prefetch(const std::string& url);        // download it now, it will be shown soon
}
