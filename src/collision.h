#pragma once

namespace collision
{
void ScanForward();
void ScanReverse();
void RefineReverseContacts();
void StartRayScan();
void __fastcall ReuseBoundCentre(const void* entity, void*, void* world, const void* local) noexcept;
}
