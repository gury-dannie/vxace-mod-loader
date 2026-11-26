#pragma once

#include <windows.h>
#include <filesystem>

namespace fs = std::filesystem;

// Directory of vxamod.exe 
// ModPayload.dll and Mods/ are resolved from here.
fs::path get_self_dir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}