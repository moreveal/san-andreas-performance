#include "audio_runtime.h"

#include "performance_mode.h"
#include "modules/runtime_bootstrap.h"
#include "modules/runtime_context.h"

bool ConsumeEmbeddedAudioCommand();

bool CheatCommandConsume()
{
    return ConsumeEmbeddedAudioCommand() && performance::IsEnabled();
}

namespace
{
SRWLOCK audioModeLock = SRWLOCK_INIT;
bool embeddedReady = false;
bool savedAudioEnabled = true;
bool audioActive = true;

void ApplyMode(bool active) noexcept
{
    if (audioActive == active)
        return;
    if (!active)
        savedAudioEnabled = AudioConfigIsEnabled();
    AudioConfigOverrideEnabled(active && savedAudioEnabled);
    runtime::ApplyRuntimeState();
    audioActive = active;
}

DWORD WINAPI StartAudioWorker(void* module)
{
    if (GetModuleHandleW(L"AudioRuntime.asi"))
        return 0;

    runtime::gModule = static_cast<HMODULE>(module);
    const auto result = runtime::WorkerThread(nullptr);
    if (result == 0)
    {
        AcquireSRWLockExclusive(&audioModeLock);
        embeddedReady = true;
        if (!performance::IsEnabled())
            ApplyMode(false);
        ReleaseSRWLockExclusive(&audioModeLock);
    }
    return result;
}
} // namespace

void SetAudioPerformanceMode(bool active) noexcept
{
    AcquireSRWLockExclusive(&audioModeLock);
    if (embeddedReady)
        ApplyMode(active);
    ReleaseSRWLockExclusive(&audioModeLock);
}

void StartAudioRuntime(HMODULE module) noexcept
{
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000)
        return;

    std::uint32_t signature = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(runtime::kGameSignatureAddress),
                           &signature, sizeof(signature), nullptr) ||
        (signature != runtime::kGame10UsCompactSignature && signature != runtime::kGame10UsHoodlumSignature))
        return;

    // The sound hooks and the playback thread can both outlive the loader's reference.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(module), &pinned))
        return;

    // Bootstrap waits until the Windows loader releases its lock before running.
    if (HANDLE worker = CreateThread(nullptr, 0, &StartAudioWorker, module, 0, nullptr))
        CloseHandle(worker);
}
