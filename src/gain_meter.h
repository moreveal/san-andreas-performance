#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sap_menu
{
// Background observations are separate from the short menu-only comparison.
struct GainMeter
{
    enum Mode { Off, StockShadow, SinglePass, Other };
    struct Scene
    {
        int nearCount, lods;
        float x, y, z, heading;
        bool Matches(const Scene& b) const noexcept
        {
            const float dx=x-b.x, dy=y-b.y, dz=z-b.z;
            return std::abs(nearCount-b.nearCount) <= (std::max)(10, nearCount/10) &&
                   std::abs(lods-b.lods) <= (std::max)(5, lods/8) &&
                   dx*dx+dy*dy+dz*dz <= 25 && std::abs(heading-b.heading) <= .18f;
        }
    };
    struct Result { double percent{}; bool valid{}, shadows{}; };
    struct MenuProbe
    {
        static constexpr unsigned warmup = 2, samples = 5, block = warmup + samples, frames = 3*block;
        static constexpr std::uint64_t holdMs = 1500;
        Scene anchor{};
        std::array<double, samples> times{};
        unsigned step{};
        bool running{};
        double stock{}, fast{};
        std::uint64_t refresh{};
        Result result{};

        bool Native() const noexcept { return running && step >= block && step < 2*block; }

        // Bracket stock with two nearby optimized blocks. Never compare a live
        // frame against a seconds-old reference while the view is moving.
        void Advance(double ms, std::uint64_t now, const Scene& scene) noexcept
        {
            if (now < refresh) return;
            if (!running)
            {
                running = true;
                anchor = scene;
                step = 0;
                return;
            }
            if (!anchor.Matches(scene) || !(ms > 0 && ms < 100))
            {
                *this = {};
                return;
            }
            const unsigned pos = step++ % block;
            if (pos < warmup) return;
            times[pos-warmup] = ms;
            if (pos+1 != block) return;
            std::sort(times.begin(),times.end());
            const double mid = times[samples/2];
            if (times[3]-times[1] > mid*.25)
            {
                *this = {};
                return;
            }
            if (step == block) { fast = mid; return; }
            if (step == 2*block) { stock = mid; return; }
            if (std::abs(fast-mid) > .10*(std::min)(fast,mid))
            {
                *this = {};
                return;
            }
            result = {(stock/((fast+mid)*.5)-1)*100, true, false};
            running = false;
            refresh = now + holdMs;
        }
    };
    Result recent{};
    std::uint64_t measuredAt{};
    struct Reading { Scene scene{}; double ms{}; std::uint64_t time{}; };
    std::array<Reading, 4> last{};
    std::array<double, 8> samples{};
    Scene anchor{};
    Mode mode = Other;
    unsigned count{}, settle{3};

    void Pause() noexcept { count = 0; settle = 3; }

    void Sample(Mode next, double ms, std::uint64_t now, Scene scene) noexcept
    {
        if (next != mode || !(ms > 0 && ms < 250))
        {
            mode = next;
            Pause();
        }
        if (settle) { --settle; return; }
        if (!count || !anchor.Matches(scene)) { anchor = scene; count = 0; }
        samples[count++] = ms;
        if (count != samples.size()) return;
        count = 0;
        std::sort(samples.begin(),samples.end());
        const double median = (samples[3]+samples[4])*.5;
        if (samples[6]-samples[1] <= median*.25)
        {
            last[mode] = {scene, median, now};
            const auto pair = Read(now, scene);
            if (pair.valid)
            {
                recent = pair;
                measuredAt = now;
            }
        }
    }

    Result History(std::uint64_t now) const noexcept
    {
        return now-measuredAt <= 90000 ? recent : Result{};
    }

    Result Read(std::uint64_t now, const Scene& scene) const noexcept
    {
        const auto& on = last[Other].time > last[SinglePass].time ? last[Other] : last[SinglePass];
        if (!on.ms || now-on.time > 10000 || !scene.Matches(on.scene)) return {};
        for (Mode kind : {Off, StockShadow})
        {
            const auto& ref = last[kind];
            if (kind == StockShadow && &on != &last[SinglePass]) break;
            if (ref.ms && now-ref.time <= 10000 && scene.Matches(ref.scene) && on.scene.Matches(ref.scene))
                return {(ref.ms/on.ms-1)*100, true, kind==StockShadow};
        }
        return {};
    }
};
}
