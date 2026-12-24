#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace world_buffer
{

class Mirror
{
    static constexpr unsigned kPageBytes = 4096;
    static constexpr unsigned kMaxBufferBytes = 32 * 1024 * 1024;
    // Many small static index buffers may coexist. Keep the 48 MiB page
    // budget independent of descriptor count.
    static constexpr unsigned kMaxBuffers = 8192;

    struct Budget
    {
        explicit Budget(unsigned limit) noexcept : limit(limit) {}
        const unsigned limit;
        std::atomic<unsigned> used{0};
    };

    struct Page
    {
        explicit Page(std::shared_ptr<Budget> budget) noexcept : budget(std::move(budget)) {}
        ~Page()
        {
            budget->used.fetch_sub(1, std::memory_order_relaxed);
        }

        std::shared_ptr<Budget> budget;
        std::array<std::byte, kPageBytes> bytes{};
    };

  public:
    struct Stamp
    {
        const void* buffer = nullptr;
        std::uint64_t lifetime = 0;
        std::uint64_t revision = 0;
    };

    class Slice
    {
      public:
        explicit operator bool() const noexcept
        {
            return identity_.buffer != nullptr;
        }
        Stamp Identity() const noexcept
        {
            return identity_;
        }
        bool Copy(unsigned offset, void* output, unsigned size) const noexcept
        {
            if (!*this || offset > size_ || size > size_ - offset || (!output && size))
                return false;
            auto* dest = static_cast<std::byte*>(output);
            auto cursor = pageOffset_ + offset;
            while (size)
            {
                const auto begin = cursor % kPageBytes;
                const auto count = (std::min)(size, kPageBytes - begin);
                std::memcpy(dest, pages_[cursor / kPageBytes]->bytes.data() + begin, count);
                cursor += count;
                dest += count;
                size -= count;
            }
            return true;
        }

      private:
        friend class Mirror;
        Stamp identity_{};
        unsigned pageOffset_ = 0;
        unsigned size_ = 0;
        std::vector<std::shared_ptr<const Page>> pages_;
    };

    explicit Mirror(unsigned byteBudget = 48 * 1024 * 1024) : budget_(std::make_shared<Budget>(byteBudget / kPageBytes))
    {
    }

    std::uint64_t Create(const void* buffer, unsigned size, bool managed = false, bool dynamic = false) noexcept
    {
        std::lock_guard held(lock_);
        ++epoch_;
        records_.erase(buffer);
        if (!buffer || !size || size > kMaxBufferBytes || records_.size() >= kMaxBuffers)
            return 0;
        try
        {
            auto& record = records_.try_emplace(buffer).first->second;
            record.lifetime = ++nextLifetime_;
            record.managed = managed;
            record.dynamic = dynamic;
            record.size = size;
            return record.lifetime;
        }
        catch (const std::bad_alloc&)
        {
            return 0;
        }
    }

    std::uint64_t Lifetime(const void* buffer) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        return found == records_.end() ? 0 : found->second.lifetime;
    }

    void Destroy(const void* buffer, std::uint64_t lifetime) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        if (found != records_.end() && found->second.lifetime == lifetime)
        {
            ++epoch_;
            records_.erase(found);
        }
    }

    void DeviceReset() noexcept
    {
        std::lock_guard held(lock_);
        ++epoch_;
        // Managed D3D9 buffers survive Reset. Invalidate old packet stamps
        // while retaining their captured bytes for a fresh draw comparison.
        for (auto it = records_.begin(); it != records_.end();)
        {
            auto& record = it->second;
            if (!record.managed || record.depth || record.ambiguous)
                it = records_.erase(it);
            else
            {
                ++record.revision;
                ++it;
            }
        }
    }

    void Reset() noexcept
    {
        std::lock_guard held(lock_);
        ++epoch_;
        records_.clear();
    }

    std::uint64_t BeginLock(const void* buffer, unsigned offset, unsigned size, bool readOnly, bool discard) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        if (found == records_.end())
            return 0;
        auto& record = found->second;
        if (!readOnly)
            ++epoch_;
        if (record.depth++ != 0)
        {
            record.ambiguous = true;
            record.data = nullptr;
            Forget(record);
            return record.lifetime;
        }

        record.data = nullptr;
        record.discard = discard;
        record.readOnly = readOnly;
        record.validRange = offset < record.size && size <= record.size - offset;
        record.begin = offset;
        record.end = record.validRange ? (size ? offset + size : record.size) : 0;
        return record.lifetime;
    }

    void CompleteLock(const void* buffer, std::uint64_t lifetime, bool succeeded, const void* data) noexcept
    {
        std::lock_guard held(lock_);
        auto* record = Find(buffer, lifetime);
        if (!record || !record->depth)
            return;
        if (!succeeded)
        {
            Close(*record);
            return;
        }
        if (record->ambiguous || record->readOnly)
            return;
        ++record->revision;
        if (record->discard)
        {
            Forget(*record);
            if (record->dynamic)
            {
                // Large transient uploads can be write-combined. Do not
                // synchronously read entire streaming pools on the render thread.
                record->streaming = record->discarded || !record->validRange ||
                                    record->end - record->begin > 16 * kPageBytes;
                record->discarded = true;
            }
        }
        // Repeated DISCARD is a streaming workload. Keep observing revisions
        // but do not read back a transient mapping or expose stale pages.
        if (record->streaming) return;
        record->data = record->validRange ? static_cast<const std::byte*>(data) : nullptr;
        if (!record->data)
            Forget(*record);
    }

    std::uint64_t CopyBeforeUnlock(const void* buffer) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        if (found == records_.end())
            return 0;
        auto& record = found->second;
        if (!record.depth)
            return 0;
        if (record.data && !record.ambiguous)
        {
            try
            {
                if (!Write(record))
                    Forget(record);
            }
            catch (const std::bad_alloc&)
            {
                Forget(record);
            }
            record.data = nullptr;
        }
        return record.lifetime;
    }

    void CompleteUnlock(const void* buffer, std::uint64_t lifetime, bool succeeded) noexcept
    {
        std::lock_guard held(lock_);
        auto* record = Find(buffer, lifetime);
        if (!record || !record->depth)
            return;
        if (!record->readOnly || record->ambiguous)
            ++epoch_;
        if (!succeeded)
        {
            Forget(*record);
            record->ambiguous = true;
            record->data = nullptr;
            return;
        }
        Close(*record);
    }

    Slice Capture(const void* buffer, unsigned offset, unsigned size) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        if (!size || found == records_.end())
            return {};
        const auto& record = found->second;
        if (record.depth || offset > record.size || size > record.size - offset)
            return {};
        const auto end = offset + size;
        const auto covered = std::find_if(record.ranges.begin(), record.ranges.end(),
                                          [=](const auto& range) { return range.end >= end; });
        if (covered == record.ranges.end() || covered->begin > offset)
            return {};
        try
        {
            Slice result;
            result.pages_.assign(record.pages.begin() + offset / kPageBytes,
                                 record.pages.begin() + (end - 1) / kPageBytes + 1);
            result.identity_ = {buffer, record.lifetime, record.revision};
            result.pageOffset_ = offset % kPageBytes;
            result.size_ = size;
            return result;
        }
        catch (const std::bad_alloc&)
        {
            return {};
        }
    }

    Stamp Identity(const void* buffer) noexcept
    {
        std::lock_guard held(lock_);
        const auto found = records_.find(buffer);
        if (found == records_.end() || found->second.depth || found->second.ranges.empty())
            return {};
        const auto& record = found->second;
        return {buffer, record.lifetime, record.revision};
    }

    bool Current(Stamp stamp) noexcept
    {
        std::lock_guard held(lock_);
        const auto* record = Find(stamp.buffer, stamp.lifetime);
        return record && !record->depth && record->revision == stamp.revision;
    }

    bool Current(const std::vector<Stamp>& stamps) noexcept
    {
        std::lock_guard held(lock_);
        return std::all_of(stamps.begin(), stamps.end(), [this](auto stamp) {
            const auto* record = Find(stamp.buffer, stamp.lifetime);
            return record && !record->depth && record->revision == stamp.revision;
        });
    }

    std::uint64_t Epoch() const noexcept
    {
        return epoch_.load(std::memory_order_relaxed);
    }

    unsigned BytesHeld() const noexcept
    {
        return budget_->used.load(std::memory_order_relaxed) * kPageBytes;
    }

  private:
    struct Range
    {
        unsigned begin, end;
    };
    struct Record
    {
        std::uint64_t lifetime = 0;
        std::uint64_t revision = 0;
        unsigned size = 0, depth = 0, begin = 0, end = 0;
        bool managed = false, dynamic = false, discarded = false, streaming = false;
        bool ambiguous = false, discard = false, readOnly = false, validRange = false;
        const std::byte* data = nullptr;
        std::vector<std::shared_ptr<Page>> pages;
        std::vector<Range> ranges;
    };

    Record* Find(const void* buffer, std::uint64_t lifetime) noexcept
    {
        if (!lifetime)
            return nullptr;
        const auto found = records_.find(buffer);
        return found != records_.end() && found->second.lifetime == lifetime ? &found->second : nullptr;
    }

    static void Forget(Record& record) noexcept
    {
        record.pages.clear();
        record.ranges.clear();
        ++record.revision;
    }

    static void Close(Record& record) noexcept
    {
        if (--record.depth == 0)
        {
            record.data = nullptr;
            record.ambiguous = false;
        }
    }

    std::shared_ptr<Page> AllocatePage()
    {
        if (budget_->used.fetch_add(1, std::memory_order_relaxed) >= budget_->limit)
        {
            budget_->used.fetch_sub(1, std::memory_order_relaxed);
            return {};
        }
        try
        {
            return std::make_shared<Page>(budget_);
        }
        catch (const std::bad_alloc&)
        {
            budget_->used.fetch_sub(1, std::memory_order_relaxed);
            return {};
        }
    }

    bool Write(Record& record)
    {
        if (record.pages.empty())
            record.pages.resize((record.size + kPageBytes - 1) / kPageBytes);
        auto cursor = record.begin;
        const auto* source = record.data;
        while (cursor < record.end)
        {
            auto& page = record.pages[cursor / kPageBytes];
            if (page.use_count() != 1)
            {
                auto next = AllocatePage();
                if (!next)
                    return false;
                if (page)
                    next->bytes = page->bytes;
                page = std::move(next);
            }
            const auto offset = cursor % kPageBytes;
            const auto size = (std::min)(record.end - cursor, kPageBytes - offset);
            std::memcpy(page->bytes.data() + offset, source, size);
            source += size;
            cursor += size;
        }

        Range range{record.begin, record.end};
        const auto first = std::lower_bound(record.ranges.begin(), record.ranges.end(), range.begin,
                                            [](const auto& r, unsigned begin) { return r.end < begin; });
        auto last = first;
        while (last != record.ranges.end() && last->begin <= range.end)
        {
            range.begin = (std::min)(range.begin, last->begin);
            range.end = (std::max)(range.end, last->end);
            ++last;
        }
        if (first != last)
        {
            *first = range;
            record.ranges.erase(first + 1, last);
        }
        else
        {
            // Highly fragmented writes are unsuitable for cached geometry.
            if (record.ranges.size() == 128)
                return false;
            record.ranges.insert(first, range);
        }
        return true;
    }

    std::mutex lock_;
    std::unordered_map<const void*, Record> records_;
    std::shared_ptr<Budget> budget_;
    std::atomic<std::uint64_t> epoch_{0};
    std::uint64_t nextLifetime_ = 0;
};
} // namespace world_buffer
