#include "gameplay_init.h"
#include "native_tape.h"
#include "boot_marker.h"
#include "world_packets/device_route.h"

#include <kthook/kthook.hpp>
#include <array>
#include <atomic>
#include <memory>
#include <initializer_list>

namespace
{
// The supported R3 application handler reads these first two parameters.
// No other receive handler or transport callback is intercepted.
struct NativeParameters
{
    const std::uint8_t* data;
    std::uint32_t bits;
};
using InitHook = kthook::kthook_simple<void(__cdecl*)(NativeParameters*)>;
std::atomic<SapBenchGameplayInitObserver> observer{};
std::atomic<DWORD> observerThread{};
bool installed{}, rejected{};

void Observe(const InitHook& hook, NativeParameters* parameters) noexcept
{
    const auto callback = observer.load(std::memory_order_acquire);
    if (callback && sap_benchmark::NativeInputRecordingActive())
    {
        sap_benchmark::BootMarker("native_gameplay_init_observed");
        namespace route = world_packets::device_route;
        if (observerThread.load(std::memory_order_relaxed) != GetCurrentThreadId())
            sap_benchmark::BootMarker("native_gameplay_init_wrong_thread");
        else if (route::Region(parameters, sizeof(NativeParameters)) && parameters->bits && parameters->bits <= 8192 &&
                 route::Region(parameters->data, (parameters->bits + 7) / 8))
        {
            SapBenchGameplayInitialization fields{};
            if (sap_benchmark::ReadGameplayInitialization(parameters->data, parameters->bits, fields))
            {
                sap_benchmark::BootMarker("native_gameplay_init_decoded");
                callback(&fields);
            }
            else
                sap_benchmark::BootMarker("native_gameplay_init_decode_failed");
        }
        else
            sap_benchmark::BootMarker("native_gameplay_init_decode_failed");
    }
    hook.get_trampoline()(parameters);
}

bool SupportedHandler(HMODULE client) noexcept
{
    constexpr unsigned rva = 0x10320;
    constexpr unsigned size = 0x80;
    const auto* entry = reinterpret_cast<const std::uint8_t*>(client) + rva;
    if (world_packets::device_route::Region(entry, size, true) != client)
        return false;
    std::array<std::uint8_t, size> bytes{};
    std::memcpy(bytes.data(), entry, bytes.size());
    const auto delta = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(client)) - 0x10000000u;
    for (const auto offset : {0x3, 0x42, 0x6e})
    {
        std::uint32_t value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        value -= delta;
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto value : bytes)
        hash = (hash ^ value) * 1099511628211ull;
    return hash == 0x1bceefc4f27795aeull;
}
}

extern "C" BOOL __cdecl SapBenchSetGameplayInitObserver(SapBenchGameplayInitObserver callback) noexcept
{
    if (!callback)
    {
        observer.store(nullptr, std::memory_order_release);
        return TRUE;
    }
    if (!sap_benchmark::NativeInputRecordingActive() || rejected)
        return FALSE;
    if (!installed)
    {
        const auto client = GetModuleHandleW(L"samp.dll");
        if (!client)
            return FALSE;
        if (!SupportedHandler(client))
        {
            rejected = true;
            sap_benchmark::BootMarker("native_gameplay_init_contract_missing");
            return FALSE;
        }
        try
        {
            auto hook = std::make_unique<InitHook>(reinterpret_cast<std::uintptr_t>(client) + 0x10320, &Observe, false);
            if (!hook->install())
            {
                rejected = true;
                sap_benchmark::BootMarker("native_gameplay_init_observer_failed");
                return FALSE;
            }
            installed = true;
            hook.release();
            sap_benchmark::BootMarker("native_gameplay_init_observer_ready");
        }
        catch (...)
        {
            rejected = true;
            sap_benchmark::BootMarker("native_gameplay_init_observer_failed");
            return FALSE;
        }
    }
    observerThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    observer.store(callback, std::memory_order_release);
    return TRUE;
}
