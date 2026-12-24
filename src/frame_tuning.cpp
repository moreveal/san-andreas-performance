#include "profile.h"
#include "menu.h"
#include "frame_tuning.h"
#include "performance_mode.h"

#include <windows.h>
#include <d3d9.h>

namespace frame_tuning
{
namespace
{
Selector selection;
bool sampling = false;

double TickMilliseconds() noexcept
{
    LARGE_INTEGER frequency{};
    return QueryPerformanceFrequency(&frequency) && frequency.QuadPart ? 1000.0 / frequency.QuadPart : 0.0;
}
} // namespace

void BeginFrame() noexcept
{
    static const double scale = TickMilliseconds();
    static LARGE_INTEGER previous{};
    static const void* previousDevice = nullptr;
    static std::array<unsigned, 7> previousMode{};
    const auto* device = *reinterpret_cast<void* const*>(0xC97C28);
    const auto& settings = *reinterpret_cast<const D3DPRESENT_PARAMETERS*>(0xC9C040);
    const std::array<unsigned, 7> mode{settings.BackBufferWidth,
                                       settings.BackBufferHeight,
                                       static_cast<unsigned>(settings.BackBufferFormat),
                                       static_cast<unsigned>(settings.MultiSampleType),
                                       settings.MultiSampleQuality,
                                       static_cast<unsigned>(settings.Windowed),
                                       settings.PresentationInterval};
    LARGE_INTEGER now{};
    const bool running =
        !sap_menu::open && performance::IsEnabled() && performance::InForeground() && performance::HasCacheHeadroom() && device &&
        scale && QueryPerformanceCounter(&now);
    if (device != previousDevice || mode != previousMode)
    {
        selection = Selector{};
        sampling = false;
    }
    else if (!running && sampling)
        selection.Pause();
    if (running && sampling)
    {
        const auto nearby = *reinterpret_cast<const int*>(0xB76844);
        const auto distant = *reinterpret_cast<const int*>(0xB76840);
        const auto entities = nearby >= 0 && nearby <= 65535 && distant >= 0 && distant <= 65535 ? nearby + distant : 0;
        selection.FinishFrame((now.QuadPart - previous.QuadPart) * scale, entities);
    }
    sampling = running;
    previousDevice = device;
    previousMode = mode;
    previous = now;
}

void AwaitPacketData() noexcept
{
    selection.AwaitPacketData();
}

bool PacketsIdle() noexcept
{
#ifdef SAP_BENCHMARK
    if (probePackets)
        return false;
#endif
    return sampling && selection.PacketsIdle();
}

bool MayProbe(Pass pass) noexcept
{
    return !sampling || selection.MayProbe(pass);
}

bool Keeping(Pass pass) noexcept
{
    return selection.Keeping(pass);
}

void Reused(Pass pass, Source source) noexcept
{
    if (sampling)
        selection.Reused(pass, source);
}

bool Use(Pass pass, Source source) noexcept
{
    const bool preview = sap_menu::open && performance::IsEnabled() && performance::InForeground() &&
                         performance::HasCacheHeadroom();
#ifdef SAP_BENCHMARK
    // Diagnostic workload only. Keep native eligibility and all observer
    // checks, but test packet passes even if calibration rejected them.
    if ((probePackets == 2 || (probePackets == 3 && probePhase != 3)) && (pass == Pass::WorldEarly || pass == Pass::LodEarly || pass == Pass::AlphaEarly))
        return false;
    if (probePackets && sampling && (pass == Pass::World || pass == Pass::WorldEarly ||
        pass == Pass::Lod || pass == Pass::LodEarly || pass == Pass::Alpha || pass == Pass::AlphaEarly))
    {
        if (probePackets == 3 && probePhase == 0) return false;
        if (sap_profile::owner.load() == GetCurrentThreadId())
            sap_profile::current.paths |= 1u << static_cast<unsigned>(pass);
        return true;
    }
#endif
    const bool use = sampling ? selection.Use(pass, source) : preview ? selection.Stable(pass) : pass == Pass::Stencil;
#ifdef SAP_PROFILE
    if (use && performance::IsEnabled() && sap_profile::owner.load() == GetCurrentThreadId())
        sap_profile::current.paths |= 1u << static_cast<unsigned>(pass);
#endif
    return use;
}
} // namespace frame_tuning
