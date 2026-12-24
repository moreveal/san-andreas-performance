#pragma once

#include <windows.h>
#include <d3d9.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace world_packets
{
namespace device_route
{
constexpr unsigned kDeviceMethods = 119;
constexpr unsigned kThunkBytes = 19;
static_assert(sizeof(void*) == 4, "Direct3D device relays use x86 instructions");

inline const void* CheckedRegion(const MEMORY_BASIC_INFORMATION& info, const void* address, std::size_t bytes,
                                 bool executable) noexcept
{
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return nullptr;
    const auto offset = reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    const auto protection = info.Protect & 0xff;
    const bool readableCode =
        protection == PAGE_EXECUTE_READ || protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    if (offset >= info.RegionSize || bytes > info.RegionSize - offset ||
        (!readableCode && (executable || protection == PAGE_EXECUTE)))
        return nullptr;
    return info.AllocationBase;
}

inline const void* Region(const void* address, std::size_t bytes, bool executable = false) noexcept
{
    MEMORY_BASIC_INFORMATION info{};
    if (!address || VirtualQuery(address, &info, sizeof(info)) != sizeof(info))
        return nullptr;
    return CheckedRegion(info, address, bytes, executable);
}

// Amortize VirtualQuery calls within one synchronous integrity check.
class Regions
{
  public:
    const void* Find(const void* address, std::size_t bytes, bool executable = false) noexcept
    {
        if (!address)
            return nullptr;
        for (unsigned i = 0; i < count_; ++i)
        {
            const auto& info = entries_[i];
            if (reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(info.BaseAddress) <
                info.RegionSize)
                return CheckedRegion(info, address, bytes, executable);
        }
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info))
            return nullptr;
        if (count_ < entries_.size())
            entries_[count_++] = info;
        return CheckedRegion(info, address, bytes, executable);
    }

  private:
    std::array<MEMORY_BASIC_INFORMATION, 24> entries_;
    unsigned count_ = 0;
};

inline void** Methods(IDirect3DDevice9* device, Regions* regions = nullptr) noexcept
{
    const auto read = [regions](const void* address, std::size_t bytes) {
        return regions ? regions->Find(address, bytes) : Region(address, bytes);
    };
    if (!read(device, sizeof(void*)))
        return nullptr;
    auto** table = *reinterpret_cast<void***>(device);
    return read(table, kDeviceMethods * sizeof(void*)) ? table : nullptr;
}

// A mutable runtime table can be repopulated between passes. Only accept
// an exact return to the dispatch we originally observed, never a partial
// rewrite or a foreign handler. Leave read-only tables untouched.
template <class Hooks>
bool OriginalDispatch(void** table, const Hooks& hooks, const std::array<void*, kDeviceMethods>& original) noexcept
{
    MEMORY_BASIC_INFORMATION info{};
    if (!table || VirtualQuery(table, &info, sizeof(info)) != sizeof(info) ||
        (info.Protect != PAGE_READWRITE && info.Protect != PAGE_EXECUTE_READWRITE) ||
        !CheckedRegion(info, table, kDeviceMethods * sizeof(void*), false))
        return false;
    for (const auto& hook : hooks)
        if (!original[hook.index] || table[hook.index] != original[hook.index])
            return false;
    return true;
}

// These getters run through the existing chain. They may live in separate
// modules. Only the command slots we actually intercept require common ownership.
inline bool ReplayGettersValid(void** table, Regions& regions) noexcept
{
    if (!table || !regions.Find(table, kDeviceMethods * sizeof(void*)))
        return false;
    for (unsigned slot : {7u, 58u}) // GetDeviceCaps, GetRenderState
        if (!regions.Find(table[slot], 1, true))
            return false;
    return true;
}

inline bool SupportsReplayDevice(IDirect3DDevice9* device, Regions& regions, D3DCAPS9& caps) noexcept
{
    if (!ReplayGettersValid(Methods(device, &regions), regions))
        return false;
    // Creation flags describe the request. Verify the live getter through
    // the chain and keep the per-draw and per-pass state checks.
    DWORD fill = 0;
    return SUCCEEDED(device->GetDeviceCaps(&caps)) && caps.MaxStreams && caps.MaxPrimitiveCount &&
           (caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) &&
           SUCCEEDED(device->GetRenderState(D3DRS_FILLMODE, &fill)) && fill >= D3DFILL_POINT && fill <= D3DFILL_SOLID;
}

bool KnownObjectRenderReplacement(std::uintptr_t address, Regions& regions) noexcept;

bool KnownDetachedPartRender(std::uintptr_t address, Regions& regions) noexcept;

bool KnownMappingRender(std::uintptr_t address, Regions& regions) noexcept;

bool BackendTableIntact(IDirect3DDevice9* device, void** table, Regions& regions) noexcept;

// A transparent x86 COM thunk reads the real device, replaces this and tail-calls the same slot.
// Accept either a direct vtable jump or a mov+jmp through eax/edx. Match the whole thunk.
inline unsigned ForwardingLength(const unsigned char* code, IDirect3DDevice9** target, unsigned slot) noexcept
{
    constexpr unsigned char prefix[]{0x8b, 0x08, 0x89, 0x44, 0x24, 0x04};
    const auto offset = slot * sizeof(void*);
    if (code[0] != 0xa1 || std::memcmp(code + 1, &target, sizeof(target)) ||
        std::memcmp(code + 5, prefix, sizeof(prefix)))
        return 0;

    const auto opcode = code[11], operand = code[12];
    const auto mod = operand & 0xc0;
    const auto reg = (operand >> 3) & 7;
    if ((operand & 7) != 1 || mod == 0xc0)
        return 0;
    unsigned end = 13;
    if (mod == 0x40)
    {
        if (offset >= 128 || code[end++] != offset)
            return 0;
    }
    else if (mod == 0x80)
    {
        if (std::memcmp(code + end, &offset, sizeof(offset)))
            return 0;
        end += sizeof(offset);
    }
    else if (offset)
        return 0;
    if (opcode == 0xff && reg == 4)
        return end;
    if (opcode == 0x8b && (reg == 0 || reg == 2) && code[end] == 0xff && code[end + 1] == 0xe0 + reg)
        return end + 2;
    return 0;
}

struct Relay
{
    IDirect3DDevice9** target = nullptr;
    void** table = nullptr;
    const unsigned char* first = nullptr;
    std::size_t length = 0;
    const void* image = nullptr;

    bool Intact(void** current, Regions& regions) const noexcept
    {
        if (current != table || regions.Find(first, length, true) != image ||
            regions.Find(target, sizeof(*target)) != image)
            return false;
        const auto firstAddress = reinterpret_cast<std::uintptr_t>(first);
        for (unsigned slot = 0; slot < kDeviceMethods; ++slot)
        {
            const auto* code = static_cast<const unsigned char*>(table[slot]);
            const auto offset = reinterpret_cast<std::uintptr_t>(code) - firstAddress;
            if (offset > length - kThunkBytes || !ForwardingLength(code, target, slot))
                return false;
        }
        return true;
    }
};

// Keep every proxy in the game's call path. Only record the final D3D9 calls after forwarding.
struct ProxyContract;

class Route
{
  public:
    IDirect3DDevice9* Resolve(IDirect3DDevice9* device) noexcept;
    bool Intact(IDirect3DDevice9* device, IDirect3DDevice9* backend, Regions& regions) const noexcept;
    bool CallbacksIdle() const noexcept;
    bool CallbacksIdle(Regions& regions) const noexcept;

  private:
    struct Step
    {
        Relay relay;
        const ProxyContract* contract = nullptr;
        std::unique_ptr<unsigned char[]> snapshot;
        std::array<void*, kDeviceMethods> tableSnapshot{};

        bool Capture(Relay candidate, const ProxyContract& spec) noexcept;
        bool Intact(void** table, Regions& regions) const noexcept;
    };

    std::array<Step, 6> relays_{};
    IDirect3DDevice9* first_ = nullptr;
    unsigned count_ = 0;
};
} // namespace device_route
} // namespace world_packets
