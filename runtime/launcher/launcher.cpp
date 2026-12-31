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
#include <commctrl.h>
#include <shellapi.h>

// Windows' modern look for the buttons and the progress bar.
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#include <algorithm>
#include <cstdio>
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


namespace
{
    // ---------------------------------------------------------------------------------------------------
    // The launcher's own window: the first-setup questions, then a progress bar while the setup runs
    // hidden (instead of a PowerShell window).
    // ---------------------------------------------------------------------------------------------------
    HFONT gFont = nullptr, gBigFont = nullptr;
    void makeFonts()
    {
        if (gFont) return;
        NONCLIENTMETRICSW m{};
        m.cbSize = sizeof m;
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0);
        gFont = CreateFontIndirectW(&m.lfMessageFont);
        LOGFONTW big = m.lfMessageFont;
        big.lfHeight = big.lfHeight * 3 / 2;
        big.lfWeight = FW_SEMIBOLD;
        gBigFont = CreateFontIndirectW(&big);
    }

    HWND control(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, HFONT font = nullptr)
    {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, WPARAM(font ? font : gFont), TRUE);
        return c;
    }

    // Runs a command and returns what it printed (for vswhere).
    std::string runCapture(std::wstring command)
    {
        SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return {};
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = wr;
        si.hStdError = wr;
        PROCESS_INFORMATION pi{};
        std::string out;
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        {
            CloseHandle(wr);
            wr = nullptr;
            char buf[512];
            DWORD n = 0;
            while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) out.append(buf, n);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (wr) CloseHandle(wr);
        CloseHandle(rd);
        return out;
    }

    // Visual Studio's C++ tools on this PC? Then the build uses them and Microsoft's files aren't downloaded.
    bool haveVsTools(const fs::path& root)
    {
        std::error_code ec;
        if (fs::exists(root / "tools" / "msvc-sdk" / "crt" / "include", ec)) return true;  // already downloaded
        wchar_t pf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"ProgramFiles(x86)", pf, MAX_PATH);
        fs::path vswhere = fs::path(pf) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        if (!fs::exists(vswhere, ec)) return false;
        std::string out = runCapture(L"\"" + vswhere.wstring() +
            L"\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath");
        return out.find(':') != std::string::npos;
    }

    struct Answers
    {
        std::wstring name, code;
        bool host = false;
        bool needLicence = false, licence = false;
        bool ok = false;
    };

    enum { kName = 101, kHost, kJoin, kCode, kLicence, kViewLicence, kStart, kCancel, kStatus, kBar, kDetail, kOpenLog, kClose };

    LRESULT CALLBACK formProc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto* a = reinterpret_cast<Answers*>(GetWindowLongPtrW(w, GWLP_USERDATA));
        auto refresh = [&] {
            bool join = SendDlgItemMessageW(w, kJoin, BM_GETCHECK, 0, 0) == BST_CHECKED;
            EnableWindow(GetDlgItem(w, kCode), join);
            bool lic = !a->needLicence || SendDlgItemMessageW(w, kLicence, BM_GETCHECK, 0, 0) == BST_CHECKED;
            EnableWindow(GetDlgItem(w, kStart), lic && GetWindowTextLengthW(GetDlgItem(w, kName)) > 0);
        };
        switch (msg)
        {
        case WM_COMMAND:
            if (!a) break;
            switch (LOWORD(wp))
            {
            case kHost: case kJoin: case kLicence: refresh(); return 0;
            case kName: if (HIWORD(wp) == EN_CHANGE) refresh(); return 0;
            case kViewLicence: ShellExecuteW(w, L"open", L"https://go.microsoft.com/fwlink/?LinkId=2086102", nullptr, nullptr, SW_SHOWNORMAL); return 0;
            case kStart:
            {
                wchar_t buf[256];
                GetDlgItemTextW(w, kName, buf, 256);
                a->name = buf;
                GetDlgItemTextW(w, kCode, buf, 256);
                a->code = buf;
                a->host = SendDlgItemMessageW(w, kHost, BM_GETCHECK, 0, 0) == BST_CHECKED;
                a->licence = SendDlgItemMessageW(w, kLicence, BM_GETCHECK, 0, 0) == BST_CHECKED;
                a->ok = true;
                DestroyWindow(w);
                return 0;
            }
            case kCancel: DestroyWindow(w); return 0;
            }
            break;
        case WM_CLOSE: DestroyWindow(w); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        case WM_CTLCOLORSTATIC: SetBkMode(HDC(wp), TRANSPARENT); return LRESULT(GetSysColorBrush(COLOR_WINDOW));
        }
        return DefWindowProcW(w, msg, wp, lp);
    }

    void registerClass(const wchar_t* name, WNDPROC proc)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wc.lpszClassName = name;
        RegisterClassW(&wc);
    }

    HWND centeredWindow(const wchar_t* cls, int cw, int ch)
    {
        RECT r{ 0, 0, cw, ch };
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        AdjustWindowRect(&r, style, FALSE);
        int w = r.right - r.left, h = r.bottom - r.top;
        return CreateWindowExW(0, cls, kTitle, style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }

    // The first-setup questions. Returns false if the player closed the window.
    bool askFirstSetup(Answers& a)
    {
        makeFonts();
        registerClass(L"NFSCLauncherForm", formProc);
        const int W = 480, H = a.needLicence ? 360 : 290;
        HWND w = centeredWindow(L"NFSCLauncherForm", W, H);
        SetWindowLongPtrW(w, GWLP_USERDATA, LONG_PTR(&a));
        int y = 16;
        control(w, L"STATIC", L"Need for Speed Carbon - first setup", 0, 20, y, W - 40, 30, 0, gBigFont); y += 36;
        control(w, L"STATIC", L"This builds the game on this PC from your own disc image. It takes 5-15 minutes the first time.", 0, 20, y, W - 40, 36, 0); y += 42;
        control(w, L"STATIC", L"Your name (shown over your car):", 0, 20, y + 3, 200, 20, 0);
        HWND name = control(w, L"EDIT", a.name.c_str(), WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 230, y, W - 250, 24, kName); y += 36;
        SendMessageW(name, EM_SETLIMITTEXT, 30, 0);
        control(w, L"BUTTON", L"Host a game", WS_TABSTOP | BS_AUTORADIOBUTTON | WS_GROUP, 20, y, 140, 22, kHost);
        control(w, L"BUTTON", L"Join a friend", BS_AUTORADIOBUTTON, 170, y, 160, 22, kJoin); y += 32;
        SendDlgItemMessageW(w, a.host ? kHost : kJoin, BM_SETCHECK, BST_CHECKED, 0);
        control(w, L"STATIC", L"Join code (or leave empty and add it later):", 0, 20, y + 3, 260, 20, 0);
        control(w, L"EDIT", a.code.c_str(), WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | ES_UPPERCASE, 290, y, W - 310, 24, kCode); y += 40;
        if (a.needLicence)
        {
            control(w, L"BUTTON", L"I accept Microsoft's licence for the C++ library and Windows SDK files that the build downloads "
                                  L"(about 1 GB, into this folder only).", WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE, 20, y, W - 40, 40, kLicence);
            y += 44;
            control(w, L"BUTTON", L"View the licence", WS_TABSTOP, 20, y, 140, 26, kViewLicence);
            y += 34;
        }
        control(w, L"BUTTON", L"Start", WS_TABSTOP | BS_DEFPUSHBUTTON, W - 220, H - 44, 96, 28, kStart);
        control(w, L"BUTTON", L"Cancel", WS_TABSTOP, W - 116, H - 44, 96, 28, kCancel);
        SendMessageW(w, WM_COMMAND, kHost, 0);  // enable/disable to match
        ShowWindow(w, SW_SHOW);
        SetForegroundWindow(w);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
            if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
        return a.ok;
    }

    // The progress window.
    struct Progress
    {
        HWND wnd = nullptr, status = nullptr, bar = nullptr, detail = nullptr, openLog = nullptr, close = nullptr;
        bool closed = false, done = false;
        fs::path log;
    };
    Progress* gProgress = nullptr;

    LRESULT CALLBACK progressProc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            if (LOWORD(wp) == kOpenLog && gProgress) ShellExecuteW(w, L"open", gProgress->log.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (LOWORD(wp) == kClose) DestroyWindow(w);
            return 0;
        case WM_CLOSE:
            if (gProgress && !gProgress->done &&
                MessageBoxW(w, L"Stop the setup? You can start it again later.", kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            if (gProgress) gProgress->closed = true;
            return 0;
        case WM_CTLCOLORSTATIC: SetBkMode(HDC(wp), TRANSPARENT); return LRESULT(GetSysColorBrush(COLOR_WINDOW));
        }
        return DefWindowProcW(w, msg, wp, lp);
    }

    void openProgress(Progress& p, const std::wstring& heading)
    {
        makeFonts();
        INITCOMMONCONTROLSEX icc{ sizeof icc, ICC_PROGRESS_CLASS };
        InitCommonControlsEx(&icc);
        registerClass(L"NFSCLauncherProgress", progressProc);
        const int W = 480, H = 180;
        p.wnd = centeredWindow(L"NFSCLauncherProgress", W, H);
        control(p.wnd, L"STATIC", heading.c_str(), 0, 20, 16, W - 40, 30, 0, gBigFont);
        p.status = control(p.wnd, L"STATIC", L"Starting...", SS_ENDELLIPSIS, 20, 56, W - 40, 20, kStatus);
        p.bar = control(p.wnd, PROGRESS_CLASSW, L"", 0, 20, 82, W - 40, 20, kBar);
        SendMessageW(p.bar, PBM_SETRANGE32, 0, 1000);
        p.detail = control(p.wnd, L"STATIC", L"", SS_ENDELLIPSIS, 20, 108, W - 40, 20, kDetail);
        p.openLog = control(p.wnd, L"BUTTON", L"Open the log", WS_TABSTOP, W - 236, H - 42, 110, 28, kOpenLog);
        p.close = control(p.wnd, L"BUTTON", L"Close", WS_TABSTOP, W - 116, H - 42, 96, 28, kClose);
        ShowWindow(p.openLog, SW_HIDE);
        ShowWindow(p.close, SW_HIDE);
        gProgress = &p;
        ShowWindow(p.wnd, SW_SHOW);
        SetForegroundWindow(p.wnd);
    }

    void pump()
    {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }

    std::string readTail(const fs::path& file, size_t bytes)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) return {};
        in.seekg(0, std::ios::end);
        std::streamoff size = in.tellg();
        std::streamoff from = size > std::streamoff(bytes) ? size - std::streamoff(bytes) : 0;
        in.seekg(from);
        std::string s(size_t(size - from), '\0');
        in.read(s.data(), std::streamsize(s.size()));
        return s;
    }

    std::string lastLine(const std::string& text)
    {
        size_t end = text.find_last_not_of("\r\n ");
        if (end == std::string::npos) return {};
        size_t start = text.find_last_of('\n', end);
        return text.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1) + 1);
    }

    std::wstring widen(const std::string& s)
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
        return w;
    }

    // Where the setup is: dev\logs\setup-progress.txt ("<percent> <text>" or "ERR <message>"), the build's
    // steps (nfsc-build-status.txt: "HH:MM:SS n/6 text") and, while compiling, ninja's "[x/y]" in the build log.
    // Returns false once the setup reported an error (text = the message).
    bool readProgress(const fs::path& logs, int& permille, std::wstring& text, std::wstring& detail)
    {
        std::string setup = lastLine(readTail(logs / "setup-progress.txt", 4096));
        if (setup.rfind("ERR ", 0) == 0) { text = widen(setup.substr(4)); return false; }
        int pct = 2;
        std::string setupText = "Getting ready";
        if (!setup.empty())
        {
            size_t sp = setup.find(' ');
            pct = std::atoi(setup.c_str());
            setupText = sp == std::string::npos ? "" : setup.substr(sp + 1);
        }
        permille = pct * 10;
        text = widen(setupText);
        detail.clear();
        if (pct >= 10 && pct < 100)
        {
            // Building: the build script's steps.
            std::string step = lastLine(readTail(logs / "nfsc-build-status.txt", 4096));
            size_t slash = step.find("/6 ");
            if (slash != std::string::npos && slash >= 1)
            {
                int n = step[slash - 1] - '0';
                std::string what = step.substr(slash + 3);
                static const int base[] = { 100, 120, 300, 340, 380, 420, 980 };
                permille = base[std::clamp(n, 0, 6)];
                bool downloading = what.find("Download") != std::string::npos || what.find("Unpack") != std::string::npos ||
                                   what.find("Microsoft") != std::string::npos || what.find("tools") != std::string::npos;
                text = n <= 1 || downloading ? L"Downloading the build tools" : n <= 4 ? L"Preparing the game's code" : L"Building the game";
                detail = widen(what);
                if (n == 5)
                {
                    // ninja: "[x/y] ..." lines.
                    std::string tail = readTail(logs / "nfsc-build.log", 16384);
                    size_t at = tail.rfind('[');
                    while (at != std::string::npos)
                    {
                        int x = 0, y = 0;
                        if (std::sscanf(tail.c_str() + at, "[%d/%d]", &x, &y) == 2 && y > 0)
                        {
                            permille = 420 + 560 * x / y;
                            detail = L"Compiling " + std::to_wstring(x) + L" of " + std::to_wstring(y);
                            break;
                        }
                        at = at ? tail.rfind('[', at - 1) : std::string::npos;
                    }
                }
            }
        }
        return true;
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
            L"  $prog = Join-Path $root 'dev\\logs\\setup-progress.txt'; New-Item -ItemType Directory -Force (Split-Path $prog) | Out-Null\n"
            L"  Add-Content $prog '1 Downloading the project'\n"
            L"  Write-Host 'Downloading the project (version " + wsha.substr(0, 7) + L")...' -ForegroundColor Cyan\n"
            L"  Invoke-WebRequest 'https://codeload.github.com/" + std::wstring(kRepo) + L"/zip/" + wsha + L"' -OutFile $zip -UseBasicParsing\n"
            L"  if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }\n"
            L"  Expand-Archive $zip $tmp -Force\n"
            L"  $top = (Get-ChildItem $tmp -Directory | Select-Object -First 1).FullName\n"
            L"  & (Join-Path $top 'scripts\\friend-setup.ps1') -FromLauncher -Rebuild -RootDir $root -SourceZip $zip\n"
            L"  $code = $LASTEXITCODE\n"
            L"  Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item $zip -Force -ErrorAction SilentlyContinue\n"
            L"  exit $code\n"
            L"} catch {\n"
            L"  Write-Host \"Setup stopped: $($_.Exception.Message)\" -ForegroundColor Red\n"
            L"  Add-Content (Join-Path " + psQuote(root) + L" 'dev\\logs\\setup-progress.txt') \"ERR $($_.Exception.Message)\"\n"
            L"  exit 1\n"
            L"}\n";

        // The first time: a few questions in our own window (the setup runs without asking anything).
        const fs::path logs = root / "dev" / "logs";
        if (!autoMode())
        {
            if (!fs::exists(root / "nfsc-data" / "netplay.ini", ec))
            {
                Answers a;
                wchar_t user[128] = {};
                GetEnvironmentVariableW(L"USERNAME", user, 128);
                a.name = user;
                a.needLicence = !haveVsTools(root);
                if (!askFirstSetup(a)) { logLine("first setup cancelled"); return 0; }
                SetEnvironmentVariableW(L"NFSC_SETUP_NAME", a.name.c_str());
                SetEnvironmentVariableW(L"NFSC_SETUP_ROLE", a.host ? L"h" : L"j");
                SetEnvironmentVariableW(L"NFSC_SETUP_CODE", a.code.c_str());
                if (a.licence) SetEnvironmentVariableW(L"NFSC_ACCEPT_MSVC_LICENSE", L"1");
                logLine("first setup: " + narrow(a.name) + (a.host ? ", hosting" : ", joining") + (a.licence ? ", licence accepted" : ""));
            }
            SetEnvironmentVariableW(L"NFSC_SETUP_AUTO", L"1");
        }
        fs::remove(logs / "setup-progress.txt", ec);
        fs::remove(logs / "nfsc-build-status.txt", ec);

        // Run the setup hidden, in a job (closing the window stops all of it), with a progress window.
        std::string utf16le;
        for (wchar_t ch : script) { utf16le += char(ch & 0xFF); utf16le += char(ch >> 8); }
        std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -EncodedCommand ";
        for (char ch : base64(utf16le)) cmd += wchar_t(ch);
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        int code = -1;
        Progress prog;
        prog.log = logs / "nfsc-build.log";
        openProgress(prog, built ? L"Updating Need for Speed Carbon" : L"Setting up Need for Speed Carbon");
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, root.c_str(), &si, &pi))
        {
            AssignProcessToJobObject(job, pi.hProcess);
            ResumeThread(pi.hThread);
            std::wstring error;
            for (;;)
            {
                bool finished = WaitForSingleObject(pi.hProcess, 200) == WAIT_OBJECT_0;
                int permille = 0;
                std::wstring text, detail;
                if (!readProgress(logs, permille, text, detail)) error = text;
                else
                {
                    SendMessageW(prog.bar, PBM_SETPOS, WPARAM(permille), 0);
                    SetWindowTextW(prog.status, text.c_str());
                    SetWindowTextW(prog.detail, detail.c_str());
                }
                pump();
                if (prog.closed) { logLine("setup stopped from the window"); CloseHandle(job); return 1; }
                if (finished) break;
            }
            DWORD exitCode = 1;
            GetExitCodeProcess(pi.hProcess, &exitCode);
            code = int(exitCode);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            if (code != 0 || !fs::exists(game, ec))
            {
                // Say what went wrong and wait for the player to close the window.
                if (error.empty()) error = L"The setup didn't finish.";
                SetWindowTextW(prog.status, (L"Setup stopped: " + error).c_str());
                SetWindowTextW(prog.detail, L"Send dev\\logs\\nfsc-build.log from this folder to whoever gave you the launcher.");
                ShowWindow(prog.openLog, SW_SHOW);
                ShowWindow(prog.close, SW_SHOW);
                prog.done = true;
                logLine("setup failed: " + narrow(error));
                while (!prog.closed) { WaitMessage(); pump(); }
            }
            else
            {
                SendMessageW(prog.bar, PBM_SETPOS, 1000, 0);
                SetWindowTextW(prog.status, L"Starting the game...");
                SetWindowTextW(prog.detail, L"");
                pump();
                prog.done = true;
                Sleep(800);
                DestroyWindow(prog.wnd);
                pump();
            }
        }
        else
            logLine("couldn't start the setup (error " + std::to_string(GetLastError()) + ")");
        CloseHandle(job);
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
