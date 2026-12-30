// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: in-game settings menu (Dear ImGui), drawn by the presenter into the swapchain image
// after the game frame, at display resolution. Insert (keyboard) or L3+R3 (gamepad) opens it;
// while it is open the game gets no pad/keyboard input. Settings live in bbport_settings.h.

#pragma once

#include <string>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

union SDL_Event;
struct SDL_Window;

namespace Vulkan {
class Instance;
}

namespace BbOverlay {

/// Present thread, once: the ImGui context and its Vulkan backend.
void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count);

/// sotc: the swapchain was made again in `format` (the game's HDR on or off), with the device idle:
/// the backend's pipeline is built for one format.
void OnSurfaceFormatChange(vk::Format format);

/// Window thread, for every SDL event: true when the menu consumed it.
bool HandleEvent(const SDL_Event& event);
/// Turns SDL text input on while the menu edits a value (window thread, once per poll).
void UpdateTextInput(SDL_Window* window);

/// Whether anything is drawn this frame (menu open or FPS counter on).
bool Visible();

/// Present thread: draws into `view` (layout ColorAttachmentOptimal). `game_frame` false: a
/// generated frame (FSR 3), not counted by the FPS readout.
void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent,
            bool game_frame = true);

/// sotc: any thread, every frame: the upscaler label in the top right corner (a static string;
/// nullptr: none).
void SetUpscalerLabel(const char* label);

/// sotc: a newly unlocked trophy, for the card at the top right.
struct TrophyToastInfo {
    int id = 0;
    char grade = 0;          // 'P', 'G', 'S', 'B', 0: unknown
    std::string name, detail, icon; // empty: unknown / none
    int unlocked = 0, total = 0;    // total 0: unknown
};
/// sotc: shows the trophy card for `duration_ms` with the trophy sound. Any thread; cards wait
/// for the one on screen.
void ShowTrophy(const TrophyToastInfo& info, int duration_ms);

/// sotc: one trophy for the menu's Trophies tab.
struct TrophyInfo {
    int id = 0;
    char grade = 0;       // 'P', 'G', 'S', 'B', 0: unknown (no trophy key)
    bool hidden = false;  // its name stays hidden until it is unlocked
    long long time = 0;   // unlock time as local wall-clock seconds (UTC fields = local), 0: locked
    std::string name, detail;
    std::string icon;     // PNG path, empty: none
};
/// sotc: the game's trophy list (all of them, or only the unlocked ones without names). Any thread.
void SetTrophies(std::vector<TrophyInfo> rows, const std::string& title);

/// The menu is open or a text entry is shown: the game's input is held neutral.
bool CapturesInput();

/// Window thread: the game's text dialog (sceImeDialog). Shown as a box on screen until
/// `active` is false; typing goes to the window (sdl_window), the box only displays it.
void SetTextEntry(bool active, const std::string& prompt, const std::string& text);

/// The game's save/load slot list (sceSaveDataDialog LIST): shown until chosen or cancelled.
/// Any thread. `focus` is the item selected first; items from `first_deletable` on can be
/// deleted (Del / Triangle, after a confirmation; -1: none). False when the overlay is not running.
bool OpenSaveList(const std::string& title, const std::vector<std::string>& items, int focus,
                  int first_deletable = -1);
/// -1 while the list is open (or none), -2 cancelled, -100 - i: delete item i, else the chosen
/// item. Closes the list when it returns anything but -1.
int PollSaveList();
void CloseSaveList();
/// sotc: pictures (PNG paths, empty: none) for the next OpenSaveList, item by item.
void SetSaveListIcons(std::vector<std::string> paths);
/// sotc: true while the game has not shown a frame for a second (boot, long loads): the overlay
/// draws a loading screen and the video out thread keeps presenting. Any thread.
bool LoadingShown();

} // namespace BbOverlay
