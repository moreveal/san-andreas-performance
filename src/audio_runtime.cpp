#include "features.h"
#include "audio_runtime.h"

#include "performance_mode.h"
#include "modules/runtime_bootstrap.h"
#include "modules/runtime_context.h"

bool ConsumeEmbeddedAudioCommand();

bool CheatCommandConsume()
{
    return ConsumeEmbeddedAudioCommand() && performance::Selected();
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

bool NativeGameAudio() noexcept
{
    const auto eax = GetModuleHandleW(L"eax.dll");
    if (!eax) return false;
    const auto factory = GetProcAddress(eax, "EAXDirectSoundCreate8");
    const auto base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!factory || !base) return false;
    // Some loaders replace or remove import metadata. Keep that route untouched.
    __try
    {
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 65536) return false;
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE ||
            nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IAT) return false;
        const auto& iat = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT];
        const auto size = nt->OptionalHeader.SizeOfImage;
        if (!iat.VirtualAddress || iat.VirtualAddress >= size || iat.Size > size - iat.VirtualAddress ||
            iat.Size > 65536 || iat.Size % sizeof(std::uintptr_t)) return false;
        return audio_compat::NativeFactory(reinterpret_cast<const std::uintptr_t*>(base + iat.VirtualAddress),
            iat.Size / sizeof(std::uintptr_t), reinterpret_cast<std::uintptr_t>(factory),
            reinterpret_cast<const unsigned char*>(factory));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

DWORD WINAPI StartAudioWorker(void* module)
{
    if (GetModuleHandleW(L"AudioRuntime.asi") || !NativeGameAudio())
    {
        features::Set(features::Audio, features::External);
        return 0;
    }

    runtime::gModule = static_cast<HMODULE>(module);
    const auto result = runtime::WorkerThread(nullptr);
    if (result == 0)
    {
        AcquireSRWLockExclusive(&audioModeLock);
        embeddedReady = true;
        features::Set(features::Audio);
        if (!performance::Selected())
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

    if (HANDLE worker = CreateThread(nullptr, 0, &StartAudioWorker, module, 0, nullptr))
        CloseHandle(worker);
}
