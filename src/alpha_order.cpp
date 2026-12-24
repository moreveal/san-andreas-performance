#include "features.h"
#include "alpha_order.h"
#include "performance_mode.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace
{
struct RenderItem
{
    void* object;
    void* render;
    float distance;
};

struct Link
{
    RenderItem item;
    Link* previous;
    Link* next;
};

struct List
{
    Link usedHead, usedTail, freeHead, freeTail;
    Link* storage;
};

static_assert(sizeof(Link) == 20 && offsetof(List, storage) == 0x50);
constexpr std::uintptr_t kEntityList = 0xC88120;
constexpr std::uintptr_t kUnderwaterList = 0xC88178;
constexpr std::uintptr_t kReallyDrawLastList = 0xC881D0;
const unsigned kNativeSearch = 0x73391C;
const unsigned kNativeInsert = 0x733934;
constexpr unsigned kIndexThreshold = 32;

// Unsigned keys preserve x87 float order, including subnormals and signed zero.
// NaNs must use the original walk because its unordered comparison stops it.
bool DistanceKey(const float& distance, std::uint32_t& key) noexcept
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &distance, sizeof(bits));
    const auto magnitude = bits & 0x7FFFFFFFu;
    if (magnitude > 0x7F800000u)
        return false;
    key = (magnitude != 0 && (bits >> 31)) ? ~bits : (magnitude ^ 0x80000000u);
    return true;
}

class AlphaIndex
{
  public:
    Link* Find(List& list, const RenderItem& item) noexcept
    {
        if (!performance::IsEnabled() || !features::Allowed(features::AlphaSort))
            return UseNative();

        Link* const head = list.usedHead.next;
        Link* const tail = list.usedTail.previous;
        Link* const free = list.freeHead.next;
        if (head == &list.usedTail)
        {
            count_ = 0;
            indexed_ = false;
            nativeOnly_ = false;
        }
        if (free == &list.freeTail)
            return &list.usedTail;
        if (nativeOnly_)
            return nullptr;

        if (!indexed_)
        {
            if (count_++ < kIndexThreshold)
                return nullptr;
            if (!Build(list))
                return UseNative();
        }
        else if (head != head_ || tail != tail_ || free != free_ || list.storage != storage_)
        {
            return UseNative();
        }

        std::uint32_t key = 0;
        if (!DistanceKey(item.distance, key) || count_ == keys_.size())
            return UseNative();

        const auto* const start = keys_.data();
        const auto rank = static_cast<unsigned>(std::lower_bound(start, start + count_, key) - start);
        Link* const before = rank == count_ ? &list.usedTail : links_[rank];
        Link* const previous = rank == 0 ? &list.usedHead : links_[rank - 1];
        std::uint32_t adjacentKey = 0;
        if (before->previous != previous || previous->next != before ||
            (rank && (!DistanceKey(previous->item.distance, adjacentKey) || adjacentKey != keys_[rank - 1])) ||
            (rank < count_ && (!DistanceKey(before->item.distance, adjacentKey) || adjacentKey != keys_[rank])))
            return UseNative();

        std::memmove(keys_.data() + rank + 1, keys_.data() + rank, (count_ - rank) * sizeof(key));
        std::memmove(links_.data() + rank + 1, links_.data() + rank, (count_ - rank) * sizeof(Link*));
        keys_[rank] = key;
        links_[rank] = free;
        ++count_;
        head_ = before == head ? free : head;
        tail_ = before == &list.usedTail ? free : tail;
        free_ = free->next;
        features::UsedOnce(features::AlphaSort);
        return before;
    }

  private:
    bool Build(List& list) noexcept
    {
        count_ = 0;
        Link* previous = &list.usedHead;
        for (Link* link = list.usedHead.next; link != &list.usedTail; link = link->next)
        {
            std::uint32_t key = 0;
            if (count_ == keys_.size() || link->previous != previous || !DistanceKey(link->item.distance, key) ||
                (count_ && key < keys_[count_ - 1]))
                return false;
            links_[count_] = link;
            keys_[count_++] = key;
            previous = link;
        }
        indexed_ = true;
        storage_ = list.storage;
        return previous == list.usedTail.previous;
    }

    Link* UseNative() noexcept
    {
        nativeOnly_ = true;
        return nullptr;
    }

    // Stock lists hold at most 200 items. Allow expanded mapping lists while
    // bounding memory and the amount of work performed by the hook.
    std::array<std::uint32_t, 4096> keys_{};
    std::array<Link*, 4096> links_{};
    unsigned count_ = 0;
    bool indexed_ = false;
    bool nativeOnly_ = false;
    Link *head_ = nullptr, *tail_ = nullptr, *free_ = nullptr, *storage_ = nullptr;
};

Link* __fastcall FindBefore(List* list, const RenderItem* item) noexcept
{
    static AlphaIndex entities, underwater, drawLast;
    switch (reinterpret_cast<std::uintptr_t>(list))
    {
    case kEntityList:
        return entities.Find(*list, *item);
    case kUnderwaterList:
        return underwater.Find(*list, *item);
    case kReallyDrawLastList:
        return drawLast.Find(*list, *item);
    default:
        return nullptr;
    }
}
} // namespace

namespace crowd
{
__declspec(naked) void FindAlphaSlot()
{
    __asm {
        push esi
        mov esi, [esp+8]
        push edi
        mov edi, ecx
        mov edx, esi
        call FindBefore
        mov ecx, edi
        lea edi, [ecx+14h]
        test eax, eax
        jz linearSearch
        mov edx, eax
        jmp dword ptr [kNativeInsert]

    linearSearch:
        mov edx, [ecx+10h]
        jmp dword ptr [kNativeSearch]
    }
}
} // namespace crowd
