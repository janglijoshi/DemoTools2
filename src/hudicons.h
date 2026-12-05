// Copyright (c) 2026 janglijoshi
// Part of DemoTools2, released under the MIT License - see LICENSE.
#pragma once

// The HUD's weapon list (the icons on the right) shows a changed knife with its own icon, not the demo's default
// knife. Found at run time in client.dll; if not found, the log says so and nothing is changed.
namespace HudIcons {
void Init();      // start-up: redirects the calls of the weapon list's add function
void OnFrame();   // game thread: entries made for the knife before it was changed are made again
}
