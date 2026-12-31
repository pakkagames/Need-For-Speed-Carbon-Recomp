// NFSC Launcher: the one file a player double-clicks.
//
// Put it next to your own Need for Speed Carbon disc image (.iso) in an empty folder. Each start it asks
// GitHub which version of the project is the tested one (the "release" branch). The first time, and when
// there's a newer version (after asking), it downloads that project source and runs its setup, which builds
// the game on this PC from the player's own disc image (fetching the build tools into this folder). Then it
// starts the game. Without internet it just starts the game. This program is our own code only; nothing of
// the game comes with it or is downloaded.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <winhttp.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    const wchar_t* kTitle = L"Need for Speed Carbon";
    const wchar_t* kRepo = L"pakkagames/Need-For-Speed-Carbon-Recomp";
    const wchar_t* kBranch = L"release";
    int runAndWait(std::wstring command, const fs::path& dir);

    // dev\logs\launcher.log: what the launcher did (set in wWinMain).
    fs::path gLogPath;
    void logLine(const std::string& text)
    {
        if (gLogPath.empty()) return;
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[32];
        std::snprintf(stamp, sizeof stamp, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
        std::ofstream(gLogPath, std::ios::app) << stamp << text << "\n";
    }
    std::string narrow(const std::wstring& w)
    {
        std::string out;
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
        out.resize(size_t(n));
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), out.data(), n, nullptr, nullptr);
        return out;
    }
    // NFSC_SETUP_AUTO=1 (tests): no message boxes; the answer to a question is "yes".
    bool autoMode()
    {
        wchar_t v[8] = {};
        return GetEnvironmentVariableW(L"NFSC_SETUP_AUTO", v, 8) && v[0] == L'1';
    }

    // GET https://host/path; returns the body, or empty on any failure (no internet, timeouts after 8 s).
    std::string httpGet(const wchar_t* host, const std::wstring& path, const wchar_t* headers)
    {
        std::string body;
        HINTERNET s = WinHttpOpen(L"NFSC-Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s) return body;
        WinHttpSetTimeouts(s, 8000, 8000, 8000, 8000);
        HINTERNET c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        DWORD status = 0, size = sizeof status;
        if (r && WinHttpSendRequest(r, headers, DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr) &&
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) &&
            status == 200)
        {
            DWORD n = 0;
            while (WinHttpQueryDataAvailable(r, &n) && n)
            {
                std::string chunk(n, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(r, chunk.data(), n, &got) || !got) break;
                body.append(chunk.data(), got);
                if (body.size() > 4096) break;  // a version id is 40 characters
            }
        }
        if (body.empty())
            logLine("https://" + narrow(host) + narrow(path) + ": HTTP status " + std::to_string(status) + ", error " + std::to_string(GetLastError()));
        if (r) WinHttpCloseHandle(r);
        if (c) WinHttpCloseHandle(c);
        WinHttpCloseHandle(s);
        return body;
    }

    // The newest tested version: the release branch's commit id, or empty when GitHub can't be reached.
    std::string latestVersion()
    {
        std::string sha = httpGet(L"api.github.com", std::wstring(L"/repos/") + kRepo + L"/commits/" + kBranch,
                                  L"Accept: application/vnd.github.sha\r\n");
        while (!sha.empty() && (sha.back() == '\n' || sha.back() == '\r' || sha.back() == ' ')) sha.pop_back();
        if (sha.size() != 40 || sha.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
        return sha;
    }

    std::string base64(const std::string& in)
    {
        static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        for (size_t i = 0; i < in.size(); i += 3)
        {
            uint32_t v = uint8_t(in[i]) << 16 | (i + 1 < in.size() ? uint8_t(in[i + 1]) << 8 : 0) | (i + 2 < in.size() ? uint8_t(in[i + 2]) : 0);
            out += t[v >> 18 & 63];
            out += t[v >> 12 & 63];
            out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
            out += i + 2 < in.size() ? t[v & 63] : '=';
        }
        return out;
    }

    // A PowerShell script, run in its own window (passed encoded, so no quoting trouble with paths).
    int runPowerShell(const std::wstring& script, const fs::path& dir)
    {
        std::string utf16le;
        for (wchar_t ch : script) { utf16le += char(ch & 0xFF); utf16le += char(ch >> 8); }
        std::wstring b64;
        for (char ch : base64(utf16le)) b64 += wchar_t(ch);
        return runAndWait(L"powershell.exe -NoProfile -ExecutionPolicy Bypass -EncodedCommand " + b64, dir);
    }

    // Puts single quotes around a path for PowerShell.
    std::wstring psQuote(const fs::path& p)
    {
        std::wstring out = L"'";
        for (wchar_t ch : p.wstring()) { out += ch; if (ch == L'\'') out += L'\''; }
        return out + L"'";
    }

    fs::path exeDir()
    {
        wchar_t buf[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
        return fs::path(std::wstring(buf, n)).parent_path();
    }

    void message(const std::wstring& text, UINT icon = MB_ICONERROR)
    {
        logLine("message: " + narrow(text));
        if (!autoMode()) MessageBoxW(nullptr, text.c_str(), kTitle, MB_OK | icon);
    }

    // Runs a command in its own console window and waits; returns its exit code (or -1).
    int runAndWait(std::wstring command, const fs::path& dir)
    {
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
                            dir.c_str(), &si, &pi))
        {
            logLine("couldn't start " + narrow(command.substr(0, 60)) + "... (error " + std::to_string(GetLastError()) + ")");
            return -1;
        }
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
    const fs::path versionFile = root / "nfsc-data" / "version.txt";
    std::error_code ec;
    fs::create_directories(root / "dev" / "logs", ec);
    gLogPath = root / "dev" / "logs" / "launcher.log";
    logLine("launcher started in " + narrow(root.wstring()));
    fs::remove(root / "NFSC Launcher.old.exe", ec);

    // Is there a newer tested version? (Skipped without internet.)
    const bool built = fs::exists(game, ec);
    std::string installed;
    {
        std::ifstream in(versionFile);
        std::getline(in, installed);
    }
    std::string latest = latestVersion();
    logLine("built: " + std::string(built ? "yes" : "no") + ", installed version: " + (installed.empty() ? "(none)" : installed) +
            ", newest tested version: " + (latest.empty() ? "(GitHub not reached)" : latest));
    bool install = !built;
    if (built && !latest.empty() && latest != installed)
    {
        std::wstring q = L"An update for Need for Speed Carbon is ready. Install it now?\n\nIt rebuilds the game on this PC, which takes a few "
                         L"minutes. Choose No to play this version.";
        install = autoMode() || MessageBoxW(nullptr, q.c_str(), kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES;
        logLine(install ? "update: yes" : "update: not now");
    }
    if (install)
    {
        if (latest.empty())
        {
            message(L"The first setup needs the internet: it downloads the project and the build tools into this folder. Connect and try again.");
            return 1;
        }
        // Download that version of the project and run its setup (in a window that shows the progress).
        std::wstring wsha(latest.begin(), latest.end());
        std::wstring script =
            L"$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'\n"
            L"$Host.UI.RawUI.WindowTitle = 'Need for Speed Carbon - setup'\n"
            L"try {\n"
            L"  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12\n"
            L"  $root = " + psQuote(root) + L"\n"
            L"  $tools = Join-Path $root 'tools'; New-Item -ItemType Directory -Force $tools | Out-Null\n"
            L"  $zip = Join-Path $tools 'nfsc-update.zip'; $tmp = Join-Path $tools 'nfsc-update'\n"
            L"  Write-Host 'Downloading the project (version " + wsha.substr(0, 7) + L")...' -ForegroundColor Cyan\n"
            L"  Invoke-WebRequest 'https://codeload.github.com/" + std::wstring(kRepo) + L"/zip/" + wsha + L"' -OutFile $zip -UseBasicParsing\n"
            L"  if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }\n"
            L"  Expand-Archive $zip $tmp -Force\n"
            L"  $top = (Get-ChildItem $tmp -Directory | Select-Object -First 1).FullName\n"
            L"  & (Join-Path $top 'scripts\\friend-setup.ps1') -FromLauncher -Rebuild -RootDir $root -SourceZip $zip\n"
            L"  $code = $LASTEXITCODE\n"
            L"  Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item $zip -Force -ErrorAction SilentlyContinue\n"
            L"  exit $code\n"
            L"} catch { Write-Host \"Setup stopped: $($_.Exception.Message)\" -ForegroundColor Red; Read-Host 'Press Enter to close'; exit 1 }\n";
        int code = runPowerShell(script, root);
        logLine("setup finished with exit code " + std::to_string(code) + (fs::exists(game, ec) ? ", game built" : ", no game built"));
        if (code != 0 || !fs::exists(game, ec))
        {
            if (built && fs::exists(game, ec)) message(L"The update didn't finish; starting the version you had.", MB_ICONWARNING);
            else return 1;  // the setup window said what went wrong
        }
        else
        {
            fs::create_directories(versionFile.parent_path(), ec);
            std::ofstream(versionFile) << latest << "\n";
            // A newer launcher came with the build: swap it in (a running exe can be renamed, not replaced).
            fs::path self = root / "NFSC Launcher.exe", fresh = root / "dev" / "NFSC Launcher.exe";
            wchar_t me[MAX_PATH * 4];
            DWORD n = GetModuleFileNameW(nullptr, me, DWORD(std::size(me)));
            self = fs::path(std::wstring(me, n));
            if (fs::exists(fresh, ec) && fs::file_size(fresh, ec) != fs::file_size(self, ec))
            {
                fs::path old = self.parent_path() / "NFSC Launcher.old.exe";
                if (MoveFileExW(self.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) CopyFileW(fresh.c_str(), self.c_str(), FALSE);
            }
        }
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
    logLine("starting the game");
    // No console window: the game's messages go to the log.
    if (!CreateProcessW(game.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, root.c_str(), &si, &pi))
    {
        message(L"The game didn't start (" + std::to_wstring(GetLastError()) + L").");
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    return 0;
}
