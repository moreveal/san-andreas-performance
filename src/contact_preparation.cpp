#include "features.h"
#include "collision.h"
#include "performance_mode.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace collision
{
namespace
{
using performance::enabled;

const unsigned kNativePrepare = 0x416C6D;
const unsigned kNativeEvaluate = 0x416DD9;
constexpr std::uintptr_t kRecordSite = 0x416DD3;
constexpr unsigned kEntryCount = 8192;

std::array<std::byte, 0x8CF> contactCode{};
std::array<std::byte, 0x46> vertexDecoder{};
std::array<std::byte, 0x5B> crossProduct{};
bool installed = false;
std::atomic<bool> compatible{false};

struct Vertex
{
    std::int16_t x, y, z;
};

struct Input
{
    Vertex vertices[3];
    std::uint16_t x87Control;
    std::uint32_t normal[3];
};

static_assert(sizeof(Input) == 32 && offsetof(Input, x87Control) == 18);

// Live stack slots where the native preparation leaves the triangle data.
// The dynamic sphere, plane distance and best contact stay in native code.
constexpr unsigned kPreparedOffsets[]{
    0x10, 0x14, 0x38,                                     // Edge length and third vertex in triangle space.
    0x28, 0x2C, 0x30, 0x3C, 0x40, 0x44, 0x48, 0x4C, 0x50, // Expanded vertices.
    0x68, 0x6C, 0x70, 0x9C, 0xA0, 0xA4,                   // Basis vectors.
    0x88, 0x90, 0x98, 0xB4, 0xA8, 0xAC                    // Edge vectors used to return the closest point.
};

struct PreparedContact
{
    Input input;
    std::array<std::uint32_t, std::size(kPreparedOffsets)> values;
    bool ready;
};

using Cache = std::array<PreparedContact, kEntryCount>;
thread_local std::unique_ptr<Cache> cache;
thread_local bool allocationAttempted = false;
thread_local PreparedContact* pending = nullptr;
thread_local void* pendingFrame = nullptr;

template <class T>
T& Frame(void* stack, unsigned offset) noexcept
{
    return *reinterpret_cast<T*>(static_cast<std::byte*>(stack) + offset);
}

template <std::size_t... I>
void Restore(void* stack, const PreparedContact& entry, std::index_sequence<I...>) noexcept
{
    ((Frame<std::uint32_t>(stack, kPreparedOffsets[I]) = entry.values[I]), ...);
}

template <std::size_t... I>
void Capture(const void* stack, PreparedContact& entry, std::index_sequence<I...>) noexcept
{
    const auto* bytes = static_cast<const std::byte*>(stack);
    ((std::memcpy(&entry.values[I], bytes + kPreparedOffsets[I], sizeof(std::uint32_t))), ...);
}

bool NativeHelpersIntact() noexcept
{
    const auto* record = reinterpret_cast<const std::uint8_t*>(kRecordSite);
    std::uint32_t displacement;
    std::memcpy(&displacement, record + 1, sizeof(displacement));
    return compatible.load(std::memory_order_relaxed) && record[0] == 0xE9 &&
           kRecordSite + 5 + displacement == reinterpret_cast<std::uintptr_t>(&RememberPreparedContact) &&
           *reinterpret_cast<const std::uint32_t*>(0x858B88) == 0x3C000000 && // Compressed vertex scale.
           *reinterpret_cast<const std::uint32_t*>(0x858624) == 0x3F800000 && // Reciprocal numerator.
           std::memcmp(reinterpret_cast<const void*>(0x411590), "\x8B\x44\x24\x08\x0F\xBF\x08\x89", 8) == 0 &&
           std::memcmp(reinterpret_cast<const void*>(0x59C730), "\x83\xEC\x0C\x8B\x4C\x24\x18\x8B", 8) == 0;
}

bool __fastcall LoadPrepared(void* stack) noexcept
{
    pending = nullptr;
    if (!NativeHelpersIntact())
        return false;

    Input input;
    __asm { fnstcw word ptr [input + 18] }
    if ((input.x87Control & 0x3F) != 0x3F) return false;

    if (!allocationAttempted)
    {
        allocationAttempted = true;
        cache.reset(new (std::nothrow) Cache{});
    }
    if (!cache)
        return false;

    const auto* vertices = Frame<const Vertex*>(stack, 0x150);
    const auto* triangle = Frame<const std::uint16_t*>(stack, 0x154);
    for (unsigned i = 0; i < 3; ++i)
        input.vertices[i] = vertices[triangle[i]];
    std::memcpy(input.normal, &Frame<std::uint32_t>(stack, 0x78), sizeof(input.normal));

    // An address selects a slot. Only the input bytes can make it a hit,
    // including after a model is edited or reloaded at the same address.
    const auto address = reinterpret_cast<std::uintptr_t>(triangle) >> 3;
    const auto hash = (address ^ (address >> 13)) * 2654435761u;
    auto& entry = (*cache)[hash >> 19];
    if (!entry.ready || std::memcmp(&entry.input, &input, sizeof(input)) != 0)
    {
        entry.input = input;
        entry.ready = false;
        pending = &entry;
        pendingFrame = stack;
        return false;
    }

    features::UsedOnce(features::Contacts);
    Restore(stack, entry, std::make_index_sequence<std::size(kPreparedOffsets)>{});
    return true;
}

void __fastcall SavePrepared(void* stack) noexcept
{
    if (!pending || pendingFrame != stack)
        return;
    auto& entry = *pending;
    pending = nullptr;
    const auto length = Frame<std::uint32_t>(stack, kPreparedOffsets[0]);
    if (length == 0 || length >= 0x7F800000)
        return;
    Capture(stack, entry, std::make_index_sequence<std::size(kPreparedOffsets)>{});
    entry.ready = true;
}
} // namespace

void InitializeContactPreparation() noexcept
{
    std::memcpy(contactCode.data(), reinterpret_cast<const void*>(0x416BA0), contactCode.size());
    std::memcpy(vertexDecoder.data(), reinterpret_cast<const void*>(0x411590), vertexDecoder.size());
    std::memcpy(crossProduct.data(), reinterpret_cast<const void*>(0x59C730), crossProduct.size());
    installed = true;
    compatible.store(true, std::memory_order_relaxed);
}

void ValidateContactPreparation() noexcept
{
    if (!installed)
        return;
    // Other ASIs can patch the collision code after we load. Check the complete
    // routines at the shared frame entry, outside the contact loop.
    compatible.store(
        std::memcmp(contactCode.data(), reinterpret_cast<const void*>(0x416BA0), contactCode.size()) == 0 &&
            std::memcmp(vertexDecoder.data(), reinterpret_cast<const void*>(0x411590), vertexDecoder.size()) == 0 &&
            std::memcmp(crossProduct.data(), reinterpret_cast<const void*>(0x59C730), crossProduct.size()) == 0,
        std::memory_order_relaxed);
}

__declspec(naked) void LookupPreparedContact()
{
    __asm {
        cmp dword ptr [enabled], 0
        je stock
        mov ecx, esp
        call LoadPrepared
        test al, al
        jz stock
        mov ebp, [esp+154h]
        xor ecx, ecx
        xor dl, dl
        xor bl, bl
        fld dword ptr [esi]
        fsub dword ptr [esp+3Ch]
        jmp dword ptr [kNativeEvaluate]
    stock:
        mov ebp, [esp+154h]
        jmp dword ptr [kNativePrepare]
    }
}

__declspec(naked) void RememberPreparedContact()
{
    __asm {
        cmp dword ptr [enabled], 0
        je resume
        mov ecx, esp
        call SavePrepared
        xor ecx, ecx
        xor dl, dl
        xor bl, bl
    resume:
        fld dword ptr [esi]
        fsub dword ptr [esp+3Ch]
        jmp dword ptr [kNativeEvaluate]
    }
}
} // namespace collision
