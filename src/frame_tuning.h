#pragma once

#include <algorithm>
#include <array>

namespace frame_tuning
{
enum class Pass : unsigned
{
    World,
    Lod,
    Alpha,
    Grass,
    Stencil,
    WorldEarly,
    LodEarly,
    AlphaEarly,
    StencilPacked,
    Count
};

// A packet trial can fall back to a baked layer in the same pass.
enum class Source { Immediate, Layer, Packet, Grass };

// One trial at a time. Measure complete frames so time queued on the GPU and
// work done before submission both count towards the decision.
class Selector
{
    static constexpr unsigned passes = static_cast<unsigned>(Pass::Count);
    static constexpr double retryMissingMs = 5000;
    static constexpr unsigned warmup = 12, samples = 32;
    struct Choice
    {
        double retryAt = 0;
        bool enabled = false;
        bool measured = false;
    };
    struct Block
    {
        double median, tail;
    };

  public:
    Selector() noexcept
    {
        for (auto& tier : choices_)
            tier[static_cast<unsigned>(Pass::Stencil)].enabled = true;
    }

    bool Stable(Pass pass) const noexcept
    {
        return choices_[tier_][static_cast<unsigned>(pass)].enabled;
    }

    // A cold recorder cannot recover writes made before it attached.
    // Bound the initial streaming window across density changes. A real hit
    // or a measured decision ends it immediately.
    void AwaitPacketData() noexcept
    {
        if (packetWarmupEnd_ < 0 && active_ != passes && source_ == Source::Packet)
        {
            // Keep the mirror until the first affected pass can actually
            // retry. Bound this even if that pass disappears during streaming.
            packetWarmupEnd_ = clock_ + 2 * retryMissingMs;
            coldPass_ = active_;
        }
    }

    // Keep observers throughout the whole warmup and candidate pair.
    // No earlier decision or vanished pass should reserve a device slot.
    bool PacketsIdle() const noexcept
    {
        if (clock_ < packetWarmupEnd_)
            return false;
        for (unsigned p = 0; p < passes; ++p)
        {
            if (!(packetPasses_ & lastSeen_ & (1u << p)))
                continue;
            if (active_ == p || Enabled(p) || choices_[tier_][p].retryAt <= clock_)
                return false;
        }
        return true;
    }

    bool Keeping(Pass pass) const noexcept
    {
        const auto p = static_cast<unsigned>(pass);
        if (p == active_)
            return (phase_ == 1 || phase_ == 2) != StartEnabled();
        return (lastSeen_ & (1u << p)) && Enabled(p);
    }

    bool MayProbe(Pass pass) const noexcept
    {
        const auto p = static_cast<unsigned>(pass);
        return active_ == p || Enabled(p) || choices_[tier_][p].retryAt <= clock_;
    }

    bool StockShadowTrial() const noexcept
    {
        return active_ == unsigned(Pass::Stencil) && (seen_ & (1u << active_)) &&
               !Keeping(Pass::Stencil);
    }

    void Pause() noexcept
    {
        seen_ = 0;
        active_ = passes;
    }

    void Reused(Pass pass, Source source) noexcept
    {
        if (source == Source::Packet)
            packetWarmupEnd_ = 0;
        if (active_ == static_cast<unsigned>(pass) && source_ == source)
            reused_ = true;
    }

    bool Use(Pass pass, Source source = Source::Immediate) noexcept
    {
        const auto p = static_cast<unsigned>(pass);
        seen_ |= 1u << p;
        if (source == Source::Packet)
            packetPasses_ |= 1u << p;
        const auto parent = Parent(p);
        if (p != parent && active_ == parent)
            return false;
        if (active_ == p)
        {
            source_ = source;
            return (phase_ == 1 || phase_ == 2) != StartEnabled();
        }
        return Enabled(p);
    }

    void FinishFrame(double ms, unsigned entities) noexcept
    {
        const auto seen = lastSeen_ = seen_;
        seen_ = 0;
        const auto lower = tier_ == 0 ? 176u : 144u;
        const auto upper = tier_ < 2 ? 512u : 448u;
        const auto tier = entities < lower ? 0u : entities < upper ? 1u : 2u;
        if (!(ms > 0 && ms < 250))
        {
            if (active_ != passes && ms >= 250)
            {
                // A pause or a severe hitch makes the comparison inconclusive.
                // Give the stock renderer time before attempting another trial.
                choices_[tier_][active_].retryAt = clock_ + 10000;
            }
            active_ = passes;
            tier_ = tier;
            return;
        }
        clock_ += ms;
        if (active_ != passes)
        {
            const auto drift = entities > initialCount_ ? entities - initialCount_ : initialCount_ - entities;
            if (tier != tier_ || !(seen & (1u << active_)) || drift > (std::max)(12u, initialCount_ / 10))
            {
                choices_[tier_][active_].retryAt = clock_ + 1000;
                active_ = passes;
            }
            else
                Measure(ms);
        }
        tier_ = tier;
        if (active_ != passes)
            return;
        for (unsigned i = 0; i < passes; ++i)
        {
            const auto p = (next_ + i) % passes;
            if ((seen & (1u << p)) && choices_[tier_][p].retryAt <= clock_)
            {
                active_ = p;
                next_ = (p + 1) % passes;
                startedAt_ = clock_;
                initialCount_ = entities;
                step_ = phase_ = waiting_ = 0;
                source_ = Source::Immediate;
                reused_ = false;
                break;
            }
        }
    }

  private:
    bool Enabled(unsigned p) const noexcept
    {
        const auto& current = choices_[tier_][p];
        if (current.measured)
            return current.enabled;
        // A density boundary should not switch off a path that paid off in
        // the neighboring tier while the new tier waits for its own trial.
        return current.enabled || (tier_ > 0 && choices_[tier_ - 1][p].measured && choices_[tier_ - 1][p].enabled) ||
               (tier_ + 1 < choices_.size() && choices_[tier_ + 1][p].measured && choices_[tier_ + 1][p].enabled);
    }

    static unsigned Parent(unsigned pass) noexcept
    {
        switch (static_cast<Pass>(pass))
        {
        case Pass::WorldEarly:
            return unsigned(Pass::World);
        case Pass::LodEarly:
            return unsigned(Pass::Lod);
        case Pass::AlphaEarly:
            return unsigned(Pass::Alpha);
        case Pass::StencilPacked:
            return unsigned(Pass::Stencil);
        default:
            return pass;
        }
    }

    // Measure the incumbent first so an interrupted shadow trial doesn't
    // repeatedly revert to two passes on entry to a busy scene.
    bool StartEnabled() const noexcept
    {
        return active_ == unsigned(Pass::Stencil) && choices_[tier_][active_].enabled;
    }

    void Decide(bool enabled, bool inconclusive = false) noexcept
    {
        // A 20 FPS machine takes longer to collect the same number of frames.
        // Scale the repeat interval so calibration stays a small part of play.
        const double cooldown = inconclusive
            ? (std::max)(5000.0, (clock_ - startedAt_) * 20)
            : (std::max)(60000.0, (clock_ - startedAt_) * 80);
        if (source_ == Source::Packet)
            packetWarmupEnd_ = 0;
        choices_[tier_][active_] = {clock_ + cooldown, enabled, true};
        active_ = passes;
    }

    static bool Wins(Block candidate, Block stock) noexcept
    {
        return candidate.median + (std::max)(0.03, stock.median * 0.03) < stock.median &&
               candidate.tail <= stock.tail * 1.02;
    }

    void Measure(double ms) noexcept
    {
        // Start each candidate block on actual reuse. Later misses still
        // count, including native callbacks and cache invalidation costs.
        if (source_ != Source::Immediate && (phase_ == 1 || phase_ == 2) && !step_ && !reused_)
        {
            if (++waiting_ >= 36)
            {
                // Ineligible scene, not a measured loss. Let other passes run.
                choices_[tier_][active_].retryAt = clock_ + retryMissingMs;
                if (active_ == coldPass_ && source_ == Source::Packet)
                {
                    if (firstColdRetry_)
                        packetWarmupEnd_ = 0;
                    firstColdRetry_ = true;
                }
                active_ = passes;
            }
            return;
        }
        reused_ = false;
        if (++step_ <= warmup)
            return;
        times_[step_ - warmup - 1] = ms;

        // Stop an expensive GPU trial early, after the submission queue has drained.
        if (phase_ == 1 && step_ == warmup + 4 && std::all_of(times_.begin(), times_.begin() + 4, [&](double value) {
                // A noisy baseline can hide a sustained two-pass penalty.
                // Require all four frames to exceed both p90 and the median margin.
                if (StartEnabled())
                    return value > blocks_[0].tail && value > blocks_[0].median * 1.2;
                return value > blocks_[0].tail * 1.3;
            }))
        {
            Decide(StartEnabled());
            return;
        }
        if (step_ != warmup + samples)
            return;
        std::sort(times_.begin(), times_.end());
        blocks_[phase_] = {times_[samples / 2], times_[samples * 9 / 10]};
        step_ = waiting_ = 0;
        // A-B-B-A pairs each candidate block with a neighboring stock block.
        // A steady change in scene cost favors opposite members of the two pairs.
        if (++phase_ == 4)
        {
            // Keep the incumbent on ambiguous or opposing measurements. In
            // particular, a noisy startup must not disable single-pass shadows.
            const bool middle = Wins(blocks_[1], blocks_[0]) && Wins(blocks_[2], blocks_[3]);
            const bool outer = Wins(blocks_[0], blocks_[1]) && Wins(blocks_[3], blocks_[2]);
            const bool inconclusive = !middle && !outer;
            const bool winner = StartEnabled() ? outer : middle;
            Decide(inconclusive ? choices_[tier_][active_].enabled : winner, inconclusive);
        }
    }

    std::array<std::array<Choice, passes>, 3> choices_{};
    std::array<double, samples> times_{};
    std::array<Block, 4> blocks_{};
    unsigned packetPasses_ = 0, coldPass_ = passes;
    unsigned lastSeen_ = 0;
    double clock_ = 0, startedAt_ = 0, packetWarmupEnd_ = -1;
    unsigned tier_ = 0, active_ = passes, next_ = 0, seen_ = 0, initialCount_ = 0;
    unsigned phase_ = 0, step_ = 0, waiting_ = 0;
    Source source_ = Source::Immediate;
    bool reused_ = false, firstColdRetry_ = false;
};

inline thread_local bool singlePassDrawn{};
bool Use(Pass pass, Source source = Source::Immediate) noexcept;
void Reused(Pass pass, Source source) noexcept;
void AwaitPacketData() noexcept;
bool PacketsIdle() noexcept;
bool Keeping(Pass pass) noexcept;
bool MayProbe(Pass pass) noexcept;
void BeginFrame() noexcept;
} // namespace frame_tuning
