#include "features.h"
#include "world_scan.h"
#include "performance_mode.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <windows.h>

namespace world_scan
{
namespace
{
constexpr std::uintptr_t kWorldSectors = 0xB7D0B8;
constexpr std::uintptr_t kRepeatSectors = 0xB992B8;
constexpr std::uintptr_t kSectorEnd = 0xB99EB8;
constexpr std::uintptr_t kNativeBody = 0x563475;
constexpr unsigned kStaticHeads = (kRepeatSectors - kWorldSectors) / sizeof(void*);
constexpr unsigned kHeadCount = (kSectorEnd - kWorldSectors) / sizeof(void*);
constexpr unsigned kBlockSize = 480;
static_assert(kHeadCount % 4 == 0 && kBlockSize % 4 == 0);
static_assert(std::atomic_ref<std::uint16_t>::is_always_lock_free);

struct Entity
{
    std::byte prefix[0x2C];
    std::uint16_t scanCode;
};
static_assert(offsetof(Entity, scanCode) == 0x2C);

struct Node
{
    Entity* entity;
    const Node* next;
};

const Node* const* SectorHeads() noexcept
{
    return reinterpret_cast<const Node* const*>(kWorldSectors);
}

void ResetListHead(const Node*& head) noexcept
{
    if (!head)
        return;
    // An entity can occur in several sectors. All writes set the same value,
    // and the whole sweep finishes before the game starts its next query.
    std::atomic_ref(head->entity->scanCode).store(0, std::memory_order_relaxed);
    head = head->next;
}

void ResetBlock(unsigned first, unsigned last) noexcept
{
    for (auto* sector = SectorHeads() + first; sector != SectorHeads() + last; sector += 4)
    {
        // Advance independent lists together to overlap their pointer loads.
        auto* a = sector[0];
        auto* b = sector[1];
        auto* c = sector[2];
        auto* d = sector[3];
        do
        {
            ResetListHead(a);
            ResetListHead(b);
            ResetListHead(c);
            ResetListHead(d);
        } while (a || b || c || d);
    }
}

std::uintptr_t nativeThunk = 0;
std::atomic<DWORD> gameThread{0};
std::atomic<unsigned> nextBlock{0};
std::array<PTP_WORK, 3> workers{};
bool armed = false;
bool workersReady = false;

void Work() noexcept
{
    for (auto first = nextBlock.fetch_add(kBlockSize, std::memory_order_acquire); first < kHeadCount;
         first = nextBlock.fetch_add(kBlockSize, std::memory_order_acquire))
        ResetBlock(first, (std::min)(first + kBlockSize, kHeadCount));
}

void CALLBACK RunWorker(PTP_CALLBACK_INSTANCE, void*, PTP_WORK) noexcept
{
    Work();
}

bool DenseEnough() noexcept
{
    constexpr unsigned stride = 521;
    constexpr unsigned minimumOccupied = 18;
    unsigned occupied = 0;
    for (unsigned at = 0; at < kStaticHeads; at += stride)
        if (SectorHeads()[at] && ++occupied == minimumOccupied)
            return true;
    return false;
}

bool __cdecl TryReset() noexcept
{
    if (!performance::IsEnabled() || !performance::InForeground() ||
        GetCurrentThreadId() != gameThread.load(std::memory_order_relaxed) ||
        !workersReady || !NativeResetStillMatches() || !DenseEnough())
        return false;

    features::UsedOnce(features::Scan);
    nextBlock.store(0, std::memory_order_release);
    for (const auto worker : workers)
        SubmitThreadpoolWork(worker);
    Work();
    for (const auto worker : workers)
        WaitForThreadpoolWorkCallbacks(worker, TRUE);
    return true;
}
} // namespace

void ArmReset(bool usesThunk) noexcept
{
    nativeThunk = usesThunk ? 0x408258u : 0;
    armed = true;
}

void InitializeOnFrame() noexcept
{
    if (!armed || gameThread.load(std::memory_order_relaxed))
        return;

    gameThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    if (system.dwNumberOfProcessors < workers.size() + 1)
        return;

    for (auto& worker : workers)
    {
        worker = CreateThreadpoolWork(&RunWorker, nullptr, nullptr);
        if (!worker)
        {
            for (const auto allocated : workers)
                if (allocated)
                    CloseThreadpoolWork(allocated);
            workers.fill(nullptr);
            return;
        }
    }
    workersReady = true;
}

__declspec(naked) void ResetHook()
{
    __asm {
        call TryReset
        test al, al
        jnz finished
        cmp dword ptr [nativeThunk], 0
        jne stockThunk
        mov ecx, kWorldSectors
        jmp dword ptr [kNativeBody]
    stockThunk:
        jmp dword ptr [nativeThunk]
    finished:
        ret
    }
}
} // namespace world_scan
