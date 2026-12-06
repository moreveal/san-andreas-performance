#pragma once

#include <windows.h>

void StartAudioRuntime(HMODULE module) noexcept;
void SetAudioPerformanceMode(bool enabled) noexcept;
