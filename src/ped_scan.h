#pragma once

namespace crowd
{
#ifdef SAP_BENCHMARK
inline bool sparsePrune{};
#endif
void MinSectorX();
void MinSectorY();
void MaxSectorX();
void MaxSectorY();
void FindNearestSlot();
void InitializeDistanceScan();
void ScanDenseSector();
void __fastcall ClearScannedReferences(void* object, void*) noexcept;
void RegisterScannedPed();
bool NativePruneStillMatches() noexcept;
} // namespace crowd
