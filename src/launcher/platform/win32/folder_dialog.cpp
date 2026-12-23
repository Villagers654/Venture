// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/folder_dialog.h"
#include "common/paths.h"

#include <windows.h>
#include <shobjidl.h>
#include <memory>

namespace venture::launcher {
namespace {
struct Release {
  void operator()(IUnknown* item) const { item->Release(); }
};

HRESULT browse(HWND owner, const char* initial, std::string& result) {
  IFileOpenDialog* raw = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&raw));
  if (FAILED(hr)) return hr;
  std::unique_ptr<IFileOpenDialog, Release> dialog(raw);
  FILEOPENDIALOGOPTIONS flags{};
  if (FAILED(hr = dialog->GetOptions(&flags))) return hr;
  flags |= FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
  if (FAILED(hr = dialog->SetOptions(flags))) return hr;
  if (initial && *initial) {
    IShellItem* folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(paths::from_utf8(initial).c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
      dialog->SetFolder(folder);
      folder->Release();
    }
  }
  if (FAILED(hr = dialog->Show(owner))) return hr;
  IShellItem* selected = nullptr;
  if (FAILED(hr = dialog->GetResult(&selected))) return hr;
  std::unique_ptr<IShellItem, Release> item(selected);
  PWSTR path = nullptr;
  if (FAILED(hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return hr;
  std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> buffer(path, CoTaskMemFree);
  result = paths::utf8(path);
  return S_OK;
}
}  // namespace

void show_folder_dialog(SDL_DialogFileCallback done, void* data, SDL_Window* window, const char* initial) {
  const auto owner = static_cast<HWND>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  std::string path;
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (SUCCEEDED(hr)) {
    hr = browse(owner, initial, path);
    CoUninitialize();
  }
  if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
    SDL_ShowOpenFolderDialog(done, data, window, initial, false);
    return;
  }
  const char* files[] = {path.empty() ? nullptr : path.c_str(), nullptr};
  done(data, files, -1);
}
}  // namespace venture::launcher
