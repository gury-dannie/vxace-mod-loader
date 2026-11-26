#pragma once

// Launches the game suspended, injects ModPayload.dll, waits until the payload
// has patched Game.exe, then resumes the game. Mods themselves are loaded by
// the payload later, from inside the Ruby runtime.
//
// vxamod.exe may live in PATH. Mods are resolved relative to the game exe
// (<game dir>/Mods by default), while ModPayload.dll is looked up next to
// vxamod.exe first, then in the game folder.

#include <windows.h>
#include <iostream>
#include <string>
#include <vector>

#include <filesystem>
#include "path.hpp"

using std::vector;
using std::wstring;
using std::string;
using std::cout;
using std::cerr;

namespace fs = std::filesystem;

static void print_win_error(const char* what) {
    cerr << "[Error] " << what << " (Win32 code: " << GetLastError() << ")\n";
}

static string utf8_from_wide(const wstring& wide) {
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    string out(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

// Finds the payload without depending on the current directory. An explicit
// --dll wins; otherwise prefer the copy installed next to vxamod.exe (PATH),
// then a per-game copy, then a plain PATH lookup.
static fs::path find_payload(const fs::path& exe_dir, const fs::path& game_dir,
                             const fs::path& requested) {
    std::error_code ec;
    if (!requested.empty()) {
        return fs::exists(requested, ec) ? fs::absolute(requested, ec) : requested;
    }
    for (const fs::path& dir : { exe_dir, game_dir }) {
        fs::path candidate = dir / L"ModPayload.dll";
        if (fs::exists(candidate, ec)) return fs::absolute(candidate, ec);
    }
    wchar_t found[MAX_PATH] = {};
    if (SearchPathW(nullptr, L"ModPayload.dll", nullptr, MAX_PATH, found, nullptr)) {
        return fs::path(found);
    }
    return exe_dir / L"ModPayload.dll";  // missing; caller reports the error
}

int cmd_run(const vector<wstring>& args) {
    fs::path exe_dir = get_self_dir();
    fs::path game_exe = L"Game.exe";
    fs::path dll_override;
    fs::path mods_override;
    bool show_console = false;

    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == L"--dll" && i + 1 < args.size()) {
            dll_override = args[++i];
        } else if (args[i] == L"--mods" && i + 1 < args.size()) {
            mods_override = args[++i];
        } else if (args[i] == L"--console") {
            show_console = true;
        } else if (!args[i].empty() && args[i][0] != L'-') {
            game_exe = args[i];
        }
    }

    std::error_code ec;
    if (!fs::exists(game_exe, ec)) {
        cerr << "[Error] Game executable not found: " << game_exe.string() << "\n";
        return 1;
    }

    fs::path abs_game = fs::canonical(game_exe, ec);
    if (ec) {
        print_win_error("could not resolve the game path");
        return 1;
    }
    fs::path game_dir = abs_game.parent_path();

    fs::path dll_path = find_payload(exe_dir, game_dir, dll_override);
    if (!fs::exists(dll_path, ec)) {
        cerr << "[Error] ModPayload.dll not found: " << dll_path.string() << "\n";
        return 1;
    }

    // Each game keeps its own mods; --mods overrides that default.
    fs::path mods_dir = mods_override.empty() ? (game_dir / L"Mods") : mods_override;
    wstring full_dll = fs::canonical(dll_path, ec).wstring();
    wstring mods_dir_abs = fs::weakly_canonical(mods_dir, ec).wstring();

    // Named event used to know when the payload has patched Game.exe.
    // The name is passed to the DLL through the environment.
    const wstring event_name = L"vxamod_hook_ready_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64());
    HANDLE ready_event = CreateEventW(nullptr, FALSE, FALSE, event_name.c_str());
    if (!ready_event) {
        print_win_error("could not create the hook-ready event");
        return 1;
    }

    SetEnvironmentVariableW(L"MODLOADER_DIR", mods_dir_abs.c_str());
    SetEnvironmentVariableW(L"MODLOADER_EVENT", event_name.c_str());
    if (show_console) {
        SetEnvironmentVariableW(L"MODLOADER_CONSOLE", L"1");
    } else {
        SetEnvironmentVariableW(L"MODLOADER_CONSOLE", nullptr);
    }

    cout << "[vxamod] Using mods from: " << utf8_from_wide(mods_dir_abs) << "\n";

    wstring cmd_line = abs_game.wstring();
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(abs_game.wstring().c_str(), cmd_line.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, game_dir.c_str(), &si, &pi)) {
        print_win_error("failed to launch the game");
        CloseHandle(ready_event);
        return 1;
    }

    // Write the DLL path into the suspended process and call LoadLibraryW
    // there via a remote thread.
    const size_t bytes = (full_dll.size() + 1) * sizeof(wchar_t);
    void* remote_mem = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_mem || !WriteProcessMemory(pi.hProcess, remote_mem, full_dll.c_str(), bytes, nullptr)) {
        print_win_error("could not write the DLL path into the game process");
        TerminateProcess(pi.hProcess, 1);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(ready_event);
        return 1;
    }

    auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")
    );
    HANDLE inject_thread = CreateRemoteThread(pi.hProcess, nullptr, 0, load_library,
                                              remote_mem, 0, nullptr);
    if (!inject_thread) {
        print_win_error("could not create the injection thread");
        TerminateProcess(pi.hProcess, 1);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(ready_event);
        return 1;
    }

    WaitForSingleObject(inject_thread, INFINITE);
    DWORD load_result = 0;
    GetExitCodeThread(inject_thread, &load_result);
    CloseHandle(inject_thread);
    VirtualFreeEx(pi.hProcess, remote_mem, 0, MEM_RELEASE);

    if (load_result == 0) {
        cerr << "[Error] ModPayload.dll failed to load inside the game process.\n";
        TerminateProcess(pi.hProcess, 1);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(ready_event);
        return 1;
    }

    // RGSS loads only after the main thread runs, so resume it before waiting.
    ResumeThread(pi.hThread);

    DWORD wait_result = WaitForSingleObject(ready_event, 10000);
    if (wait_result == WAIT_OBJECT_0) {
        cout << "[vxamod] Hook installed, mods will load once the RGSS runtime is ready.\n";
    } else {
        cerr << "[Warning] Hook-ready signal was not received; mods may not load.\n";
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(ready_event);
    return 0;
}
