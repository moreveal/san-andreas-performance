#include "settings.h"

#include <cstddef>
#include <cwchar>
#include <iterator>

namespace settings
{
UINT Read(HMODULE module, const wchar_t* section, const wchar_t* key, const wchar_t* originalFile) noexcept
{
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return unspecified;

    auto* separator = std::wcsrchr(path, L'\\');
    auto* filename = separator ? separator + 1 : path;
    auto* extension = std::wcsrchr(filename, L'.');
    constexpr wchar_t iniExtension[] = L".ini";
    if (!extension || path + MAX_PATH - extension < static_cast<std::ptrdiff_t>(std::size(iniExtension)))
        return unspecified;

    const auto read = [&] { return GetPrivateProfileIntW(section, key, -1, path); };
    std::wmemcpy(extension, iniExtension, std::size(iniExtension));
    const auto current = read();
    if (current != unspecified)
        return current;

    const auto readFrom = [&](const wchar_t* name) {
        const auto size = std::wcslen(name) + 1;
        if (size > static_cast<std::size_t>(path + MAX_PATH - filename))
            return unspecified;
        std::wmemcpy(filename, name, size);
        return read();
    };

    const auto previous = readFrom(L"SanAndreasParallel.ini");
    return previous == unspecified && originalFile ? readFrom(originalFile) : previous;
}
} // namespace settings
