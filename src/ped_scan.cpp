#include "features.h"
#include "ped_scan.h"
#include "performance_mode.h"

#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#include "reference_scan.h"
#endif

#include <array>
#include <cstddef>
#include <cstdint>

namespace
{
using performance::enabled;

const unsigned kNativeMinX = 0x5FFAF5;
const unsigned kNativeMinY = 0x5FFB53;
const unsigned kNativeMaxX = 0x5FFBAE;
const unsigned kNativeMaxY = 0x5FFC0C;
const unsigned kFastMinX = 0x5FFB15;
const unsigned kFastMinY = 0x5FFB73;
const unsigned kFastMaxX = 0x5FFBCC;
const unsigned kFastMaxY = 0x5FFC2B;

const unsigned kBeginLinearSearch = 0x5FFD53;
const unsigned kSkipCandidate = 0x5FFD74;
const unsigned kNextCandidate = 0x5FFD76;
const unsigned kReadScanCode = 0x5FFC3F;
const unsigned kCheckScanCode = 0x5FFCD9;
const unsigned kCalculateDistance = 0x5FFD02;
const float kDistanceMargin = 1.0f + 1.0f / 262144.0f;
const float kMinimumSquaredDistance = 1.0e-30f;

struct Entity;

struct Reference
{
    Reference* next;
    Entity** slot;
};

struct Entity
{
    std::byte beforeReferences[0x24];
    Reference* references;
    std::byte beforeType[0x36 - 0x28];
    std::uint8_t type;
};

static_assert(offsetof(Entity, references) == 0x24 && offsetof(Entity, type) == 0x36);

struct Scanner
{
    std::byte beforeSlots[0x0C];
    std::array<Entity*, 17> slots;
};

static_assert(offsetof(Scanner, slots) == 0x0C && sizeof(Scanner) == 0x50);

constexpr std::uintptr_t kReferencePool = 0xB9B9A8;
constexpr unsigned kReferenceCount = 3000;
constexpr unsigned kScannerCacheSize = 256;

struct Link
{
    Entity* owner;
    Reference** address;
};

struct ScanReferences
{
    const Scanner* scanner;
    std::array<Reference*, 17> tokens;
    Entity** exhaustedThrough;
};

thread_local std::array<Link, kReferenceCount> previousLinks{};
thread_local std::array<ScanReferences, kScannerCacheSize> recentScans{};
thread_local ScanReferences* activeScan{};

unsigned PoolIndex(const void* pointer) noexcept
{
    const auto offset = reinterpret_cast<std::uintptr_t>(pointer) - kReferencePool;
    if (offset % sizeof(Reference) != 0)
        return kReferenceCount;
    return offset / sizeof(Reference);
}

Reference*& FreeReferences() noexcept
{
    return *reinterpret_cast<Reference**>(0xBA1768);
}

#ifdef SAP_BENCHMARK
struct EntityPool
{
    std::byte* base;
    const unsigned char* flags;
    unsigned count;
};

bool PruneFirstStale(std::uintptr_t address, unsigned stride) noexcept
{
    const auto& pool = **reinterpret_cast<const EntityPool* const*>(address);
    return crowd::VisitOccupiedReverse(pool.flags, pool.count, [&](unsigned i) {
        auto* entity = reinterpret_cast<Entity*>(pool.base + i * stride);
        for (auto* ref = entity->references; ref; ref = ref->next)
        {
            if (*ref->slot == entity)
                continue;
            // Keep the native unlink and free-list order, including multiple
            // stale references on the first entity that can supply a slot.
            reinterpret_cast<void(__thiscall*)(Entity*)>(0x571A90)(entity);
            return FreeReferences() != nullptr;
        }
        return false;
    });
}
#endif

void RemoveKnownReference(Entity** slot, Reference* known) noexcept
{
    auto* owner = *slot;
    auto** link = &owner->references;
    const auto index = PoolIndex(known);
    if (index < kReferenceCount && known->slot == slot)
    {
        const auto& cached = previousLinks[index];
        // Native removals or insertions from other systems can change this
        // link. The stock pool is permanent, so it remains safe to inspect.
        if (cached.owner == owner && (cached.address == link || PoolIndex(cached.address) < kReferenceCount) &&
            *cached.address == known)
            link = cached.address;
    }

    auto* reference = *link;
    while (reference && reference->slot != slot)
    {
        link = &reference->next;
        reference = reference->next;
    }
    if (!reference)
        return;

    auto* next = reference->next;
    const auto nextIndex = PoolIndex(next);
    if (nextIndex < kReferenceCount)
        previousLinks[nextIndex] = {owner, link};
    *link = next;
    auto*& free = FreeReferences();
    reference->next = free;
    free = reference;
    reference->slot = nullptr;
}
} // namespace

namespace crowd
{
// The displaced instructions load a coordinate or range and reserve the
// native floor() argument on the stack. The off route replays both.
// clang-format off
#define SECTOR_LIMIT(name, source, original, optimized) \
    __declspec(naked) void name()                        \
    {                                                    \
        __asm cmp dword ptr [enabled], 0                 \
        __asm je stock                                   \
        __asm jmp dword ptr [optimized]                  \
        __asm stock:                                     \
        __asm fld dword ptr [source]                     \
        __asm sub esp, 8                                 \
        __asm jmp dword ptr [original]                   \
    }
// clang-format on

SECTOR_LIMIT(MinSectorX, esi, kNativeMinX, kFastMinX)
SECTOR_LIMIT(MinSectorY, esi + 4, kNativeMinY, kFastMinY)
SECTOR_LIMIT(MaxSectorX, esp + 10h, kNativeMaxX, kFastMaxX)
SECTOR_LIMIT(MaxSectorY, esp + 10h, kNativeMaxY, kFastMaxY)
#undef SECTOR_LIMIT

__declspec(naked) void InitializeDistanceScan()
{
    __asm {
        xor ecx, ecx
        cmp dword ptr [enabled], 0
        je readScanCode
            // The scanner has consumed its ped pointer. Its low byte now holds
            // the player flag, and the next byte is unused for the rest of the scan.
            // Leave unmasked floating-point environments on the stock path.
        sub esp, 4
        fnstcw word ptr [esp]
        movzx eax, word ptr [esp]
        stmxcsr dword ptr [esp]
        mov edx, dword ptr [esp]
        add esp, 4
        and eax, 3Fh
        and edx, 1F80h
        cmp eax, 3Fh
        jne readScanCode
        cmp edx, 1F80h
        sete cl
    readScanCode:
        mov byte ptr [esp+7Dh], cl
        mov ax, word ptr ds:[0B7CD78h]
        jmp dword ptr [kReadScanCode]
    }
}

__declspec(naked) void ScanDenseSector()
{
    __asm {
        cmp dword ptr [esp+14h], 16
        jne nativeScan
        cmp byte ptr [esp+7Dh], 0
        je nativeScan

        mov eax, [esp+18h]
        movups xmm1, [eax]
        movss xmm3, dword ptr [esp+70h]
        maxss xmm3, dword ptr [kMinimumSquaredDistance]
        mulss xmm3, dword ptr [kDistanceMargin]
        xor ecx, ecx
        cmp dword ptr [esp+78h], 1
        jne beginScan
        cmp byte ptr [esp+7Ch], 0
        sete cl

    beginScan:
        mov ax, word ptr ds:[0B7CD78h]
    next:
        mov edi, [ebp]
        mov ebp, [ebp+4]
        cmp word ptr [edi+2Ch], ax
        je skipCandidate
        mov word ptr [edi+2Ch], ax
        test ecx, ecx
        jz distance
        cmp dword ptr [edi+530h], 55
        je skipCandidate

    distance:
        // Use SSE only to reject candidates clearly farther than rank 16.
        // The margin covers opposing rounding modes and differences in x87
        // precision. The floor keeps underflow and DAZ away from the cutoff.
        // Every candidate close to the cutoff still uses the native x87 math.
        mov edx, [edi+14h]
        lea esi, [edi+4]
        test edx, edx
        lea edx, [edx+30h]
        cmovz edx, esi
        movups xmm0, [edx]
        subps xmm0, xmm1
        mulps xmm0, xmm0
        movhlps xmm2, xmm0
        addss xmm2, xmm0
        shufps xmm0, xmm0, 55h
        addss xmm2, xmm0
        ucomiss xmm2, xmm3
        jbe nativeDistance

    skipCandidate:
        test ebp, ebp
        jnz next
        jmp dword ptr [kNextCandidate]

    nativeDistance:
        jmp dword ptr [kCalculateDistance]

    nativeScan:
        mov edi, [ebp]
        mov ax, word ptr ds:[0B7CD78h]
        jmp dword ptr [kCheckScanCode]
    }
}

__declspec(naked) void FindNearestSlot()
{
    __asm {
        // The scanner holds the unrounded distance in st(0) and stores
        // each rank as a float. Keep the original loop for small lists.
        cmp byte ptr [esp+7Dh], 0
        je native
        mov eax, [esp+14h]
        cmp eax, 4
        jb native
        cmp eax, 16
        jne roundedDistance

        fcom dword ptr [esp+70h]
        fnstsw ax
        test ah, 5
        jp reject

            // Ranking uses the exact x87 distance against already rounded
            // floats. A rounded tie goes before equal ranks only when the
            // original distance is below that rounded value.
    roundedDistance:
        sub esp, 4
        fst dword ptr [esp]
        fcom dword ptr [esp]
        fnstsw ax
        mov edx, [esp]
        add esp, 4
        test ah, 5
        jp compare
        dec edx // Include equal rounded ranks in the comparison.

    compare:
        // The stored squared distances are nonnegative. Comparing their
        // integer representations also preserves subnormal rank ordering.
        movd xmm0, edx
        pshufd xmm0, xmm0, 0
        movdqu xmm1, [esp+34h]
        movdqu xmm2, [esp+44h]
        movdqu xmm3, [esp+54h]
        movdqu xmm4, [esp+64h]
        pcmpgtd xmm1, xmm0
        pcmpgtd xmm2, xmm0
        pcmpgtd xmm3, xmm0
        pcmpgtd xmm4, xmm0
        packssdw xmm1, xmm2
        packssdw xmm3, xmm4
        packsswb xmm1, xmm3
        pmovmskb eax, xmm1
        mov edx, [esp+14h]
        cmp edx, 16
        je findRank
        bts eax, edx // The first vacant rank always accepts the candidate.
    findRank:
        bsf esi, eax
        jz reject

             // Existing ranks end at slot 15, or at the first vacant slot.
        mov eax, 15
        cmp edx, eax
        cmovl eax, edx
        lea ecx, [ebx+eax*4+0Ch]
        lea edx, [esp+eax*4+34h]
        sub eax, esi
        cmp eax, 4
        jb shiftTail

    shiftFour:
        movdqu xmm0, [ecx-16]
        movdqu xmm1, [edx-16]
        movdqu [ecx-12], xmm0
        movdqu [edx-12], xmm1
        sub ecx, 16
        sub edx, 16
        sub eax, 4
        cmp eax, 4
        jae shiftFour

    shiftTail:
        test eax, eax
        je insert
    shiftOne:
        push dword ptr [ecx-4]
        pop dword ptr [ecx]
        push dword ptr [edx-4]
        pop dword ptr [edx]
        sub ecx, 4
        sub edx, 4
        dec eax
        jnz shiftOne

    insert:
        fstp dword ptr [esp+esi*4+34h]
        mov [ebx+esi*4+0Ch], edi
        cmp dword ptr [esp+14h], 16
        je nextCandidate
        inc dword ptr [esp+14h]
    nextCandidate:
        jmp dword ptr [kNextCandidate]

    reject:
        jmp dword ptr [kSkipCandidate]

    native:
        xor esi, esi
        lea ecx, [ebx+0Ch]
        jmp dword ptr [kBeginLinearSearch]
    }
}

void __fastcall ClearScannedReferences(void* object, void*) noexcept
{
    using Clear = void(__thiscall*)(void*);
    auto* scanner = static_cast<Scanner*>(object);
    if (!performance::IsEnabled())
    {
        activeScan = nullptr;
        reinterpret_cast<Clear>(0x5FF9D0)(object);
        return;
    }

    const auto scannerKey = reinterpret_cast<std::uintptr_t>(scanner) >> 2;
    auto& cached = recentScans[(scannerKey ^ (scannerKey >> 8)) % kScannerCacheSize];
    activeScan = &cached;
    cached.exhaustedThrough = nullptr;
    if (cached.scanner != scanner)
    {
        reinterpret_cast<Clear>(0x5FF9D0)(object);
        cached = {};
        cached.scanner = scanner;
        return;
    }

    for (unsigned i = 0; i < scanner->slots.size(); ++i)
    {
        auto& slot = scanner->slots[i];
        if (slot)
        {
            RemoveKnownReference(&slot, cached.tokens[i]);
            slot = nullptr;
        }
        cached.tokens[i] = nullptr;
    }
}

void* __fastcall RegisterWithScanner(Entity* ped, const Scanner* scanner, Entity** destination) noexcept
{
    using Register = void*(__thiscall*)(void*, void*);
    const auto original = reinterpret_cast<Register>(0x571B70);
    auto* scan = activeScan;
    if (scan && scan->scanner != scanner)
        scan = nullptr;
    if (!performance::IsEnabled() || (ped->type & 7) != 3)
    {
        if (scan)
            scan->exhaustedThrough = nullptr;
        return original(ped, destination);
    }

    auto*& free = FreeReferences();
    if (!free)
    {
        if (!scan)
            return original(ped, destination);

        // The ranked slots are already populated. After a full native prune
        // finds nothing to free, the only remaining slot write is assigning
        // the closest ped to an empty slot. That cannot invalidate a reference.
        const bool finalSlot = destination == &scanner->slots.back();
        if (scan->exhaustedThrough && destination > scan->exhaustedThrough)
        {
            scan->exhaustedThrough = finalSlot ? nullptr : destination;
            for (auto* entry = ped->references; entry; entry = entry->next)
                if (entry->slot == destination)
                    return entry;
            return nullptr;
        }
#ifdef SAP_BENCHMARK
        if (sparsePrune && NativePruneStillMatches())
        {
            for (auto* entry = ped->references; entry; entry = entry->next)
                if (entry->slot == destination)
                    return entry;
            static const bool reported = [] {
                sap_benchmark::BootMarker("sparse_prune_used");
                return true;
            }();
            (void)reported;
            if (PruneFirstStale(0xB74490, 0x7C4) || PruneFirstStale(0xB74494, 0xA18) ||
                PruneFirstStale(0xB7449C, 0x19C))
                return original(ped, destination);
            scan->exhaustedThrough = !finalSlot && !scanner->slots.back() ? destination : nullptr;
            return nullptr;
        }
#endif
        auto* result = original(ped, destination);
        scan->exhaustedThrough =
            !result && !finalSlot && !scanner->slots.back() && NativePruneStillMatches() ? destination : nullptr;
        return result;
    }

    // The scanner clears its references before ranking and visits each output
    // slot once. The native insertion's search for an existing slot cannot
    // find one here. Keep its free-list and per-entity list order.
    auto* reference = free;
    free = reference->next;
    auto* oldHead = ped->references;
    reference->next = oldHead;
    reference->slot = destination;
    ped->references = reference;

    if (scan)
    {
        scan->exhaustedThrough = nullptr;
        const auto oldIndex = PoolIndex(oldHead);
        if (oldIndex < kReferenceCount)
            previousLinks[oldIndex] = {ped, &reference->next};
        const auto index = PoolIndex(reference);
        if (index < kReferenceCount)
        {
            previousLinks[index] = {ped, &ped->references};
            const auto slot = (reinterpret_cast<std::uintptr_t>(destination) -
                               reinterpret_cast<std::uintptr_t>(scanner->slots.data())) /
                              sizeof(Entity*);
            if (slot < scan->tokens.size())
                scan->tokens[slot] = reference;
        }
    }
    features::UsedOnce(features::PedRefs);
    return reference;
}

__declspec(naked) void RegisterScannedPed()
{
    __asm {
        mov edx, ebx
        jmp RegisterWithScanner
    }
}
} // namespace crowd
