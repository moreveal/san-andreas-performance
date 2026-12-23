#pragma once

namespace sap_benchmark
{
// Private game-thread checkpoint journal. Call after the native frame
// snapshot/replay function so the checkpoint has the logical frame stamp.
void CaptureCheckpoint() noexcept;

// Publishes the complete nonempty journal. A failed or interrupted capture
// leaves its .part file unqualified.
bool FinishCheckpoints() noexcept;
}
