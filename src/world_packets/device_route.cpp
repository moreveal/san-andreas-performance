#include "device_route.h"
#include "../samp_objects.h"

#include <algorithm>
#include <new>
#include <psapi.h>
#include <utility>

namespace world_packets::device_route
{
struct CodeRange
{
    unsigned offset;
    unsigned size;
};

struct ProxyContract
{
    unsigned imageSize;
    unsigned table;
    unsigned target;
    unsigned callbacks;
    std::uint64_t fingerprint;
    std::array<CodeRange, 3> code;
    std::array<unsigned, 2> presentationDetours{};
};

namespace
{
// These wrappers have state bookkeeping outside the native device. The game
// still calls those methods. We intercept commands only after they reach the verified device.
constexpr ProxyContract contracts[]{
    // SAMPGraphicRestore, outer device and the device it exposes to SA-MP.
    {0x15000, 0xebcc, 0x11b2c, 0, 0x76c9ccef0bd83de7ull, {{{0x1d70, 0xd30}}}, {0x1d70, 0x1e80}},
    {0x15000, 0xe9ec, 0x11b8c, 0, 0xbcaf5cadf2fbb580ull, {{{0x1030, 0xd40}}}},
    // SA-MP 0.3.7 R3. Includes texture substitution and its two state helpers.
    {0x27e000, 0xed8c8, 0x26e888, 0, 0xe8db5cdb7c8ba1d5ull, {{{0x73dd0, 0xe60}, {0xa3d60, 0x26}, {0xc46a0, 0x1b}}}},
    // SAMPFUNCS with an empty D3D9 callback registry, and MoonLoader.
    {0x1e0000, 0xd22a4, 0x1151cc, 0x1137ec, 0x27d1c8c53c0734b9ull, {{{0x332e7, 0x4b89}}}},
    {0x206000, 0x1885d0, 0x1d5e18, 0, 0xd83ea2724baf3422ull, {{{0x36d0, 0xfb0}}}, {0x4010, 0x4120}},
    {0x208000, 0x1895b8, 0x1d7e18, 0, 0x07715ba43339386cull, {{{0x36f0, 0xfd0}}}, {0x4030}}};
constexpr std::uint64_t kHashStart = 14695981039346656037ull;

std::uint64_t Hash(std::uint64_t h, const void* data, std::size_t size) noexcept
{
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i)
        h = (h ^ bytes[i]) * 1099511628211ull;
    return h;
}

std::uint64_t TableHash(void** table, const void* image) noexcept
{
    auto hash = kHashStart;
    for (unsigned i = 0; i < kDeviceMethods; ++i)
    {
        const auto rva = reinterpret_cast<std::uintptr_t>(table[i]) - reinterpret_cast<std::uintptr_t>(image);
        hash = Hash(hash, &rva, sizeof(rva));
    }
    return hash;
}

const IMAGE_NT_HEADERS32* ImageHeaders(const unsigned char* image) noexcept
{
    if (Region(image, sizeof(IMAGE_DOS_HEADER)) != image)
        return nullptr;
    const auto& dos = *reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > 4096)
        return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + dos.e_lfanew);
    if (Region(nt, sizeof(*nt)) != image || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_BASERELOC)
        return nullptr;
    return nt;
}

bool Unrelocate(const unsigned char* image, const IMAGE_OPTIONAL_HEADER32& pe, CodeRange range,
                unsigned char* code) noexcept
{
    // All fingerprinted x86 modules were linked at this address. Windows can
    // update ImageBase in the loaded header when it applies ASLR.
    constexpr std::uintptr_t preferredBase = 0x10000000;
    const auto delta = reinterpret_cast<std::uintptr_t>(image) - preferredBase;
    if (!delta)
        return true;
    const auto& directory = pe.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (!directory.Size || directory.VirtualAddress >= pe.SizeOfImage ||
        directory.Size > pe.SizeOfImage - directory.VirtualAddress)
        return false;
    const auto* relocs = image + directory.VirtualAddress;
    if (Region(relocs, directory.Size) != image)
        return false;
    unsigned left = directory.Size;
    while (left)
    {
        IMAGE_BASE_RELOCATION block{};
        if (left < sizeof(block))
            return false;
        std::memcpy(&block, relocs, sizeof(block));
        if (block.SizeOfBlock < sizeof(block) || block.SizeOfBlock > left || (block.SizeOfBlock & 1))
            return false;
        auto offset = sizeof(block);
        for (; offset < block.SizeOfBlock; offset += 2)
        {
            std::uint16_t fixup = 0;
            std::memcpy(&fixup, relocs + offset, sizeof(fixup));
            const auto site = (block.VirtualAddress + (fixup & 0xfff)) - range.offset;
            if ((fixup >> 12) != IMAGE_REL_BASED_HIGHLOW || site >= range.size)
                continue;
            if (site > range.size - sizeof(std::uint32_t))
                return false;
            std::uint32_t word = 0;
            std::memcpy(&word, code + site, sizeof(word));
            word -= delta;
            std::memcpy(code + site, &word, sizeof(word));
        }
        left -= block.SizeOfBlock;
        relocs += block.SizeOfBlock;
    }
    return true;
}
} // namespace

namespace
{
template <std::size_t Size>
struct ImageSeal
{
    const unsigned char* image = nullptr;
    std::array<unsigned char, Size> snapshot;
    bool recognized = false;
};

template <std::size_t Size, std::size_t Count>
const unsigned char* KnownImagePath(std::uintptr_t address, unsigned imageSize, unsigned entry,
                                    const CodeRange (&ranges)[Count], std::uint64_t fingerprint, ImageSeal<Size>& seal,
                                    Regions& regions) noexcept
{
    const auto* code = reinterpret_cast<const unsigned char*>(address);
    const auto* image = static_cast<const unsigned char*>(regions.Find(code, 1, true));
    if (!image || address - reinterpret_cast<std::uintptr_t>(image) != entry)
        return nullptr;
    if (image != seal.image)
    {
        seal.image = image;
        seal.recognized = false;
        const auto* nt = ImageHeaders(image);
        if (!nt || nt->OptionalHeader.SizeOfImage != imageSize)
            return nullptr;
        std::array<unsigned char, Size> canonical;
        auto hash = kHashStart;
        unsigned offset = 0;
        for (const auto range : ranges)
        {
            if (range.size > Size - offset || regions.Find(image + range.offset, range.size, true) != image)
                return nullptr;
            std::memcpy(canonical.data(), image + range.offset, range.size);
            if (!Unrelocate(image, nt->OptionalHeader, range, canonical.data()))
                return nullptr;
            hash = Hash(hash, canonical.data(), range.size);
            offset += range.size;
        }
        if (hash != fingerprint)
            return nullptr;
        offset = 0;
        for (const auto range : ranges)
        {
            std::memcpy(seal.snapshot.data() + offset, image + range.offset, range.size);
            offset += range.size;
        }
        seal.recognized = true;
        return image;
    }
    if (!seal.recognized)
        return nullptr;
    unsigned offset = 0;
    for (const auto range : ranges)
    {
        if (regions.Find(image + range.offset, range.size, true) != image ||
            std::memcmp(image + range.offset, seal.snapshot.data() + offset, range.size))
            return nullptr;
        offset += range.size;
    }
    return image;
}
} // namespace

bool KnownMappingRender(std::uintptr_t address, Regions& regions) noexcept
{
    // R3 keeps material setup, replacement, restoration and object lookup in the live call path.
    constexpr unsigned entry = 0xA3E60;
    static constexpr CodeRange ranges[] = {
        {entry, 0xFA},   {0xA95A0, 0xAF}, {0xA7FB0, 0x43D}, {0xA87B0, 0x81},
        {0x12680, 0x3F}, {0x137F6, 0xC8}, {0x9F350, 0xC},   {0xB0C30, 0x36},
    };
    static ImageSeal<2048> seal;
    const auto* image = KnownImagePath(address, 0x27E000, entry, ranges, 0xF4FA0C906D98222Bull, seal, regions);
    if (!image)
        return false;
    const auto* lookup = image + samp_objects::kAttachmentLookup;
    return regions.Find(lookup, samp_objects::kAttachmentPrologueSize, true) == image &&
           samp_objects::AttachmentLookupIntact(reinterpret_cast<std::uintptr_t>(lookup));
}

bool KnownDetachedPartRender(std::uintptr_t address, Regions& regions) noexcept
{
    // SilentPatch 34.1 wraps the final call to CEntity::Render.
    constexpr unsigned entry = 0x8B20;
    constexpr CodeRange ranges[] = {{entry, 0x19F}, {0x68F0, 0x15}};
    static ImageSeal<0x1B4> seal;
    const auto* image = KnownImagePath(address, 0x71000, entry, ranges, 0xAD56D476AECDD26Bull, seal, regions);
    if (!image || regions.Find(image + 0x69698, 4) != image || regions.Find(image + 0x697EC, 4) != image ||
        regions.Find(image + 0x68930, 4) != image)
        return false;
    return *reinterpret_cast<const std::uintptr_t*>(image + 0x69698) == 0x534310 &&
           *reinterpret_cast<const std::uintptr_t*>(image + 0x697EC) == 0xC97B24 &&
           *reinterpret_cast<const unsigned char* const*>(image + 0x68930) == image + 0x68F0;
}

bool KnownObjectRenderReplacement(std::uintptr_t address, Regions& regions) noexcept
{
    // SilentPatch 33.2 installs a replacement at the beginning of CObject::Render.
    constexpr unsigned entry = 0x8710;
    constexpr CodeRange ranges[] = {{entry, 0x08}, {0x7220, 0x255}, {0x7750, 0x10}, {0x5D80, 0x15}};
    static ImageSeal<0x282> seal;
    const auto* image = KnownImagePath(address, 0x54000, entry, ranges, 0x967465D2ACCE4222ull, seal, regions);
    return image && regions.Find(image + 0x4D894, 4) == image &&
           *reinterpret_cast<const unsigned char* const*>(image + 0x4D894) == image + 0x5D80;
}

bool Route::Step::Capture(Relay candidate, const ProxyContract& spec) noexcept
{
    const auto* image = static_cast<const unsigned char*>(candidate.image);
    const auto* nt = ImageHeaders(image);
    if (!nt || nt->OptionalHeader.SizeOfImage != spec.imageSize)
        return false;
    const auto hashTable = TableHash(candidate.table, image);
    auto hash = hashTable;
    std::array<unsigned char, 0x5000> canonical;
    unsigned bytes = 0;
    for (const auto range : spec.code)
    {
        if (!range.size)
            break;
        if (range.size > canonical.size() || Region(image + range.offset, range.size, true) != image)
            return false;
        std::memcpy(canonical.data(), image + range.offset, range.size);
        if (!Unrelocate(image, nt->OptionalHeader, range, canonical.data()))
            return false;
        // Reset and Present enter the driver outside an opaque world range.
        for (const auto detour : spec.presentationDetours)
            if (detour - range.offset <= range.size - 5)
                std::memset(canonical.data() + detour - range.offset, 0, 5);
        hash = Hash(hash, canonical.data(), range.size);
        bytes += range.size;
    }
    if (hash != spec.fingerprint)
        return false;
    auto copy = std::unique_ptr<unsigned char[]>(new (std::nothrow) unsigned char[bytes]);
    if (!copy)
        return false;
    unsigned position = 0;
    for (const auto range : spec.code)
    {
        if (!range.size)
            break;
        std::memcpy(copy.get() + position, image + range.offset, range.size);
        position += range.size;
    }
    relay = candidate;
    std::copy_n(candidate.table, kDeviceMethods, tableSnapshot.begin());
    snapshot = std::move(copy);
    contract = &spec;
    return true;
}

bool Route::Step::Intact(void** table, Regions& regions) const noexcept
{
    if (!contract)
        return relay.Intact(table, regions);
    const auto* image = static_cast<const unsigned char*>(relay.image);
    if (table != relay.table || regions.Find(relay.target, sizeof(*relay.target)) != image ||
        std::memcmp(table, tableSnapshot.data(), kDeviceMethods * sizeof(void*)))
        return false;
    unsigned position = 0;
    for (const auto range : contract->code)
    {
        if (!range.size)
            break;
        const auto* code = image + range.offset;
        if (regions.Find(code, range.size, true) != image || std::memcmp(code, snapshot.get() + position, range.size))
            return false;
        position += range.size;
    }
    return true;
}

IDirect3DDevice9* Route::Resolve(IDirect3DDevice9* device) noexcept
{
    for (unsigned i = 0; i < count_; ++i)
        relays_[i] = {};
    count_ = 0;
    first_ = device;
    Regions regions;
    for (auto** table = Methods(device, &regions); table; table = Methods(device, &regions))
    {
        const auto* image = static_cast<const unsigned char*>(regions.Find(table, kDeviceMethods * sizeof(void*)));
        if (!image)
            return nullptr;
        const auto rva = reinterpret_cast<std::uintptr_t>(table) - reinterpret_cast<std::uintptr_t>(image);
        const auto known =
            std::find_if(std::begin(contracts), std::end(contracts), [rva](auto& spec) { return spec.table == rva; });
        if (known != std::end(contracts))
        {
            Relay candidate{reinterpret_cast<IDirect3DDevice9**>(const_cast<unsigned char*>(image + known->target)),
                            table, nullptr, 0, image};
            if (count_ == relays_.size() || regions.Find(candidate.target, sizeof(*candidate.target)) != image ||
                !relays_[count_].Capture(candidate, *known))
                return nullptr;
            ++count_;
            device = *candidate.target;
            continue;
        }

        const auto* query = static_cast<const unsigned char*>(table[0]);
        IDirect3DDevice9** target = nullptr;
        if (regions.Find(query, kThunkBytes, true) == image && query[0] == 0xa1)
            std::memcpy(&target, query + 1, sizeof(target));
        if (!target || !ForwardingLength(query, target, 0))
            return device;
        if (count_ == relays_.size() || regions.Find(target, sizeof(*target)) != image)
            return nullptr;

        // Check all slots, including methods the recorder never intercepts.
        auto first = reinterpret_cast<std::uintptr_t>(query), last = first;
        for (unsigned slot = 1; slot < kDeviceMethods; ++slot)
        {
            const auto address = reinterpret_cast<std::uintptr_t>(table[slot]);
            first = std::min(first, address);
            last = std::max(last, address);
        }
        if (last - first > 65536)
            return nullptr;
        const Relay relay{target, table, reinterpret_cast<const unsigned char*>(first), last - first + kThunkBytes,
                          image};
        if (!relay.Intact(table, regions))
            return nullptr;
        relays_[count_++].relay = relay;
        device = *target;
    }
    return nullptr;
}

bool BackendTableIntact(IDirect3DDevice9* device, void** table, Regions& regions) noexcept
{
    using QueryPages = BOOL(WINAPI*)(HANDLE, PVOID, DWORD);
    static const auto query =
        reinterpret_cast<QueryPages>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32QueryWorkingSetEx"));
    auto* object = reinterpret_cast<std::byte*>(device);
    auto* slots = reinterpret_cast<std::byte*>(table);
    // The backend and table identities are already known. A page probe
    // avoids walking a potentially large allocation on every render pass.
    PSAPI_WORKING_SET_EX_INFORMATION pages[]{
        {object, {}}, {object + sizeof(void*) - 1, {}}, {slots, {}}, {slots + kDeviceMethods * sizeof(void*) - 1, {}}};
    const auto readable = [](const auto& page) noexcept {
        const auto& attributes = page.VirtualAttributes;
        if (!attributes.Valid || attributes.Bad)
            return false;
        const auto protection = attributes.Win32Protection;
        return !(protection & (PAGE_GUARD | PAGE_NOACCESS)) &&
               (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                              PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
    };
    if (query && query(GetCurrentProcess(), pages, sizeof(pages)) &&
        std::all_of(std::begin(pages), std::end(pages), readable))
        return *reinterpret_cast<void***>(device) == table;
    return Methods(device, &regions) == table;
}

bool Route::Intact(IDirect3DDevice9* device, IDirect3DDevice9* backend, Regions& regions) const noexcept
{
    if (device != first_)
        return false;
    for (unsigned i = 0; i < count_; ++i)
    {
        const auto& step = relays_[i];
        if (!step.Intact(Methods(device, &regions), regions))
            return false;
        device = *step.relay.target;
    }
    return device == backend;
}

bool Route::CallbacksIdle() const noexcept
{
    Regions regions;
    return CallbacksIdle(regions);
}

bool Route::CallbacksIdle(Regions& regions) const noexcept
{
    struct Registry
    {
        const void* const* sentinel;
        unsigned count;
    };
    for (unsigned i = 0; i < count_; ++i)
    {
        const auto& step = relays_[i];
        if (!step.contract || !step.contract->callbacks)
            continue;
        const auto* image = static_cast<const unsigned char*>(step.relay.image);
        const auto* slot = reinterpret_cast<const Registry* const*>(image + step.contract->callbacks);
        if (regions.Find(slot, sizeof(*slot)) != image)
            return false;
        const auto* registry = *slot;
        if (!regions.Find(registry, sizeof(*registry)) || registry->count)
            return false;
        const auto* head = registry->sentinel;
        if (!regions.Find(head, 3 * sizeof(*head)) || head[0] != head || head[1] != head || head[2] != head)
            return false;
    }
    return true;
}
} // namespace world_packets::device_route
