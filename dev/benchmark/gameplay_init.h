#pragma once

#include <windows.h>
#include "gameplay_init_contract.h"

using SapBenchGameplayInitObserver = void(__cdecl*)(const SapBenchGameplayInitialization*);
extern "C" __declspec(dllexport) BOOL __cdecl SapBenchSetGameplayInitObserver(SapBenchGameplayInitObserver observer) noexcept;
