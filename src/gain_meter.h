#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sap_menu
{
// Two short rolling windows, sampled only with the menu visible. Never
// silently switch modes for the player or compare against a previous scene.
struct GainMeter
{
    struct Window
    {
        std::array<float, 8> samples{};
        unsigned count{};

        float Rate() const noexcept
        {
            if (count < samples.size()) return 0;
            auto sorted = samples;
            std::sort(sorted.begin(), sorted.end());
            const float median = (sorted[3] + sorted[4]) * .5f;
            return sorted[6] - sorted[1] <= median * .10f ? median : 0;
        }
    };
    Window modes[2]{};
    unsigned settle{};
    bool active{};
    std::uint64_t started{};

    void Sample(bool enabled, float fps, std::uint64_t now, bool comparable) noexcept
    {
        if (!comparable || !started || now - started > 15000)
        {
            *this = {};
            started = now;
            active = enabled;
            settle = 2;
        }
        if (enabled != active)
        {
            active = enabled;
            modes[enabled] = {};
            settle = 2;
        }
        if (settle) { --settle; return; }
        if (fps > 0 && std::isfinite(fps))
        {
            auto& w = modes[enabled];
            w.samples[w.count++ % w.samples.size()] = fps;
        }
    }
};
}
