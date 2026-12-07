#pragma once

#include <windows.h>

namespace settings
{
inline constexpr UINT unspecified = static_cast<UINT>(-1);

UINT Read(HMODULE module, const wchar_t* section, const wchar_t* key, const wchar_t* originalFile = nullptr) noexcept;
} // namespace settings
