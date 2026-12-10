#include <algorithm>

#include "SDL.h"
#include "ultramodern/config.hpp"
#include "recompui/recompui.h"

namespace recompui {
    // The size a game's window opens at when nothing (a --window) gave one, for its create_window to pass to
    // SDL_CreateWindow. Aspect Ratio Expand widens the picture to the window, so a 4:3 window shows a 4:3 picture with
    // Expand on: under Expand the window opens at the desktop's shape (16:9 on a 16:9 screen, 4:3 at least), under
    // Original at 4:3, as tall as 1200 at most and inside the display's usable area either way, with room for the
    // title bar and the frame (1600x1200 runs past a 1080p screen's bottom). The graphics config is the one the
    // frontend's config loading set, which the runtime has done before it calls create_window. Leaves width and
    // height as they are where SDL can't say what the display is, and on the web, where the page sizes the canvas.
    void opening_window_size(int& width, int& height) {
    #ifndef __EMSCRIPTEN__
        SDL_Rect usable;
        SDL_DisplayMode desktop;
        if (SDL_GetDisplayUsableBounds(0, &usable) != 0 || SDL_GetDesktopDisplayMode(0, &desktop) != 0 ||
            usable.w <= 0 || usable.h <= 0 || desktop.w <= 0 || desktop.h <= 0) {
            return;
        }
        const float original = 4.0f / 3.0f;
        const bool expand =
            ultramodern::renderer::get_graphics_config().ar_option != ultramodern::renderer::AspectRatio::Original;
        const float aspect = expand ? std::max(static_cast<float>(desktop.w) / desktop.h, original) : original;
        float h = std::min(1200.0f, usable.h * 0.85f);
        float w = h * aspect;
        if (w > usable.w * 0.95f) {
            w = usable.w * 0.95f;
            h = w / aspect;
        }
        width = static_cast<int>(w + 0.5f);
        height = static_cast<int>(h + 0.5f);
    #else
        (void)width;
        (void)height;
    #endif
    }
}
