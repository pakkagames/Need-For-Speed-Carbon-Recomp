// NFSC Launcher: the one file a player double-clicks.
//
// It sits in the game's folder next to friend-setup.ps1 (and nfsc-src.zip, the project source). The first
// time, or when a newer nfsc-src.zip is put next to it (an update), it runs the setup, which builds the game
// on this PC from the player's own disc image. Then, and every time after, it starts the game with the same
// settings as "Play Need for Speed Carbon.bat". This program is our own code only; nothing of the game.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
    const wchar_t* kTitle = L"Need for Speed Carbon";

    fs::path exeDir()
    {
        wchar_t buf[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
        return fs::path(std::wstring(buf, n)).parent_path();
    }

    void message(const std::wstring& text, UINT icon = MB_ICONERROR)
    {
        MessageBoxW(nullptr, text.c_str(), kTitle, MB_OK | icon);
    }

    // Runs a command in its own console window and waits; returns its exit code (or -1).
    int runAndWait(std::wstring command, const fs::path& dir)
    {
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
                            dir.c_str(), &si, &pi))
            return -1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return int(code);
    }

    std::wstring readLine(const fs::path& file)
    {
        std::wifstream in(file);
        std::wstring line;
        std::getline(in, line);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        return line;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    const fs::path root = exeDir();
    const fs::path game = root / "nfsc-src" / "build" / "nfsc.exe";
    const fs::path setup = root / "friend-setup.ps1";
    const fs::path givenSource = root / "nfsc-src.zip", builtSource = root / "dev" / "nfsc-src.zip";
    std::error_code ec;

    // Built yet? An update is a newer nfsc-src.zip next to the launcher than the one last built.
    bool update = fs::exists(givenSource, ec) && fs::exists(builtSource, ec) &&
                  fs::last_write_time(givenSource, ec) > fs::last_write_time(builtSource, ec);
    if (!fs::exists(game, ec) || update)
    {
        if (!fs::exists(setup, ec))
        {
            message(L"friend-setup.ps1 isn't next to the launcher. Unzip the whole kit into this folder and try again.");
            return 1;
        }
        std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + setup.wstring() + L"\" -FromLauncher";
        if (update) cmd += L" -Rebuild";
        runAndWait(cmd, root);
        if (!fs::exists(game, ec)) return 1;  // the setup window said what went wrong
    }

    // The same settings as "Play Need for Speed Carbon.bat".
    const fs::path gameDir = root / "nfsc-recomp" / "Need for Speed - Carbon (USA) (En,Es)";
    const fs::path dataDir = root / "nfsc-data";
    SetEnvironmentVariableW(L"NFSC_GAME_DIR", gameDir.c_str());
    SetEnvironmentVariableW(L"NFSC_DATA_DIR", dataDir.c_str());
    SetEnvironmentVariableW(L"NFSC_PHOTO_DIR", (root / "Photos").c_str());
    // The disc image: the one the setup recorded, or any .iso in this folder.
    fs::path iso = readLine(dataDir / "iso-path.txt");
    if (iso.empty() || !fs::exists(iso, ec))
    {
        iso.clear();
        for (auto& e : fs::directory_iterator(root, ec))
            if (e.is_regular_file(ec) && _wcsicmp(e.path().extension().c_str(), L".iso") == 0) { iso = e.path(); break; }
    }
    if (!iso.empty()) SetEnvironmentVariableW(L"NFSC_ISO", iso.c_str());

    fs::create_directories(root / "dev" / "logs", ec);
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE log = CreateFileW((root / "dev" / "logs" / "nfsc-play.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    if (log != INVALID_HANDLE_VALUE)
    {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdError = log;
        si.hStdOutput = log;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    }
    std::wstring cmd = L"\"" + game.wstring() + L"\" \"" + (gameDir / "default.xex").wstring() + L"\"";
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.c_str(), cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, root.c_str(), &si, &pi))
    {
        message(L"The game didn't start (" + std::to_wstring(GetLastError()) + L").");
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    return 0;
}
