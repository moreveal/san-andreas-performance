#include "world_packets/static_runs.h"
#include "gain_meter.h"
#include "frame_tuning.h"
#include "world_packets/geometry_decode.h"
#include "world_packets/early_replay.h"

#include <cstdlib>
#include <iostream>
#include <thread>

namespace
{
using frame_tuning::Pass;
using frame_tuning::Selector;
using frame_tuning::Source;

void Check(bool value, const char* message)
{
    if (!value)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void TestStaticRuns()
{
    // Exhaustive patterns include gaps, split boundaries and short tails.
    for (unsigned mask=0; mask<65536; ++mask)
    {
        using Range = std::array<unsigned,3>;
        std::vector<Range> expected, found;
        const auto inspect = [&](unsigned i) { return mask & (1u<<i) ? 1+i%3 : 0u; };
        const auto split = [](unsigned i,unsigned length) { return length==7 || (length>=5 && i%4==0); };
        unsigned begin=0, draws=0;
        for (unsigned i=0; i<16; ++i)
        {
            const auto n=inspect(i);
            draws+=n;
            if (n && !split(i,i+1-begin) && i!=15) continue;
            const auto end=i+unsigned(n!=0);
            if (end-begin>=4) expected.push_back({begin,end,draws});
            begin=i+1;
            draws=0;
        }
        retained::FindRuns<4>(16,inspect,split,[&](unsigned first,unsigned last,unsigned count) {
            found.push_back({first,last,count});
        });
        Check(found==expected,"Reverse eligibility scan changed run boundaries");
    }
}

void TestGainMeter()
{
    using Meter = sap_menu::GainMeter;
    Meter meter;
    Meter::Scene scene{600, 80, 10, 30, 50, 1};
    unsigned now = 1;
    const auto sample = [&](Meter::Mode mode, double ms) {
        for (int i=0; i<11; ++i)
            meter.Sample(mode, i<3 ? 100 : ms, ++now, scene);
    };
    sample(Meter::SinglePass, 8);
    Check(!meter.Read(now,scene).valid, "No invented stock reference");
    sample(Meter::StockShadow, 10);
    auto result = meter.Read(now,scene);
    Check(result.valid && result.shadows && result.percent == 25, "Automatic shadow comparison");
    meter.Pause();
    Check(meter.Read(now,scene).valid, "Opening the menu retains the last comparison");
    sample(Meter::Off, 6);
    result = meter.Read(now,scene);
    Check(result.valid && !result.shadows && result.percent == -25, "Prefer whole SAP comparison including losses");
    Check(!meter.Read(now+31000,scene).valid, "Discard stale reference");
    scene.heading += 1;
    Check(!meter.Read(now,scene).valid, "Invalidate after camera motion");
    scene.heading -= 1;
    scene.nearCount += 200;
    Check(!meter.Read(now,scene).valid, "Invalidate after density change");
    Check(meter.History(now+31000).valid && !meter.History(now+91000).valid,
          "Last matched result expires independently of live comparisons");
    Meter::MenuProbe probe;
    for (double fast : {4., 8., 10.})
    {
        probe = {};
        probe.Advance(0,now,scene);
        for (unsigned i=0; i<21; ++i)
        {
            const bool native = i>=7 && i<14;
            Check(probe.Native()==native, "Only the middle block is native");
            probe.Advance(native?8:fast,++now,scene);
        }
        Check(probe.result.valid && std::abs(probe.result.percent-(8/fast-1)*100)<.01, "Matched gain without shadows");
        const auto shown = probe.result.percent;
        for (unsigned i=1; i<1500; ++i) probe.Advance(8,now+i,scene);
        Check(probe.result.percent==shown && !probe.Native() && !probe.running, "Hold the number with no extra probes");
        probe.Advance(8,now+1500,scene);
        Check(probe.step==0 && !probe.Native() && probe.running, "Refresh starting on the fast path");
        probe.Advance(200,now+3200,scene);
        Check(!probe.Native() && !probe.result.valid, "Abort on a stall");
    }
    probe.Advance(0, now, scene);
    for (unsigned i = 0; i < 7; ++i) probe.Advance(4, ++now, scene);
    Check(probe.Native(), "Enter reference on stable view");
    auto moved = scene;
    moved.heading += .9f;
    probe.Advance(5, ++now, moved);
    Check(!probe.Native() && !probe.result.valid, "Stop native sample immediately on camera turn");
    probe.Advance(0,now,scene);
    for (unsigned i=0; i<21; ++i) probe.Advance(i<14 ? 4 : 6,++now,scene);
    Check(!probe.result.valid && !probe.Native(), "Reject drift instead of displaying a false loss");
    Meter noisy;
    for (unsigned i=0; i<11; ++i) noisy.Sample(Meter::Off, i%2 ? 10 : 30, ++now, scene);
    Check(!noisy.last[Meter::Off].ms, "Discard noisy windows");
}

void TestSplitDecisions()
{
    Selector choice;
    std::array<double, 4> queue{};
    queue.fill(11);
    for (unsigned i = 0; i < 800; ++i)
    {
        const bool world = choice.Use(Pass::World), grass = choice.Use(Pass::Grass);
        const double elapsed = queue[i % queue.size()];
        queue[i % queue.size()] = 11.0 - (world ? 3 : 0) + (grass ? 4 : 0);
        choice.FinishFrame(elapsed, 530 + i % 8);
    }
    Check(choice.Use(Pass::World) && !choice.Use(Pass::Grass),
          "CPU saving and GPU regression must be decided separately");

    choice.Pause();
    Check(choice.Stable(Pass::World) && !choice.Stable(Pass::Grass),
          "Opening the menu preserves the learned renderer without running a trial");

    // Same GPU, different scene density. The dense scene's result cannot carry over.
    for (unsigned i = 0; i < 400; ++i)
    {
        const bool world = choice.Use(Pass::World);
        choice.FinishFrame(world ? 13 : 10, 80);
    }
    Check(!choice.Use(Pass::World), "A sparse scene can prefer stock rendering");

    // After cooldown a formerly fast path can lose at the same density.
    for (unsigned i = 0; i < 45000; ++i)
    {
        const bool world = choice.Use(Pass::World);
        choice.FinishFrame(world ? 12 : 8, 530);
    }
    Check(!choice.Use(Pass::World), "Retry a previously successful choice");
}

void TestCacheWarmup()
{
    struct Case { Pass pass; Source source; };
    for (auto [pass, source] : {Case{Pass::World, Source::Layer}, Case{Pass::Lod, Source::Layer},
                                Case{Pass::Grass, Source::Grass}, Case{Pass::World, Source::Packet},
                                Case{Pass::Lod, Source::Packet}, Case{Pass::Alpha, Source::Packet},
                                Case{Pass::WorldEarly, Source::Packet}, Case{Pass::LodEarly, Source::Packet},
                                Case{Pass::AlphaEarly, Source::Packet}})
    {
        Selector delayed;
        unsigned attempts = 0;
        for (unsigned frame = 0; frame < 250; ++frame)
        {
            const bool use = delayed.Use(pass, source);
            if (use && ++attempts >= 29)
                delayed.Reused(pass, source);
            delayed.FinishFrame(!use ? 10 : attempts < 29 ? 15 : 6, 600);
        }
        Check(delayed.Stable(pass), "A delayed cache hit must not trigger the four-frame slow-path cutoff");

        Selector unavailable;
        const auto independent = pass == Pass::Grass ? Pass::World : Pass::Grass;
        unsigned cold = 0;
        for (unsigned frame = 0; frame < 350; ++frame)
        {
            const bool use = unavailable.Use(pass, source);
            if (use)
                ++cold;
            const bool other = unavailable.Use(independent);
            unavailable.Reused(pass, source == Source::Packet ? Source::Layer : Source::Packet);
            if (pass == Pass::WorldEarly)
                unavailable.Reused(Pass::World, Source::Packet);
            unavailable.FinishFrame(other || use ? 6 : 10, 600);
        }
        Check(cold == 36 && !unavailable.Stable(pass) && unavailable.Stable(independent),
              "A missing cache hit cannot win or starve independent passes");

        Selector slow;
        for (unsigned frame = 0; frame < 150; ++frame)
        {
            const bool use = slow.Use(pass, source);
            if (use)
                slow.Reused(pass, source);
            slow.FinishFrame(use ? 15 : 10, 600);
        }
        Check(!slow.Use(pass, source), "Keep early rejection for costly warm caches");
    }
}

void TestPacketRetirement()
{
    Selector cold;
    Check(cold.PacketsIdle(), "No observers before the first packet trial");
    unsigned attempts = 0;
    for (unsigned frame = 0; frame < 300; ++frame)
    {
        attempts += cold.Use(Pass::World, Source::Packet);
        attempts += cold.Use(Pass::Lod, Source::Packet);
        cold.FinishFrame(5, 600);
        if (attempts % 36)
            Check(!cold.PacketsIdle(), "Keep the recorder through both warmups");
    }
    Check(attempts == 72 && cold.PacketsIdle(), "Retire after all missing reuse trials");
    Check(!cold.MayProbe(Pass::Lod), "Inactive cooldown skips setup");
    cold.Use(Pass::Lod, Source::Packet);
    cold.FinishFrame(5, 200);
    Check(!cold.PacketsIdle(), "Reconsider after a density change");

    Selector streaming;
    for (unsigned frame = 0; frame < 1000; ++frame)
    {
        if (streaming.Use(Pass::World, Source::Packet))
            streaming.AwaitPacketData();
        streaming.FinishFrame(10, 600);
        if (frame == 100)
            Check(!streaming.PacketsIdle(), "Incomplete capture receives one bounded streaming window");
    }
    Check(streaming.PacketsIdle(), "A cold recorder cannot renew its own deadline");

    Selector mixed;
    for (unsigned frame = 0; frame < 450; ++frame)
    {
        const auto world = mixed.Use(Pass::World, Source::Packet);
        const auto lod = mixed.Use(Pass::Lod, Source::Packet);
        if (world) mixed.Reused(Pass::World, Source::Packet);
        if (lod) mixed.Reused(Pass::Lod, Source::Packet);
        mixed.FinishFrame(10 - 4 * world + 8 * lod, 600);
        if (mixed.Stable(Pass::World))
            Check(!mixed.PacketsIdle(), "One profitable path keeps shared observation alive");
    }
    Check(mixed.Stable(Pass::World) && !mixed.Stable(Pass::Lod), "Independent packet decisions");
}

void TestDependentTuning()
{
    Selector choice;
    for (unsigned i = 0; i < 600; ++i)
    {
        const bool packets = choice.Use(Pass::World);
        const bool early = choice.Use(Pass::WorldEarly);
        choice.FinishFrame(10.0 - (packets ? 2.0 : 0) - (early ? 2.0 : 0), 540);
    }
    Check(choice.Use(Pass::World) && choice.Use(Pass::WorldEarly),
          "Train early world reuse independently once packet submission wins");

    Selector slow;
    for (unsigned i = 0; i < 600; ++i)
    {
        const bool packets = slow.Use(Pass::Lod);
        const bool early = slow.Use(Pass::LodEarly);
        slow.FinishFrame(10.0 - (packets ? 2.0 : 0) + (early ? 3.0 : 0), 540);
    }
    Check(slow.Use(Pass::Lod) && !slow.Use(Pass::LodEarly),
          "Reject early reuse and retain packet submission when early reuse costs more");

    Selector combined;
    for (unsigned i = 0; i < 600; ++i)
    {
        const bool packets = combined.Use(Pass::World);
        const bool early = combined.Use(Pass::WorldEarly);
        combined.FinishFrame(early ? 6.0 : packets ? 12.0 : 10.0, 540);
    }
    Check(!combined.Use(Pass::World) && combined.Use(Pass::WorldEarly),
          "Try early reuse even when ordinary packet submission loses");
}

void TestEarlyReplayState()
{
    using world_packets::RenderWareState;
    std::array<std::byte, 0x10000> low{};
    std::array<std::byte, 0x10000> high{};
    const auto address = [&](std::uintptr_t at) {
        return at < 0xC90000 ? low.data() + (at - 0x8E0000) : high.data() + (at - 0xC90000);
    };
    const std::uint32_t pending = 1;
    std::memcpy(address(0xC9A5EC), &pending, sizeof(pending));
    *address(0xC98B40) = std::byte{136}; // Clipping
    RenderWareState before, captured, actual;
    Check(before.Read(address), "Capture incoming RenderWare state");
    *address(0xC98B44) = std::byte{99};
    Check(actual.Read(address) && before == actual, "Ignore stale entries after the active state queue");
    *address(0xC98070) = std::byte{16};
    *address(0xC98B40) = std::byte{22}; // Z-write
    Check(captured.Read(address) && !(before == captured), "Detect transform and pending state changes");

    before.Restore(address);
    Check(actual.Read(address) && before == actual, "Restore entry state before the next replay");
    const auto commit = [&] { captured.Restore(address); };
    Check(!world_packets::SubmitEarlyReplay([](bool&) {}, commit) && actual.Read(address) && before == actual,
          "Failure before submission leaves stock state intact");
    Check(world_packets::SubmitEarlyReplay([](bool& started) { started = true; }, commit) && actual.Read(address) &&
              captured == actual,
          "A submitted packet leaves the original post-pass state without running the stock range");

    std::memset(address(0xC9A5F0), 0xff, sizeof(unsigned));
    Check(!actual.Read(address), "Reject malformed state queue counts");

    world_packets::ReplayInputs input, saved;
    input.words = saved.words = {1, 2, 3};
    input.draws = saved.draws = 32;
    Check(input == saved, "Camera position is independent of a matching range key");
    input.words.back() ^= 1;
    Check(!(input == saved), "A changed clipping decision invalidates the range key");
}

void TestDeviceReset()
{
    world_buffer::Mirror mirror;
    unsigned managed = 42, temporary = 13, locked = 5, copy = 0;
    mirror.Create(&temporary, 4);
    mirror.Create(&locked, 4, true);
    mirror.BeginLock(&locked, 0, 4, false, false);
    const auto lifetime = mirror.Create(&managed, 4, true);
    auto lock = mirror.BeginLock(&managed, 0, 4, false, false);
    mirror.CompleteLock(&managed, lock, true, &managed);
    auto unlock = mirror.CopyBeforeUnlock(&managed);
    mirror.CompleteUnlock(&managed, unlock, true);
    const auto old = mirror.Capture(&managed, 0, 4);
    Check(bool(old), "Capture before device reset");
    mirror.DeviceReset();
    mirror.DeviceReset();
    Check(!mirror.Lifetime(&temporary) && !mirror.Lifetime(&locked), "Drop transient and locked buffers");
    Check(mirror.Lifetime(&managed) == lifetime && !mirror.Current(old.Identity()), "Reject stale jobs");
    auto fresh = mirror.Capture(&managed, 0, 4);
    Check(fresh.Copy(0, &copy, 4) && copy == managed, "Managed bytes survive repeated resets");
    mirror.Reset();
    Check(!mirror.Lifetime(&managed), "Permanent teardown still clears everything");
}

void TestOverlayInvalidation()
{
    world_buffer::Mirror mirror;
    unsigned value = 5, saved = 0;
    mirror.Create(&value, sizeof(value));
    const auto write = [&](const unsigned* mapped) {
        auto id = mirror.BeginLock(&value, 0, sizeof(value), false, false);
        mirror.CompleteLock(&value, id, true, mapped);
        mirror.CompleteUnlock(&value, mirror.CopyBeforeUnlock(&value), true);
    };
    write(&value);
    const auto old = mirror.Capture(&value, 0, sizeof(value));
    write(nullptr);
    Check(!mirror.Current(old.Identity()) && !mirror.Capture(&value, 0, sizeof(value)),
          "Unmirrored overlay write must invalidate the old revision");
    value = 6;
    write(&value);
    Check(old.Copy(0, &saved, sizeof(saved)) && saved == 5, "Invalidation mutated an outstanding snapshot");
    Check(mirror.Capture(&value, 0, sizeof(value)).Copy(0, &saved, sizeof(saved)) && saved == value,
          "A fresh world upload must be eligible after an overlay write");
}

void TestDynamicDiscard()
{
    world_buffer::Mirror mirror;
    unsigned value = 7;
    mirror.Create(&value, sizeof(value), false, true);
    auto upload = [&](bool discard) {
        const auto token = mirror.BeginLock(&value, 0, sizeof(value), false, discard);
        mirror.CompleteLock(&value, token, true, &value);
        mirror.CompleteUnlock(&value, mirror.CopyBeforeUnlock(&value), true);
    };
    upload(true);
    const auto first = mirror.Identity(&value);
    Check(first.buffer && mirror.Current(first), "Initial dynamic upload should be available");
    upload(true);
    upload(false);
    Check(!mirror.Current(first) && !mirror.Identity(&value).buffer && !mirror.BytesHeld(),
          "A repeatedly discarded buffer must not provide stale geometry");
    mirror.Create(&value, sizeof(value), false, true);
    upload(true);
    Check(mirror.Identity(&value).buffer && !mirror.Current(first), "Stream exclusion leaked across lifetimes");
    std::array<unsigned, 16385> large{};
    mirror.Create(large.data(), sizeof(large), false, true);
    auto token = mirror.BeginLock(large.data(), 0, 0, false, true);
    mirror.CompleteLock(large.data(), token, true, large.data());
    mirror.CompleteUnlock(large.data(), mirror.CopyBeforeUnlock(large.data()), true);
    Check(!mirror.Identity(large.data()).buffer, "Unbounded discard readback");
}

void TestStreamingStress()
{
    constexpr unsigned budget = 4 * 4096;
    world_buffer::Mirror mirror(budget);
    std::array<unsigned, 2048> data{};
    auto publish = [&](unsigned sequence) {
        data.fill(sequence);
        auto token = mirror.BeginLock(data.data(), 0, sizeof(data), false, true);
        mirror.CompleteLock(data.data(), token, true, data.data());
        auto unlocked = mirror.CopyBeforeUnlock(data.data());
        mirror.CompleteUnlock(data.data(), unlocked, true);
    };
    auto lifetime = mirror.Create(data.data(), sizeof(data));
    publish(1);
    std::atomic<bool> ready{false}, done{false};
    std::thread reader([&] {
        do
        {
            auto snapshot = mirror.Capture(data.data(), 4092, 8);
            if (!snapshot) continue;
            ready.store(true);
            std::this_thread::yield();
            unsigned pair[2]{};
            Check(snapshot.Copy(0, pair, sizeof(pair)) && pair[0] == pair[1], "Torn cross-page snapshot");
        } while (!done.load());
    });
    while (!ready.load()) std::this_thread::yield();
    for (unsigned i = 2; i <= 10000; ++i)
    {
        const auto old = mirror.Identity(data.data());
        if (i % 23 == 0)
        {
            mirror.DeviceReset();
            auto next = mirror.Create(data.data(), sizeof(data));
            mirror.Destroy(data.data(), lifetime);
            Check(next && next != lifetime && mirror.Lifetime(data.data()) == next, "Late destruction hit new buffer");
            lifetime = next;
        }
        publish(i);
        Check(!mirror.Current(old) && mirror.BytesHeld() <= budget, "Stale packet or exceeded page budget");
    }
    done.store(true);
    reader.join();
    mirror.Reset();
    Check(!mirror.BytesHeld(), "Leaked pages after stream teardown");
}

void TestNoisyFrames()
{
    for (unsigned scenario = 0; scenario < 3; ++scenario)
    {
        Selector choice;
        for (unsigned i = 0; i < 195; ++i)
        {
            const bool use = choice.Use(Pass::Alpha);
            double ms = 10;
            if (scenario == 0 && use)
                ms = i % 5 ? 8 : 19;
            if (scenario == 1)
                ms = 8 + i * 0.025;
            if (scenario == 2 && use)
                ms = 9.9;
            choice.FinishFrame(ms, 250);
        }
        Check(!choice.Use(Pass::Alpha), "Reject a tail regression, scene drift or a marginal difference");
    }

    for (double delta : {0.0, 0.1, 2.0})
    {
        Selector shadows;
        for (unsigned i=0; i<200; ++i)
        {
            const bool use = shadows.Use(Pass::Stencil);
            shadows.FinishFrame(use ? 10 + delta : 10, 100);
        }
        Check(shadows.Stable(Pass::Stencil) == (delta < 1), "Keep incumbent unless both comparisons lose");
    }

    for (bool slowStock : {true, false})
    {
        Selector selector;
        unsigned stock = 0;
        for (unsigned i = 0; i < 250; ++i)
        {
            const bool enabled = selector.Use(Pass::Stencil);
            Check(selector.StockShadowTrial() == !enabled, "Identify native half of automatic shadow comparison");
            if (!enabled) ++stock;
            if (i < 44) Check(enabled, "Shadow calibration starts on incumbent");
            selector.FinishFrame(enabled || !slowStock ? 3.6 : 5.6, 100);
        }
        Check(stock == (slowStock ? 16u : 88u), "Limit expensive stock shadow probes");
        for (unsigned i = 0; i < 4000; ++i)
        {
            if (!selector.Use(Pass::Stencil)) ++stock;
            selector.FinishFrame(3.6, 100);
        }
        Check(slowStock ? stock == 16 : stock > 88, "Retry only inconclusive probes after short cooldown");
    }

    {
        Selector selector;
        for (unsigned i = 0; i < 61; ++i)
        {
            const bool enabled = selector.Use(Pass::Stencil);
            selector.FinishFrame(enabled ? (i%6 == 0 ? 5.1 : 4.4) : 5.5, 50);
        }
        Check(selector.Use(Pass::Stencil), "Noisy baseline should not hide sustained two-pass cost");
    }

    Selector interrupted;
    for (unsigned i = 0; i < 230; ++i)
    {
        const bool use = interrupted.Use(Pass::World);
        interrupted.FinishFrame(i % 67 == 66 ? 1200 : use ? 6 : 10, 310);
    }
    interrupted.FinishFrame(0, 310);
    Check(!interrupted.Use(Pass::World), "Pauses must discard incomplete comparisons");
}

template <typename T, std::size_t N>
void Upload(world_buffer::Mirror& mirror, std::array<T, N>& data)
{
    mirror.Create(data.data(), sizeof(data));
    auto lock = mirror.BeginLock(data.data(), 0, sizeof(data), false, false);
    mirror.CompleteLock(data.data(), lock, true, data.data());
    auto unlock = mirror.CopyBeforeUnlock(data.data());
    mirror.CompleteUnlock(data.data(), unlock, true);
}

template <typename Index>
void TestDecode(D3DFORMAT format)
{
    using namespace world_buffer;
    Mirror mirror;
    std::array<Vertex, 6> vertices{};
    for (unsigned i = 0; i < vertices.size(); ++i)
        vertices[i].color = 0xabcdef00u + i;
    std::array<Index, 8> input{99, 1, 2, 3, 3, 4, 5, 5};
    Upload(mirror, vertices);
    Upload(mirror, input);
    Layout layout;
    layout.attributes = {{{0, 0, 12}, {0, 12, 4}, {0, 16, 8}}};
    const std::array<Stream, 2> streams{{{vertices.data(), 0, sizeof(Vertex)}, {}}};
    Mesh mesh;
    std::vector<Vertex> decoded;
    std::vector<std::uint16_t> indices;
    const auto checkDraw = [&](Draw draw) {
        return mesh.Capture(mirror, streams, layout, input.data(), format, draw) && mesh.Decode(decoded, indices);
    };
    Check(checkDraw({0, 1, 5, 1, 5, true}), "Capture exactly N+2 source indices with a nonzero base and offset");
    Check(indices == std::vector<std::uint16_t>{0, 1, 2, 1, 2, 2, 2, 2, 3, 2, 4, 3, 3, 4, 4},
          "Preserve winding across degenerate connectors");
    StaticMeshes cache;
    bool reused = true;
    Check(cache.Decode(mesh,decoded,indices,reused) && !reused, "Cold mesh");
    Check(cache.Decode(mesh,decoded,indices,reused) && reused, "Reused mesh");
    const auto previous = mesh.Identity();
    Upload(mirror, vertices);
    Check(checkDraw({0, 1, 5, 1, 5, true}) && previous != mesh.Identity(), "Recreated buffer at same address");
    Check(cache.Decode(mesh,decoded,indices,reused) && !reused, "Recreated buffer invalidates mesh");
    Check(decoded.size() == 5 && decoded[0].color == vertices[1].color, "Preserve vertex attributes");
    Check(checkDraw({0, 1, 5, 1, 2, false}) && indices == std::vector<std::uint16_t>{0, 1, 2, 2, 3, 4},
          "Triangle lists remain in order");
    Check(!checkDraw({0, 1, 5, 2, 5, true}), "Reject an out-of-bounds strip");
    input[4] = (std::numeric_limits<Index>::max)();
    Upload(mirror, input);
    Check(!checkDraw({0, 1, 5, 1, 5, true}), "Unsupported strip restart indices must fall back");
}
} // namespace

int main()
{
    TestStaticRuns();
    TestGainMeter();
    TestSplitDecisions();
    TestCacheWarmup();
    TestPacketRetirement();
    TestDependentTuning();
    TestEarlyReplayState();
    TestNoisyFrames();
    TestDeviceReset();
    TestOverlayInvalidation();
    TestDynamicDiscard();
    TestStreamingStress();
    TestDecode<std::uint16_t>(D3DFMT_INDEX16);
    TestDecode<std::uint32_t>(D3DFMT_INDEX32);
}
