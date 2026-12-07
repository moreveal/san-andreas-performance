#pragma once

namespace world_scan
{
void ArmReset(bool usesThunk) noexcept;
void InitializeOnFrame() noexcept;
void ResetHook();
bool NativeResetStillMatches() noexcept;
} // namespace world_scan
