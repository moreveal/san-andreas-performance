#include "profile.h"
#include "features.h"
#include "menu.h"
#include "frame_tuning.h"
#include "performance_mode.h"

#include <windows.h>
#include <d3d9.h>

namespace frame_tuning
{
namespace
{
bool Allowed(Pass pass) noexcept
{
#ifdef SAP_PROFILE
    constexpr features::Id ids[] = {features::Visible, features::Lod, features::Alpha, features::Grass,
        features::Stencil, features::Visible, features::Lod, features::Alpha, features::Packed};
    static_assert(std::size(ids) == static_cast<unsigned>(Pass::Count));
    return features::Allowed(ids[static_cast<unsigned>(pass)]);
#else
    (void)pass;
    return true;
#endif
}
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
    using Meter = sap_menu::GainMeter;
    static bool measuring{}, wasEnabled{};
    const bool enabled = performance::IsEnabled();
    const bool available = performance::InForeground() && performance::HasCacheHeadroom() &&
                         device && scale && QueryPerformanceCounter(&now);
    const bool measure = !sap_menu::open && available;
    const bool running = measure && enabled;
    if (!available || !enabled || !sap_menu::open) sap_menu::probe = {};
    if (device != previousDevice || mode != previousMode)
    {
        sap_menu::probe = {};
        selection = Selector{};
        sampling = measuring = false;
        sap_menu::gain = {};
    }
    if (!running && sampling) selection.Pause();
    if (!performance::InForeground() || !performance::HasCacheHeadroom() || !device)
        sap_menu::gain = {};
#ifdef SAP_PROFILE
    static unsigned mask{};
    const auto currentMask = features::disabledMask.load(std::memory_order_relaxed);
    if (mask != currentMask)
    {
        sap_menu::probe = {};
        mask = currentMask;
        sap_menu::gain = {};
        measuring = false;
    }
#endif
    if (measure || sap_menu::open)
    {
        const auto nearby = *reinterpret_cast<const int*>(0xB76844);
        const auto distant = *reinterpret_cast<const int*>(0xB76840);
        const bool valid = nearby >= 0 && nearby <= 65535 && distant >= 0 && distant <= 65535;
        const auto* camera = reinterpret_cast<const float*>(0xB76870);
        sap_menu::currentScene = {valid ? nearby : 0, valid ? distant : 0, camera[0], camera[1], camera[2],
                                  *reinterpret_cast<const float*>(0xB7684C)};
        if (available && enabled && sap_menu::open)
        {
            if (valid) sap_menu::probe.Advance((now.QuadPart-previous.QuadPart)*scale, GetTickCount64(),
                                               sap_menu::currentScene);
            else sap_menu::probe = {};
        }
        if (measure && measuring && enabled == wasEnabled)
        {
            const double ms = (now.QuadPart-previous.QuadPart)*scale;
            const auto path = !enabled ? Meter::Off : singlePassDrawn ? Meter::SinglePass :
                              selection.StockShadowTrial() ? Meter::StockShadow : Meter::Other;
            if (valid) sap_menu::gain.Sample(path, ms, GetTickCount64(), sap_menu::currentScene);
            else sap_menu::gain = {};
            if (running && sampling) selection.FinishFrame(ms, valid ? nearby+distant : 0);
        }
        else sap_menu::gain.Pause();
    }
    singlePassDrawn = false;
    measuring = measure;
    wasEnabled = enabled;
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
    return sampling && selection.PacketsIdle();
}

bool MayProbe(Pass pass) noexcept
{
    return Allowed(pass) && (!sampling || selection.MayProbe(pass));
}

bool Keeping(Pass pass) noexcept
{
    return Allowed(pass) && selection.Keeping(pass);
}

void Reused(Pass pass, Source source) noexcept
{
    if (sampling)
        selection.Reused(pass, source);
}

bool Use(Pass pass, Source source) noexcept
{
    if (!Allowed(pass)) return false;
    const bool preview = sap_menu::open && performance::IsEnabled() && performance::InForeground() &&
                         performance::HasCacheHeadroom();
    const bool use = sampling ? selection.Use(pass, source) : preview ? selection.Stable(pass) : pass == Pass::Stencil;
#ifdef SAP_PROFILE
    if (use && performance::IsEnabled() && sap_profile::owner.load() == GetCurrentThreadId())
        sap_profile::current.paths |= 1u << static_cast<unsigned>(pass);
#endif
    return use;
}
} // namespace frame_tuning
