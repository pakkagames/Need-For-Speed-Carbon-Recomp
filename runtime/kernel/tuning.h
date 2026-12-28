#pragma once
#include <string>

// Dyno-style tuning for the player's car (engine, ECU, turbo, gearing, suspension, brakes, tires, nitrous,
// aero), applied each time the game builds the player's car for a race. The settings are shared with the
// tuning page (render/video_menu.cpp, F9) and saved to nfsc-data/tuning.ini.
namespace nfsc::tuning
{
    enum class Kind { Percent, Offset };
    struct Slider
    {
        const char* group;  // ENGINE, TURBO, ...
        const char* label;
        const char* help;
        Kind kind;
        float min, max, step, def;
        const char* unit;   // for offsets: "rpm", "in", "%"
    };

    int Count();
    const Slider& Get(int i);
    float Value(int i);
    void SetValue(int i, float v);
    void ResetAll();
    // The value as shown, e.g. "115%" or "+500 rpm".
    std::string ValueText(int i);
    // What the player's car had before tuning, from the last time it was built ("" before the first race).
    std::string StockText(int i);
    // Whether any setting differs from stock.
    bool Active();
    // Writes nfsc-data/tuning.ini (the page calls it when it closes).
    void Save();
}
