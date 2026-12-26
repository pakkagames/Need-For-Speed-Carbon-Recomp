#include "settings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

#include "../kernel/files.h"
#include "../log.h"
#include "xenia/nfsc_stats.h"

std::atomic<int> nfsc_fps_cap{ 60 };

namespace nfsc::settings
{
    namespace
    {
        std::mutex gLock;
        bool gLoaded = false;
        Graphics gCurrent, gAtStart;

        // NFSC_SETTINGS_FILE: another file (test runs use their own, so they never change the player's).
        std::filesystem::path path()
        {
            if (const char* e = std::getenv("NFSC_SETTINGS_FILE")) return e;
            return nfsc::files::DataDir() / "settings.ini";
        }

        int clampInt(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

        void sanitize(Graphics& g)
        {
            g.resolutionScale = clampInt(g.resolutionScale, 1, 3);
            g.anisotropic = clampInt(g.anisotropic, -1, 5);
            g.fpsCap = g.fpsCap <= 30 ? 30 : g.fpsCap >= 120 ? 120 : 60;
            g.antiAliasing = clampInt(g.antiAliasing, 0, 2);
        }

        void load()
        {
            if (gLoaded) return;
            gLoaded = true;
            std::ifstream in(path());
            std::string line;
            while (std::getline(in, line))
            {
                auto eq = line.find('=');
                if (eq == std::string::npos || line[0] == '#' || line[0] == ';') continue;
                std::string key = line.substr(0, eq), value = line.substr(eq + 1);
                while (!key.empty() && key.back() == ' ') key.pop_back();
                int v = std::atoi(value.c_str());
                if (key == "resolution_scale") gCurrent.resolutionScale = v;
                else if (key == "anisotropic") gCurrent.anisotropic = v;
                else if (key == "fps_cap") gCurrent.fpsCap = v;
                else if (key == "fullscreen") gCurrent.fullscreen = v != 0;
                else if (key == "sharp_scaling") gCurrent.sharpScaling = v != 0;
                else if (key == "anti_aliasing") gCurrent.antiAliasing = v;
            }
            // NFSC_FPS_CAP (tests): overrides the file's frame-rate cap.
            if (const char* e = std::getenv("NFSC_FPS_CAP"); e && std::atoi(e) > 0) gCurrent.fpsCap = std::atoi(e);
            sanitize(gCurrent);
            nfsc_fps_cap = gCurrent.fpsCap;
            xe::nfsc_stats::fxaa = gCurrent.antiAliasing;
        }

        void save()
        {
            std::ofstream out(path(), std::ios::trunc);
            out << "# Need for Speed Carbon (recompiled): graphics settings, set in Options > Video > Advanced.\n"
                << "# resolution_scale: 1 = 720p, 2 = 1440p, 3 = 2160p (next start)\n"
                << "resolution_scale=" << gCurrent.resolutionScale << "\n"
                << "# anisotropic: -1 = game default, 0 = off, 1..5 = 1x, 2x, 4x, 8x, 16x (next start)\n"
                << "anisotropic=" << gCurrent.anisotropic << "\n"
                << "fps_cap=" << gCurrent.fpsCap << "\n"
                << "fullscreen=" << (gCurrent.fullscreen ? 1 : 0) << "\n"
                << "sharp_scaling=" << (gCurrent.sharpScaling ? 1 : 0) << "\n"
                << "# anti_aliasing: 0 = off, 1 = FXAA, 2 = FXAA (high)\n"
                << "anti_aliasing=" << gCurrent.antiAliasing << "\n";
        }
    }

    Graphics Get()
    {
        std::lock_guard l(gLock);
        load();
        return gCurrent;
    }

    void Set(const Graphics& g)
    {
        std::lock_guard l(gLock);
        load();
        gCurrent = g;
        sanitize(gCurrent);
        nfsc_fps_cap = gCurrent.fpsCap;
        xe::nfsc_stats::fxaa = gCurrent.antiAliasing;
        save();
    }

    Graphics AtStart()
    {
        std::lock_guard l(gLock);
        load();
        return gAtStart;
    }

    void MarkStarted()
    {
        std::lock_guard l(gLock);
        load();
        gAtStart = gCurrent;
        log("settings: resolution x%d, anisotropic %d, %d fps cap, %s, %s scaling", gCurrent.resolutionScale,
            gCurrent.anisotropic, gCurrent.fpsCap, gCurrent.fullscreen ? "fullscreen" : "windowed",
            gCurrent.sharpScaling ? "sharp" : "smooth");
    }

    Graphics Defaults() { return Graphics{}; }
}
