// Setup: the player points it at their copy of the game and it does the rest: checks the disc, recompiles the
// game's code, compiles the game and the launcher, and takes the icon and the launcher's logo from the game.
// Nothing of the game comes with this project; all of it is made on the player's PC and stays there.
//
//   MewSetup.exe                      the window
//   MewSetup.exe --prepare --game X   the whole build without a window ("progress 0.42 Text" lines, exit code);
//                                     "progress 1 Already built" when nothing changed since the last finished build
//   MewSetup.exe --play --game X      starts the built game (exit code 3 when it isn't built yet)
// --data <folder> (or RECOMPLAUNCHER_DATA) is where the game's settings and saves go when it's started with --play.
// Options take "--game X" or "--game=X". RecompLauncher ships this as TokyoMewMew.exe (see recomplauncher.json).
#include "theme.h"
#include "../common/disc.h"
#include "../common/ini.h"
#include "../common/sha1.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")

namespace fs = std::filesystem;

namespace
{
    constexpr const char* KNOWN_EXE = "SLPM_871.78";
    constexpr const char* KNOWN_SHA1 = "4daf125b0bb3f99436b9fc490f4a975c80f28148";
    constexpr uint64_t NEEDED_BYTES = 2ull * 1024 * 1024 * 1024;
    constexpr int WIDTH = 780;
    int HEIGHT = 700;

    enum Control
    {
        ID_GAME = 100,
        ID_BROWSE,
        ID_BUILD,
        ID_LAUNCHER,
        ID_LOGFILE,
        ID_BAR,
        ID_LOG,
    };

    theme::Form g_form;
    HWND g_window, g_game, g_build, g_launcher, g_bar, g_log;
    int g_gameStatus, g_stepLabel, g_timeLabel, g_toolLabels[3];
    fs::path g_root, g_buildDir, g_logPath, g_dataDir;
    std::string g_failure;
    std::atomic<bool> g_busy;
    std::mutex g_logLock;
    std::wstring g_pendingLog;
    bool g_headless;
    constexpr UINT WM_APP_PROGRESS = WM_APP + 1, WM_APP_DONE = WM_APP + 2, WM_APP_LOG = WM_APP + 3;

    std::wstring Widen(const std::string& s)
    {
        if (s.empty())
            return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
        return w;
    }

    std::string Narrow(const std::wstring& w)
    {
        if (w.empty())
            return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    // ---- Reporting (to the window or, without one, to stdout) ----

    struct Progress
    {
        double value;
        std::wstring text;
    };
    Progress g_progress;
    std::mutex g_progressLock;

    void Log(const std::string& line)
    {
        {
            std::ofstream f(g_logPath, std::ios::app);
            f << line << "\n";
        }
        if (g_headless)
        {
            printf("%s\n", line.c_str());
            fflush(stdout);
            return;
        }
        std::lock_guard lock(g_logLock);
        g_pendingLog += Widen(line) + L"\r\n";
        PostMessageW(g_window, WM_APP_LOG, 0, 0);
    }

    void Report(double value, const std::wstring& text)
    {
        if (g_headless)
        {
            printf("progress %.3f %s\n", value, Narrow(text).c_str());
            fflush(stdout);
            return;
        }
        std::lock_guard lock(g_progressLock);
        g_progress = { value, text };
        PostMessageW(g_window, WM_APP_PROGRESS, 0, 0);
    }

    // Why the build stopped, in words a player can act on. Printed last without a window.
    bool Fail(const std::string& why)
    {
        g_failure = why;
        Log(why);
        return false;
    }

    // Runs a program, handing each line of its output to a function. Returns its exit code.
    int Run(const std::wstring& command, const fs::path& folder, const std::function<void(const std::string&)>& onLine)
    {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        HANDLE readPipe, writePipe;
        if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
            return -1;
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = writePipe;
        si.hStdError = writePipe;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION pi{};
        std::wstring cmd = command;
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &si, &pi))
        {
            CloseHandle(readPipe);
            CloseHandle(writePipe);
            return -1;
        }
        CloseHandle(writePipe);
        std::string pending;
        char buffer[4096];
        DWORD read;
        while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
        {
            pending.append(buffer, read);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos)
            {
                std::string line = pending.substr(0, nl);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                onLine(line);
                pending.erase(0, nl + 1);
            }
        }
        if (!pending.empty())
            onLine(pending);
        CloseHandle(readPipe);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return int(code);
    }

    // ---- Checks ----

    std::wstring FindVisualStudio()
    {
        wchar_t programFiles[MAX_PATH];
        GetEnvironmentVariableW(L"ProgramFiles(x86)", programFiles, MAX_PATH);
        fs::path vswhere = fs::path(programFiles) / L"Microsoft Visual Studio" / L"Installer" / L"vswhere.exe";
        if (!fs::exists(vswhere))
            return {};
        std::string found;
        Run(L"\"" + vswhere.wstring() + L"\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath", g_root,
            [&](const std::string& line) {
                if (!line.empty())
                    found = line;
            });
        return Widen(found);
    }

    bool HasClang()
    {
        wchar_t programFiles[MAX_PATH];
        GetEnvironmentVariableW(L"ProgramFiles", programFiles, MAX_PATH);
        return fs::exists(fs::path(programFiles) / L"LLVM" / L"bin" / L"clang-cl.exe");
    }

    struct DiscCheck
    {
        bool ok = false;
        std::wstring message;
    };

    DiscCheck CheckDisc(const fs::path& path)
    {
        DiscCheck r;
        if (path.empty())
        {
            r.message = L"Choose your disc image: the .cue file.";
            return r;
        }
        disc::Image image;
        if (!image.Open(path))
        {
            r.message = L"That isn't a disc image this can read (" + Widen(image.error()) + L"). Choose the .cue file of your copy.";
            return r;
        }
        std::vector<disc::FileEntry> files;
        if (!disc::ListRoot(image, files))
        {
            r.message = L"That isn't a PlayStation data disc.";
            return r;
        }
        const disc::FileEntry* exe = disc::Find(files, KNOWN_EXE);
        if (!exe)
        {
            r.message = L"That disc isn't Tokyo Mew Mew - Toujou! Shin Mew Mew (SLPM-87178).";
            return r;
        }
        std::vector<uint8_t> data;
        disc::ReadFile(image, *exe, data);
        if (sha1::Hex(data.data(), data.size()) != KNOWN_SHA1)
        {
            r.message = L"This copy's SLPM_871.78 differs from the release this project was made for. It may be modified.";
            return r;
        }
        bool hasAudioTrack = image.tracks().size() >= 2;
        r.ok = true;
        r.message = hasAudioTrack ? L"Tokyo Mew Mew (Japan, SLPM-87178): good." : L"Found the game, but not its CD audio track (Track 2): one song will be silent.";
        return r;
    }

    // ---- The build ----

    // Everything the build is made from. When none of it changed since the last finished build (the stamp in
    // out/build), there's nothing to do. The stamp is removed when a build starts and written when it finishes.
    fs::path StampPath() { return g_buildDir / L"mew-build.txt"; }

    std::string SourceFingerprint()
    {
        std::vector<fs::path> files{ g_root / L"CMakeLists.txt" };
        std::error_code ec;
        for (const wchar_t* dir : { L"recompiler", L"runtime", L"common", L"launcher", L"ui", L"setup", L"translation", L"thirdparty", L"tools" })
        {
            fs::recursive_directory_iterator it(g_root / dir, fs::directory_options::skip_permission_denied, ec), end;
            for (; !ec && it != end; it.increment(ec))
            {
                const fs::path& p = it->path();
                if (it->is_regular_file(ec) && p.extension() != L".pyc")
                    files.push_back(p);
            }
        }
        std::sort(files.begin(), files.end());
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void* data, size_t size) {
            const uint8_t* b = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; i++)
                h = (h ^ b[i]) * 1099511628211ull;
        };
        std::vector<char> buffer(1 << 20);
        for (const fs::path& p : files)
        {
            std::string name = Narrow(p.lexically_relative(g_root).generic_wstring()) + '\n';
            mix(name.data(), name.size());
            std::ifstream f(p, std::ios::binary);
            while (f.read(buffer.data(), std::streamsize(buffer.size())) || f.gcount() > 0)
                mix(buffer.data(), size_t(f.gcount()));
        }
        char hex[32];
        snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
        return hex;
    }

    std::string ReadStamp()
    {
        std::ifstream f(StampPath());
        std::string line;
        std::getline(f, line);
        return line;
    }

    // Visual Studio's C++ tools, which the build needs, don't run under Wine or Proton.
    bool UnderWine()
    {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && GetProcAddress(ntdll, "wine_get_version");
    }

    // Maps a sub-step's own 0..1 into the overall bar.
    struct Span
    {
        double from, to;
        double At(double f) const { return from + (to - from) * std::clamp(f, 0.0, 1.0); }
    };

    // Ninja's "[12/345]" lines.
    bool NinjaFraction(const std::string& line, double& f)
    {
        if (line.size() < 4 || line[0] != '[')
            return false;
        size_t slash = line.find('/'), close = line.find(']');
        if (slash == std::string::npos || close == std::string::npos || slash > close)
            return false;
        double done = atof(line.c_str() + 1), total = atof(line.c_str() + slash + 1);
        if (total <= 0)
            return false;
        f = done / total;
        return true;
    }

    int Compile(const std::wstring& targets, Span span, const std::wstring& text)
    {
        Report(span.from, text);
        std::wstring command = L"cmd /c \"\"" + (g_root / L"tools" / L"build.bat").wstring() + L"\" " + targets + L"\"";
        return Run(command, g_root, [&](const std::string& line) {
            Log(line);
            double f;
            if (NinjaFraction(line, f))
                Report(span.At(f), text);
        });
    }

    bool BuildAll(const fs::path& gamePath)
    {
        auto started = std::chrono::steady_clock::now();
        Log("Building from " + Narrow(gamePath.wstring()));

        Report(0.0, L"Checking your disc");
        DiscCheck check = CheckDisc(gamePath);
        Log(Narrow(check.message));
        if (!check.ok)
        {
            g_failure = Narrow(check.message);
            return false;
        }
        std::error_code ec;
        fs::space_info space = fs::space(g_root, ec);
        if (!ec && space.available < NEEDED_BYTES)
            Log("Warning: under 2 GB free on this drive; the build may run out of room.");
        if (UnderWine())
            return Fail("Setting up needs Windows: the game is compiled on your PC with Visual Studio's C++ tools, which don't run under Wine or Proton. "
                        "On Linux or a Steam Deck, use the Linux version instead (tools/steamdeck/README.txt).");
        if (FindVisualStudio().empty())
            return Fail("Visual Studio's C++ tools weren't found. Install \"Desktop development with C++\" (Visual Studio 2022 or its Build Tools), "
                        "then set up again.");
        std::string fingerprint = SourceFingerprint();
        fs::remove(StampPath(), ec);

        if (Compile(L"psxrecomp", { 0.02, 0.10 }, L"Building the recompiler") != 0)
            return Fail("The recompiler didn't build: the messages above say why.");

        // Recompile: the project's list of entry points, and the ones this PC's game has reported since the last build.
        Report(0.10, L"Recompiling the game's code");
        std::wstring command = L"\"" + (g_buildDir / L"psxrecomp.exe").wstring() + L"\" --disc \"" + gamePath.wstring() + L"\" --out \"" +
                               (g_root / L"out" / L"generated").wstring() + L"\" --extra \"" + (g_root / L"recompiler" / L"entries.txt").wstring() + L"\"";
        for (const fs::path& misses : { g_buildDir / L"user" / L"recomp_misses.txt", g_dataDir.empty() ? fs::path() : g_dataDir / L"user" / L"recomp_misses.txt" })
            if (!misses.empty() && fs::exists(misses))
                command += L" --extra \"" + misses.wstring() + L"\"";
        Span recompile{ 0.10, 0.18 };
        bool recompileError = false;
        int code = Run(command, g_root, [&](const std::string& line) {
            if (line.rfind("progress ", 0) == 0)
            {
                double f = atof(line.c_str() + 9);
                Report(recompile.At(f), L"Recompiling the game's code");
                return;
            }
            if (line.rfind("error ", 0) == 0)
                recompileError = true;
            Log(line);
        });
        if (code != 0 || recompileError)
            return Fail("Recompiling didn't work: the messages above say why.");

        if (Compile(L"MewMew MewMewCli MewLauncher", { 0.18, 0.86 }, L"Compiling the game (the longest step)") != 0)
            return Fail("The game didn't compile: the messages above say why.");

        // The icon and the launcher's logo, from the player's own game.
        Report(0.86, L"Taking the icon and logo from your game");
        fs::path assets = g_buildDir / L"assets";
        command = L"\"" + (g_buildDir / L"TokyoMewMewCli.exe").wstring() + L"\" --game \"" + gamePath.wstring() + L"\" --extract-assets \"" + assets.wstring() + L"\"";
        Run(command, g_buildDir, [&](const std::string& line) {
            if (line.find("[assets]") != std::string::npos || line.find("[main]") != std::string::npos)
                Log(line);
        });
        if (fs::exists(assets / L"icon.ico"))
        {
            fs::copy_file(assets / L"icon.ico", g_root / L"out" / L"generated" / L"icon.ico", fs::copy_options::overwrite_existing, ec);
            if (Compile(L"MewMew MewLauncher", { 0.92, 0.99 }, L"Adding the icon") != 0)
                Log("Adding the icon didn't work; the game works without it.");
        }
        else
            Log("The icon couldn't be taken from the game; the game works without it.");

        // The English text, which the build copies only when the game itself is linked again.
        fs::copy(g_root / L"translation", g_buildDir / L"translation", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        if (ec)
            return Fail("The English text couldn't be copied into out\\build: " + ec.message());

        // Where the disc is, for the launcher.
        ini::File settings;
        fs::path settingsPath = g_buildDir / L"settings.ini";
        settings.Load(settingsPath);
        settings.Set("Game", "Disc", Narrow(gamePath.wstring()));
        settings.Save(settingsPath);

        double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        char done[128];
        snprintf(done, sizeof(done), "Done in %d min %02d s.", int(seconds) / 60, int(seconds) % 60);
        Log(done);
        std::ofstream(StampPath()) << fingerprint << "\n";
        Report(1.0, L"Ready to play");
        return true;
    }

    // ---- The window ----

    void UpdateGameStatus()
    {
        wchar_t text[MAX_PATH * 2];
        GetWindowTextW(g_game, text, int(std::size(text)));
        DiscCheck check = CheckDisc(text);
        g_form.SetLabel(g_gameStatus, check.message, check.ok ? theme::GOOD : (text[0] ? theme::BAD : theme::DIM));
        EnableWindow(g_build, check.ok && !g_busy);
    }

    void Browse()
    {
        wchar_t file[MAX_PATH * 4] = {};
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = g_window;
        ofn.lpstrFilter = L"PlayStation disc image (*.cue)\0*.cue\0Raw disc image (*.bin)\0*.bin\0All files\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = DWORD(std::size(file));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ofn.lpstrTitle = L"Your copy of Tokyo Mew Mew (the .cue file)";
        if (GetOpenFileNameW(&ofn))
        {
            SetWindowTextW(g_game, file);
            UpdateGameStatus();
        }
    }

    void StartBuild()
    {
        if (g_busy)
            return;
        wchar_t text[MAX_PATH * 2];
        GetWindowTextW(g_game, text, int(std::size(text)));
        fs::path game = text;
        g_busy = true;
        EnableWindow(g_build, FALSE);
        EnableWindow(g_launcher, FALSE);
        SetWindowTextW(g_log, L"");
        std::thread([game] {
            auto started = std::chrono::steady_clock::now();
            std::atomic<bool> running = true;
            std::thread clock([&] {
                while (running)
                {
                    int s = int(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
                    wchar_t t[64];
                    swprintf_s(t, L"%d:%02d", s / 60, s % 60);
                    g_form.SetLabel(g_timeLabel, t, theme::DIM);
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                }
            });
            bool ok = BuildAll(game);
            running = false;
            clock.join();
            PostMessageW(g_window, WM_APP_DONE, ok ? 1 : 0, 0);
        }).detach();
    }

    void OpenLauncher()
    {
        fs::path launcher = g_buildDir / L"TokyoMewMewLauncher.exe";
        ShellExecuteW(nullptr, L"open", launcher.c_str(), nullptr, g_buildDir.c_str(), SW_SHOWNORMAL);
        PostQuitMessage(0);
    }

    void Build()
    {
        int y = g_form.HeaderHeight() + 22;
        const int x = 34, w = WIDTH - 68;

        g_form.AddSection(x, y, w, 100, L"Your game");
        y += 34;
        std::wstring last;
        {
            ini::File settings;
            settings.Load(g_buildDir / L"settings.ini");
            last = Widen(settings.Get("Game", "Disc"));
        }
        g_game = g_form.AddEdit(ID_GAME, x, y, w - 130, last);
        g_form.AddButton(ID_BROWSE, x + w - 120, y, 120, 28, L"Browse...");
        y += 34;
        g_gameStatus = g_form.AddLabel(x, y, w, 24, L"", theme::DIM);
        y += 50;

        g_form.AddSection(x, y, w, 110, L"What it needs");
        y += 34;
        std::wstring vs = FindVisualStudio();
        g_toolLabels[0] = g_form.AddLabel(x, y, w, 22, vs.empty() ? L"Visual Studio C++ tools: missing (install \"Desktop development with C++\")" : L"Visual Studio C++ tools: found",
            vs.empty() ? theme::BAD : theme::GOOD);
        y += 24;
        g_toolLabels[1] = g_form.AddLabel(x, y, w, 22, HasClang() ? L"Clang: found (faster builds)" : L"Clang: not found (optional; the build uses Microsoft's compiler)",
            HasClang() ? theme::GOOD : theme::DIM);
        y += 24;
        std::error_code ec;
        fs::space_info space = fs::space(g_root, ec);
        bool roomy = !ec && space.available >= NEEDED_BYTES;
        wchar_t freeText[128];
        swprintf_s(freeText, L"Free space here: %.1f GB (about 1 GB is used)", ec ? 0.0 : space.available / 1e9);
        g_toolLabels[2] = g_form.AddLabel(x, y, w, 22, freeText, roomy ? theme::GOOD : theme::WARNING);
        y += 52;

        g_form.AddSection(x, y, w, 250, L"Build");
        y += 34;
        g_stepLabel = g_form.AddLabel(x, y, w - 80, 22, L"Press Build: it checks your disc, recompiles the game and compiles it, all on this PC.", theme::TEXT);
        g_timeLabel = g_form.AddLabel(x + w - 70, y, 70, 22, L"", theme::DIM, theme::Font::Body, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        y += 28;
        g_bar = g_form.AddProgress(ID_BAR, x, y, w, 26);
        y += 36;
        g_log = g_form.AddLog(ID_LOG, x, y, w, 150);
        y += 170;

        g_form.AddButton(ID_LOGFILE, x, y, 140, 38, L"Open the log");
        g_launcher = g_form.AddButton(ID_LAUNCHER, x + w - 350, y, 170, 38, L"Open launcher");
        g_build = g_form.AddButton(ID_BUILD, x + w - 170, y, 170, 38, L"Build", true);
        EnableWindow(g_launcher, fs::exists(g_buildDir / L"TokyoMewMew.exe"));
        UpdateGameStatus();
    }

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        LRESULT result;
        if (g_form.Handle(message, wParam, lParam, result))
            return result;
        switch (message)
        {
        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
            case ID_BROWSE: Browse(); return 0;
            case ID_BUILD: StartBuild(); return 0;
            case ID_LAUNCHER: OpenLauncher(); return 0;
            case ID_LOGFILE: ShellExecuteW(nullptr, L"open", g_logPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); return 0;
            case ID_GAME:
                if (HIWORD(wParam) == EN_CHANGE && g_build)
                    UpdateGameStatus();
                return 0;
            }
            break;
        case WM_APP_PROGRESS:
        {
            Progress p;
            {
                std::lock_guard lock(g_progressLock);
                p = g_progress;
            }
            theme::SetProgress(g_bar, int(p.value * 1000));
            wchar_t pct[32];
            swprintf_s(pct, L"  (%d%%)", int(p.value * 100));
            g_form.SetLabel(g_stepLabel, p.text + pct, theme::TEXT);
            return 0;
        }
        case WM_APP_LOG:
        {
            std::wstring text;
            {
                std::lock_guard lock(g_logLock);
                text.swap(g_pendingLog);
            }
            int length = GetWindowTextLengthW(g_log);
            if (length > 200000)
            {
                SetWindowTextW(g_log, L"");
                length = 0;
            }
            SendMessageW(g_log, EM_SETSEL, length, length);
            SendMessageW(g_log, EM_REPLACESEL, FALSE, LPARAM(text.c_str()));
            return 0;
        }
        case WM_APP_DONE:
            g_busy = false;
            if (wParam)
            {
                g_form.SetLabel(g_stepLabel, L"Ready! Press Open launcher to choose your settings and play.", theme::GOOD);
                theme::SetProgress(g_bar, 1000);
                EnableWindow(g_launcher, TRUE);
                if (fs::exists(g_buildDir / L"assets" / L"logo.png"))
                    g_form.SetBanner(g_buildDir / L"assets" / L"logo.png");
            }
            else
                g_form.SetLabel(g_stepLabel, L"The build stopped. The log below says why.", theme::BAD);
            UpdateGameStatus();
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    fs::path FindRoot()
    {
        // Setup lives in out\setup; the project is two folders up. Also works run from the project folder.
        fs::path p = theme::ProgramFolder();
        for (int i = 0; i < 4; i++)
        {
            if (fs::exists(p / L"CMakeLists.txt") && fs::exists(p / L"recompiler"))
                return p;
            p = p.parent_path();
        }
        return fs::current_path();
    }

    // One argument for a Windows command line.
    std::wstring Quote(const std::wstring& a)
    {
        if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos)
            return a;
        std::wstring q = L"\"";
        size_t slashes = 0;
        for (wchar_t c : a)
        {
            if (c == L'\\')
            {
                slashes++;
                continue;
            }
            q.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            q += c;
        }
        q.append(slashes * 2, L'\\');
        return q + L"\"";
    }

    // --play: the built game, with its settings and saves in the data folder. Returns the game's exit code.
    int Play(fs::path game, const std::vector<std::wstring>& extra)
    {
        fs::path exe = g_buildDir / L"TokyoMewMew.exe";
        if (!fs::exists(exe))
        {
            const wchar_t* text = L"The game isn't built yet. Set it up first: start this program without --play.";
            if (GetEnvironmentVariableW(L"RECOMPLAUNCHER", nullptr, 0) == 0)
                MessageBoxW(nullptr, text, L"Tokyo Mew Mew", MB_OK | MB_ICONINFORMATION);
            return 3;
        }
        if (game.empty())
        {
            ini::File settings;
            settings.Load(g_buildDir / L"settings.ini");
            game = Widen(settings.Get("Game", "Disc"));
        }
        std::wstring command = Quote(exe.wstring());
        if (!game.empty())
            command += L" --game " + Quote(game.wstring());
        if (!g_dataDir.empty())
        {
            std::error_code ec;
            fs::create_directories(g_dataDir, ec);
            command += L" --settings " + Quote((g_dataDir / L"settings.ini").wstring()) + L" --user " + Quote((g_dataDir / L"user").wstring());
        }
        for (const std::wstring& a : extra)
            command += L" " + Quote(a);
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, g_buildDir.c_str(), &si, &pi))
            return 1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return int(code);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    g_root = FindRoot();
    g_buildDir = g_root / L"out" / L"build";
    std::error_code ec;
    fs::create_directories(g_root / L"out" / L"setup", ec);
    g_logPath = g_root / L"out" / L"setup" / L"setup.log";

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    fs::path gameArgument;
    bool prepare = false, play = false;
    std::vector<std::wstring> extra;
    {
        wchar_t data[MAX_PATH * 2];
        DWORD n = GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", data, DWORD(std::size(data)));
        if (n > 0 && n < std::size(data))
            g_dataDir = data;
    }
    for (int i = 1; i < argc; i++)
    {
        std::wstring a = argv[i];
        // "--name value" or "--name=value".
        auto option = [&](const wchar_t* name, fs::path& out) {
            size_t length = wcslen(name);
            if (a == name && i + 1 < argc)
                out = argv[++i];
            else if (a.size() > length && a.compare(0, length, name) == 0 && a[length] == L'=')
                out = a.substr(length + 1);
            else
                return false;
            return true;
        };
        if (a == L"--prepare")
            prepare = true;
        else if (a == L"--play")
            play = true;
        else if (option(L"--game", gameArgument) || option(L"--data", g_dataDir))
            continue;
        else
            extra.push_back(a);  // given to the game with --play
    }

    if (play)
        return Play(gameArgument, extra);

    if (prepare)
    {
        // Without a window: for scripts and launchers. Writes to the output it was given (RecompLauncher's pipe), or
        // to the console it was started from.
        if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN && AttachConsole(ATTACH_PARENT_PROCESS))
        {
            FILE* f;
            freopen_s(&f, "CONOUT$", "w", stdout);
        }
        g_headless = true;
        DiscCheck check = CheckDisc(gameArgument);
        if (!check.ok)
        {
            printf("wrong-input game %s\n", Narrow(check.message).c_str());
            fflush(stdout);
            return 1;
        }
        if (fs::exists(g_buildDir / L"TokyoMewMew.exe") && ReadStamp() == SourceFingerprint())
        {
            // Remember this copy for the launcher, as a build would.
            ini::File settings;
            fs::path settingsPath = g_buildDir / L"settings.ini";
            settings.Load(settingsPath);
            settings.Set("Game", "Disc", Narrow(gameArgument.wstring()));
            settings.Save(settingsPath);
            printf("progress 1 Already built\n");
            fflush(stdout);
            return 0;
        }
        fs::remove(g_logPath, ec);
        bool ok = BuildAll(gameArgument);
        printf("result %s\n", ok ? "ok" : "failed");
        if (!ok && !g_failure.empty())
            printf("%s\n", g_failure.c_str());
        fflush(stdout);
        return ok ? 0 : 1;
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);

    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = theme::LoadAppIcon(32);
    wc.lpszClassName = L"MewSetup";
    RegisterClassW(&wc);

    bool banner = fs::exists(g_buildDir / L"assets" / L"logo.png");
    HEIGHT = banner ? 740 : 700;
    RECT r{ 0, 0, WIDTH, HEIGHT };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    g_window = CreateWindowExW(0, wc.lpszClassName, L"Tokyo Mew Mew - Setup", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
        instance, nullptr);
    g_form.Attach(g_window, WIDTH, HEIGHT, L"Tokyo Mew Mew", L"Setup: builds the PC version from your own copy of the game");
    if (banner)
        g_form.SetBanner(g_buildDir / L"assets" / L"logo.png");
    Build();
    if (!gameArgument.empty())
    {
        SetWindowTextW(g_game, gameArgument.c_str());
        UpdateGameStatus();
    }
    ShowWindow(g_window, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        if (!IsDialogMessageW(g_window, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
