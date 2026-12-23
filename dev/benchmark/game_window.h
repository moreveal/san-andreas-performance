#pragma once

namespace sap_benchmark
{
// Private fixture only. Must run after the user-directory guard and before
// the game creates any top-level window. False means stop the hidden run.
bool PrepareHiddenGameWindow() noexcept;
bool HiddenGameWindowPrepared() noexcept;
}
