#pragma once

namespace collision
{
inline bool groupsCompatible{};
void ScanForward();
void ScanReverse();
void RefineReverseContacts();
void LookupPreparedContact();
void RememberPreparedContact();
void InitializeContactPreparation() noexcept;
void ValidateContactPreparation() noexcept;
void StartRayScan();
void __fastcall ReuseBoundCentre(const void* entity, void*, void* world, const void* local) noexcept;
extern volatile long placementTrigCompatible;
void TransformPlacement();
} // namespace collision
