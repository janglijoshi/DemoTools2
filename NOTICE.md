# Notices

DemoTools2 is Copyright (c) 2026 janglijoshi and released under the MIT License. See [LICENSE](LICENSE).

The parts below are not covered by the DemoTools2 licence notice. They belong to their authors and keep their own licences.

| Component | Where | Licence |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut and contributors | `third_party/imgui/` | MIT ([LICENSE.txt](third_party/imgui/LICENSE.txt)) |
| stb_truetype, stb_rect_pack, stb_textedit by Sean Barrett (bundled with Dear ImGui) | `third_party/imgui/imstb_*.h` | MIT or public domain (see the files) |

## Credits (no code copied)

* [HLAE / advancedfx](https://github.com/advancedfx/advancedfx): the `mirv_loadlibrary` workflow, the idea of `mirv_calc`,
  and published knowledge about CS2's schema tables, engine function numbers and code patterns.
* [cs2-dumper](https://github.com/a2x/cs2-dumper): reference offsets used as fallbacks.

## Game data

Item, sticker, charm and agent names and numbers in `src/catalog.gen.h` and `src/extras.gen.h` come from Counter-Strike 2's
game files. Counter-Strike 2, CS2, Steam and Valve are trademarks of Valve Corporation. DemoTools2 is not affiliated with or
endorsed by Valve Corporation or the advancedfx / HLAE project.

The picture addresses in `src/images.gen.h` (where Steam's image servers keep each item's picture) were collected from
[ByMykel's CSGO-API](https://github.com/ByMykel/CSGO-API) (MIT License, Copyright (c) ByMykel) by `tools/gen_images.py`.
The pictures themselves are not included: DemoTools2 downloads each one from Steam's image servers the first time it is
shown and keeps it in its `cache\pictures` folder. They belong to Valve Corporation.
