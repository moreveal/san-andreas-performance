#pragma once

namespace sap_benchmark
{
enum class InventoryStage { GameplayBegin, Completion };

// Snapshot the actual loaded image list only at gameplay boundaries. If known,
// rendererCode must be an observed native/outer D3D9 method address, not a
// nominated DLL name. A missing address deliberately leaves renderer ownership
// unverified.
void CaptureRuntimeInventory(InventoryStage stage, const void* rendererCode = nullptr) noexcept;
}
