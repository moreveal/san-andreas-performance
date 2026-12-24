#include "features.h"
#include "render_cache.h"
#include "profile.h"
#include "samp_text.h"

#include "performance_mode.h"

#include <windows.h>
#include <d3d9.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace samp
{
namespace
{
constexpr unsigned kMaximumText = 256;
constexpr unsigned kMaximumGlyphs = 256;
constexpr unsigned kCacheEntries = 8192;
constexpr std::size_t kCacheBudget = 8 * 1024 * 1024;

// D3DX is supplied by SA-MP. This is the D3DX9 Sprite COM interface;
// the game does not need an additional DirectX SDK runtime.
struct Sprite : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTransform(D3DMATRIX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetTransform(const D3DMATRIX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetWorldViewRH(const D3DMATRIX*, const D3DMATRIX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetWorldViewLH(const D3DMATRIX*, const D3DMATRIX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Begin(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE Draw(IDirect3DTexture9*, const RECT*, const D3DVECTOR*, const D3DVECTOR*,
                                           D3DCOLOR) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flush() = 0;
    virtual HRESULT STDMETHODCALLTYPE End() = 0;
    virtual HRESULT STDMETHODCALLTYPE OnLostDevice() = 0;
    virtual HRESULT STDMETHODCALLTYPE OnResetDevice() = 0;
};

using Font = IUnknown;
template <class Char>
using DrawTextMethod = int(WINAPI*)(Font*, Sprite*, const Char*, int, RECT*, DWORD, D3DCOLOR);
using FontEvent = HRESULT(WINAPI*)(Font*);
using FontRelease = ULONG(WINAPI*)(Font*);
using CreateFontMethod = HRESULT(WINAPI*)(IDirect3DDevice9*, INT, UINT, UINT, UINT, BOOL, DWORD, DWORD, DWORD, DWORD,
                                          LPCSTR, Font**);

struct Glyph
{
    IDirect3DTexture9* texture;
    RECT bounds;
    D3DVECTOR origin;
    D3DVECTOR position;
    bool hasOrigin;
};

class Capture final : public Sprite
{
  public:
    Capture(Sprite& sprite, D3DCOLOR color) noexcept : sprite_(sprite), color_(color) {}

    HRESULT STDMETHODCALLTYPE Draw(IDirect3DTexture9* texture, const RECT* rect, const D3DVECTOR* origin,
                                   const D3DVECTOR* position, D3DCOLOR color) override
    {
        const auto result = sprite_.Draw(texture, rect, origin, position, color);
        if (FAILED(result) || !texture || !rect || !position || color != color_ || count == glyphs.size())
            compatible = false;
        if (compatible)
            glyphs[count++] = {texture, *rect, origin ? *origin : D3DVECTOR{}, *position, origin != nullptr};
        return result;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        compatible = false;
        return sprite_.QueryInterface(id, result);
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++references_;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        return --references_;
    }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** result) override
    {
        compatible = false;
        return sprite_.GetDevice(result);
    }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DMATRIX* matrix) override
    {
        compatible = false;
        return sprite_.GetTransform(matrix);
    }
    HRESULT STDMETHODCALLTYPE SetTransform(const D3DMATRIX* matrix) override
    {
        compatible = false;
        return sprite_.SetTransform(matrix);
    }
    HRESULT STDMETHODCALLTYPE SetWorldViewRH(const D3DMATRIX* world, const D3DMATRIX* view) override
    {
        compatible = false;
        return sprite_.SetWorldViewRH(world, view);
    }
    HRESULT STDMETHODCALLTYPE SetWorldViewLH(const D3DMATRIX* world, const D3DMATRIX* view) override
    {
        compatible = false;
        return sprite_.SetWorldViewLH(world, view);
    }
    HRESULT STDMETHODCALLTYPE Begin(DWORD flags) override
    {
        compatible = false;
        return sprite_.Begin(flags);
    }
    HRESULT STDMETHODCALLTYPE Flush() override
    {
        compatible = false;
        return sprite_.Flush();
    }
    HRESULT STDMETHODCALLTYPE End() override
    {
        compatible = false;
        return sprite_.End();
    }
    HRESULT STDMETHODCALLTYPE OnLostDevice() override
    {
        compatible = false;
        return sprite_.OnLostDevice();
    }
    HRESULT STDMETHODCALLTYPE OnResetDevice() override
    {
        compatible = false;
        return sprite_.OnResetDevice();
    }

    std::array<Glyph, kMaximumGlyphs> glyphs;
    unsigned count = 0;
    bool compatible = true;

  private:
    Sprite& sprite_;
    D3DCOLOR color_;
    ULONG references_ = 1;
};

struct TextureRelease
{
    void operator()(IDirect3DTexture9* texture) const noexcept
    {
        texture->Release();
    }
};

using Texture = std::unique_ptr<IDirect3DTexture9, TextureRelease>;

struct Entry
{
    Font* font = nullptr;
    std::size_t hash{};
    std::string text;
    RECT keyRect{};
    RECT delta{};
    DWORD flags = 0;
    int length = 0;
    int result = 0;
    bool wide = false;
    std::vector<Glyph> glyphs;
    std::vector<Texture> textures;

    std::size_t Size() const noexcept
    {
        return text.capacity() + glyphs.capacity() * sizeof(Glyph) + textures.capacity() * sizeof(Texture);
    }
};

struct Cache
{
    std::array<Entry, kCacheEntries> entries;
    render_cache::TextBuckets<kCacheEntries> buckets;
    std::array<Font*, 64> fonts{};
    std::size_t bytes = 0;
    unsigned eviction = 0;

    void Clear(Entry& entry) noexcept
    {
        if (!entry.font)
            return;
        bytes -= entry.Size();
        entry = {};
    }

    void ClearFont(Font* font) noexcept
    {
        if (font)
        {
            const auto found = std::find(fonts.begin(), fonts.end(), font);
            if (found == fonts.end())
                return;
            *found = nullptr;
        }
        else
            fonts.fill(nullptr);
        for (auto& entry : entries)
            if (!font || entry.font == font)
                Clear(entry);
    }

    void Replace(Entry& slot, Entry&& result) noexcept
    {
        if (std::find(fonts.begin(), fonts.end(), result.font) == fonts.end())
        {
            const auto free = std::find(fonts.begin(), fonts.end(), nullptr);
            if (free == fonts.end())
                return;
            *free = result.font;
        }
        Clear(slot);
        const auto added = result.Size();
        while (bytes + added > kCacheBudget)
            Clear(entries[eviction++ % entries.size()]);
        bytes += added;
        slot = std::move(result);
    }
};

Cache* cache = nullptr;
SRWLOCK cacheLock = SRWLOCK_INIT;
thread_local bool insideHook = false;
std::atomic<bool> deferredClear{false};
DrawTextMethod<char> originalA = nullptr;
DrawTextMethod<wchar_t> originalW = nullptr;
FontRelease originalRelease = nullptr;
FontEvent originalLost = nullptr;
FontEvent originalReset = nullptr;

struct ModuleRange
{
    std::uintptr_t base = 0;
    std::size_t size = 0;
    bool Contains(const void* address) const noexcept
    {
        return reinterpret_cast<std::uintptr_t>(address) - base < size;
    }
};

ModuleRange sampImage;
ModuleRange d3dxImage;

ModuleRange RangeOf(HMODULE module) noexcept
{
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 4096)
        return {};
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        return {};
    return {base, nt->OptionalHeader.SizeOfImage};
}

struct CacheAccess
{
    CacheAccess() noexcept
    {
        insideHook = true;
    }
    ~CacheAccess()
    {
        insideHook = false;
        ReleaseSRWLockExclusive(&cacheLock);
    }
};

void Forget(Font* font) noexcept
{
    if (insideHook)
    {
        deferredClear.store(true, std::memory_order_relaxed);
        return;
    }
    AcquireSRWLockExclusive(&cacheLock);
    CacheAccess lock;
    cache->ClearFont(font);
}

ULONG WINAPI ReleaseFont(Font* font) noexcept
{
    const auto result = originalRelease(font);
    if (result == 0)
        Forget(font);
    return result;
}

HRESULT WINAPI LoseFont(Font* font) noexcept
{
    Forget(font);
    return originalLost(font);
}

HRESULT WINAPI ResetFont(Font* font) noexcept
{
    Forget(font);
    return originalReset(font);
}

bool StableRect(const RECT& rect) noexcept
{
    return rect.left >= -32768 && rect.top >= -32768 && rect.right <= 32768 && rect.bottom <= 32768 &&
           rect.right >= rect.left && rect.bottom >= rect.top;
}

template <class Char>
__declspec(noinline) int RecordGlyphs(DrawTextMethod<Char> native, Font* font, Sprite& sprite, const Char* text,
                                      int length, RECT* rect, DWORD flags, D3DCOLOR color, const RECT& before,
                                      Entry& entry) noexcept
{
    Capture capture(sprite, color);
    int result;
    {
        SAP_TIME(NativeText);
        result = native(font, &capture, text, length, rect, flags, color);
    }
    if (!capture.compatible || capture.count == 0 || result <= 0)
        return result;
    try
    {
        entry.glyphs.reserve(capture.count);
        for (unsigned i = 0; i < capture.count; ++i)
        {
            auto glyph = capture.glyphs[i];
            if (!std::isfinite(glyph.position.x) || !std::isfinite(glyph.position.y) ||
                std::fabs(glyph.position.x) > 65536.f || std::fabs(glyph.position.y) > 65536.f ||
                std::trunc(glyph.position.x * 2.f) != glyph.position.x * 2.f ||
                std::trunc(glyph.position.y * 2.f) != glyph.position.y * 2.f)
            {
                entry.glyphs.clear();
                return result;
            }
            glyph.position.x -= static_cast<float>(before.left);
            glyph.position.y -= static_cast<float>(before.top);
            bool retained = false;
            for (const auto& texture : entry.textures)
                retained |= texture.get() == glyph.texture;
            if (!retained)
            {
                glyph.texture->AddRef();
                Texture texture(glyph.texture);
                entry.textures.push_back(std::move(texture));
            }
            entry.glyphs.push_back(glyph);
        }
    }
    catch (const std::bad_alloc&)
    {
        entry.glyphs.clear();
    }
    return result;
}

template <class Char>
int CachedDraw(DrawTextMethod<Char> native, Font* font, Sprite* sprite, const Char* text, int length, RECT* rect,
               DWORD flags, D3DCOLOR color, const void* caller) noexcept
{
    SAP_TIME(Text);
    SAP_COUNT(TextCalls);
    SAP_TRACE_ADD(textDraws, 1);
    const auto original = [&] {
        SAP_TIME(NativeText);
        return native(font, sprite, text, length, rect, flags, color);
    };
    const bool measure = (flags & DT_CALCRECT) != 0;
    if (!performance::IsEnabled() || !features::Allowed(features::Text) || insideHook || !sampImage.Contains(caller) || !text || !rect ||
        (flags & DT_MODIFYSTRING) != 0 || !StableRect(*rect) || ((sprite == nullptr) != measure) ||
        (!measure && (color >> 24) == 0))
        return original();
    if (sprite && !d3dxImage.Contains((*reinterpret_cast<void* const* const*>(sprite))[9]))
        return original();

    unsigned count = 0;
    if (length == -1)
    {
        while (count <= kMaximumText && text[count] != 0)
            ++count;
    }
    else if (length > 0)
        count = static_cast<unsigned>(length);
    if (count == 0 || count > kMaximumText)
        return original();

    // Retain the exact input rectangle for size calculations. Only sprite
    // commands that the native font lays out relative to the rectangle move.
    const auto before = *rect;
    const RECT key = measure ? before : RECT{0, 0, before.right - before.left, before.bottom - before.top};
    const bool wide = sizeof(Char) != 1;
    const std::string_view bytes(reinterpret_cast<const char*>(text), count * sizeof(Char));
    std::size_t hash = std::hash<std::string_view>{}(bytes);
    const auto combine = [&hash](std::size_t value) { hash ^= value + 0x9E3779B9u + (hash << 6u) + (hash >> 2u); };
    combine(reinterpret_cast<std::uintptr_t>(font));
    combine(flags);
    combine(static_cast<std::size_t>(length));
    combine(wide);
    combine(static_cast<std::size_t>(key.left));
    combine(static_cast<std::size_t>(key.top));
    combine(static_cast<std::size_t>(key.right));
    combine(static_cast<std::size_t>(key.bottom));

    if (!TryAcquireSRWLockExclusive(&cacheLock))
        return original();
    CacheAccess lock;
    if (deferredClear.exchange(false, std::memory_order_relaxed))
        cache->ClearFont(nullptr);
    bool found{};
    const auto index = cache->buckets.Lookup(hash,
        [&](unsigned i) { return cache->entries[i].font != nullptr; },
        [&](unsigned i) {
            const auto& e = cache->entries[i];
            return e.hash == hash && e.font == font && e.flags == flags && e.length == length && e.wide == wide &&
                std::memcmp(&e.keyRect, &key, sizeof(RECT)) == 0 && std::string_view(e.text) == bytes;
        }, found);
    auto& hit = cache->entries[index];
    if (found)
    {
        SAP_COUNT(TextHits);
        SAP_TRACE_ADD(textReuses, 1);
        features::UsedOnce(features::Text);
        for (const auto& glyph : hit.glyphs)
        {
            auto position = glyph.position;
            position.x += static_cast<float>(before.left);
            position.y += static_cast<float>(before.top);
            if (FAILED(sprite->Draw(glyph.texture, &glyph.bounds, glyph.hasOrigin ? &glyph.origin : nullptr, &position,
                                    color)))
                return 0;
        }
        rect->left = before.left + hit.delta.left;
        rect->top = before.top + hit.delta.top;
        rect->right = before.right + hit.delta.right;
        rect->bottom = before.bottom + hit.delta.bottom;
        return hit.result;
    }

    // The native call still draws on cache misses. The proxy records the
    // resulting atlas rectangles without changing the application's sprite.
    Entry entry;
    const auto result =
        measure ? original() : RecordGlyphs(native, font, *sprite, text, length, rect, flags, color, before, entry);
    if (result <= 0 || (!measure && entry.glyphs.empty()) || !StableRect(*rect))
        return result;
    try
    {
        entry.text.assign(bytes.data(), bytes.size());
        entry.hash = hash;
        entry.font = font;
        entry.keyRect = key;
        entry.delta = {rect->left - before.left, rect->top - before.top, rect->right - before.right,
                       rect->bottom - before.bottom};
        entry.flags = flags;
        entry.length = length;
        entry.wide = wide;
        entry.result = result;
        cache->Replace(hit, std::move(entry));
    }
    catch (const std::bad_alloc&)
    {
    }
    return result;
}

int WINAPI DrawCachedA(Font* font, Sprite* sprite, const char* text, int length, RECT* rect, DWORD flags,
                       D3DCOLOR color) noexcept
{
    return CachedDraw(originalA, font, sprite, text, length, rect, flags, color, _ReturnAddress());
}

int WINAPI DrawCachedW(Font* font, Sprite* sprite, const wchar_t* text, int length, RECT* rect, DWORD flags,
                       D3DCOLOR color) noexcept
{
    return CachedDraw(originalW, font, sprite, text, length, rect, flags, color, _ReturnAddress());
}
} // namespace

void InstallTextCache() noexcept
{
    static bool installed = false;
    static unsigned retry = 0;
    if (installed || (retry++ & 63) != 0)
        return;
    const auto client = GetModuleHandleW(L"samp.dll");
    const auto runtime = GetModuleHandleW(L"d3dx9_25.dll");
    if (!client || !runtime)
        return;
    auto* device = *reinterpret_cast<IDirect3DDevice9* const*>(0xC97C28);
    const auto create = reinterpret_cast<CreateFontMethod>(GetProcAddress(runtime, "D3DXCreateFontA"));
    if (!device || !create)
        return;

    Font* sample = nullptr;
    if (FAILED(create(device, 12, 0, FW_NORMAL, 1, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                      DEFAULT_PITCH, "Tahoma", &sample)) ||
        !sample)
        return;
    auto** table = *reinterpret_cast<void***>(sample);
    sample->Release();
    d3dxImage = RangeOf(runtime);
    sampImage = RangeOf(client);
    for (const auto slot : {2u, 14u, 15u, 16u, 17u})
        if (!d3dxImage.Contains(table[slot]))
            return;
    if (!sampImage.size)
        return;

    auto memory = std::unique_ptr<Cache>(new (std::nothrow) Cache);
    DWORD protection = 0;
    if (!memory || !VirtualProtect(table + 2, 16 * sizeof(void*), PAGE_READWRITE, &protection))
        return;

    originalRelease = reinterpret_cast<FontRelease>(table[2]);
    originalA = reinterpret_cast<DrawTextMethod<char>>(table[14]);
    originalW = reinterpret_cast<DrawTextMethod<wchar_t>>(table[15]);
    originalLost = reinterpret_cast<FontEvent>(table[16]);
    originalReset = reinterpret_cast<FontEvent>(table[17]);
    cache = memory.release();
    InterlockedExchangePointer(table + 2, reinterpret_cast<void*>(&ReleaseFont));
    InterlockedExchangePointer(table + 16, reinterpret_cast<void*>(&LoseFont));
    InterlockedExchangePointer(table + 17, reinterpret_cast<void*>(&ResetFont));
    InterlockedExchangePointer(table + 14, reinterpret_cast<void*>(&DrawCachedA));
    InterlockedExchangePointer(table + 15, reinterpret_cast<void*>(&DrawCachedW));
    DWORD unused = 0;
    VirtualProtect(table + 2, 16 * sizeof(void*), protection, &unused);
    installed = true;
    features::Set(features::Text);
}
} // namespace samp
