#pragma once

#include <cstdint>

namespace samp_objects
{
constexpr std::uintptr_t kAttachmentLookup = 0x137F0;
constexpr unsigned kAttachmentPrologueSize = 6;

void InstallAttachmentLookup(std::uintptr_t address) noexcept;
bool AttachmentLookupIntact(std::uintptr_t address) noexcept;
} // namespace samp_objects
