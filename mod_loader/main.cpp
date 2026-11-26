#include <windows.h>
#include <iostream>
#include <string>
#include <cstdio>
#include <stdexcept>
#include <vector>

#include <filesystem>

#include "include/path.hpp"
#include "include/run.hpp"

using std::vector;
using std::cout;
using std::cerr;
using std::runtime_error;

namespace fs = std::filesystem;

// Command-line arguments as wide strings (UTF-8 paths are handled by Windows).
vector<std::wstring> get_args() {
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    vector<std::wstring> args(wargv, wargv + argc);
    LocalFree(wargv);
    return args;
}

void print_usage(std::ostream& os) {
    os  << "============================================================\n"
        << " vxamod run <Game.exe> [options]\n"
        << "   --console          attach a console and mirror logs there\n"
        << "   --mods <dir>       use this Mods folder (default: <game dir>\\Mods)\n"
        << "   --dll <path>       use this ModPayload.dll (default: next to vxamod,\n"
        << "                      then the game folder, then PATH)\n"
        << "============================================================\n";
}

int main() {
    // Cyrillic support in the launcher's own output.
    SetConsoleOutputCP(CP_UTF8);

    auto args = get_args();
    if (args.size() < 2 || args[1] == L"--help" || args[1] == L"-h") {
        print_usage(cout);
        return 0;
    }

    if (args[1] == L"run") {
        return cmd_run(args);
    }

    cerr << "[Error] Unknown subcommand.\n";
    print_usage(cerr);
    return 1;
}