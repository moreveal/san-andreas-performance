#pragma once

namespace presentation
{
bool InstallMenu() noexcept;
void Install() noexcept;
#ifdef SAP_PROFILE
bool YieldToRecorder(void** table) noexcept;
#endif
bool PrepareModeChange() noexcept;
} // namespace presentation
