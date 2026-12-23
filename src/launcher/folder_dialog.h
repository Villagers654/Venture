// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <SDL3/SDL.h>

namespace venture::launcher {
#ifdef _WIN32
void show_folder_dialog(SDL_DialogFileCallback done, void* data, SDL_Window* window, const char* initial);
#else
inline void show_folder_dialog(SDL_DialogFileCallback done, void* data, SDL_Window* window, const char* initial) {
  SDL_ShowOpenFolderDialog(done, data, window, initial, false);
}
#endif
}  // namespace venture::launcher
