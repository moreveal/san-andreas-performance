#include "stencil.h"
#include "stencil_d3d9.h"
#include "stencil_render.h"
#include "shadow_topology.h"
#include "rw_cpu.h"
#include "samp_order.h"
#include "attachment_mask.h"
#include "render_cache.h"
#include "weather_emission.h"
#include "world_packets/device_route.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

namespace
{
using namespace stencil;

void Require(bool pass, const char* message)
{
    if (!pass)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void TestOpaqueAlpha()
{
    Require(AlphaTestAcceptsOpaque(D3DCMP_GREATEREQUAL, 2), "An opaque shadow must pass the usual alpha test");
    Require(AlphaTestAcceptsOpaque(D3DCMP_GREATER, 128),
            "An opaque shadow must pass a strict midrange alpha test");
    Require(!AlphaTestAcceptsOpaque(D3DCMP_GREATER, 255), "Keep an alpha test that rejects opaque shadows");
    Require(!AlphaTestAcceptsOpaque(D3DCMP_GREATEREQUAL, 255), "Keep an alpha test at the quantization edge");
    Require(!AlphaTestAcceptsOpaque(D3DCMP_LESSEQUAL, 128), "Keep an alpha test with an upper threshold");
}

void TestD3DForwarders()
{
    using world_packets::device_route::ForwardingLength;
    IDirect3DDevice9* device = nullptr;
    auto** target = &device;
    auto query =
        std::array<unsigned char, 19>{0xa1, 0, 0, 0, 0, 0x8b, 0x08, 0x89, 0x44, 0x24, 0x04, 0x8b, 0x01, 0xff, 0xe0};
    std::memcpy(query.data() + 1, &target, sizeof(target));
    Require(ForwardingLength(query.data(), target, 0) == 15, "Recognize a mov and jmp through QueryInterface");

    auto draw = query;
    const unsigned char drawTail[]{0xff, 0xa1, 0x48, 0x01, 0x00, 0x00};
    std::memcpy(draw.data() + 11, drawTail, sizeof(drawTail));
    Require(ForwardingLength(draw.data(), target, 82) == 17, "Recognize a direct jump to DrawIndexedPrimitive");
    Require(!ForwardingLength(draw.data(), target, 81), "Reject a proxy that invokes a different method");

    auto modified = query;
    modified[13] = 0x90;
    Require(!ForwardingLength(modified.data(), target, 0), "Reject extra instructions in a proxy");
    IDirect3DDevice9* otherDevice = nullptr;
    Require(!ForwardingLength(query.data(), &otherDevice, 0), "Reject a proxy that changes its device source");
}

void TestWeatherEmission()
{
    for (const unsigned fps : {30u, 60u, 144u, 480u, 960u})
    {
        weather::EmissionClock clock;
        unsigned emitted = 0;
        for (unsigned frame = 0; frame < fps * 10; ++frame)
            emitted += clock.Advance(50.0f / static_cast<float>(fps));
        Require(emitted >= 299 && emitted <= 300, "Weather emission must follow elapsed game time");
    }
    weather::EmissionClock clock;
    Require(!clock.Advance(0.0f), "A paused game must not advance weather emission");
    Require(clock.Advance(3.0f), "A slow frame must keep the native emission");
    Require(!clock.Advance(0.75f), "A slow frame must not leave an emission burst queued");
    clock.Reset();
    Require(!clock.Advance(0.75f), "Reset must drop the previous weather phase");
}

void TestOrder()
{
    EdgeIndex index;
    std::array<Edge, 4096> linear{}, indexed{};
    std::mt19937 random(42);
    for (unsigned mesh = 0; mesh < 80; ++mesh)
    {
        index.Reset();
        std::uint16_t original = 0, optimized = 0;
        for (unsigned i = 0; i < 3500; ++i)
        {
            const Edge edge{static_cast<std::uint16_t>(random() % 64), static_cast<std::uint16_t>(random() % 64)};
            Require(ToggleLinear(linear.data(), original, edge) == index.Toggle(indexed.data(), optimized, edge),
                    "Different edge index");
            Require(original == optimized && std::equal(linear.begin(), linear.begin() + original, indexed.begin()),
                    "Different oriented edge order");
        }
    }
}

void TestSaturation()
{
    EdgeIndex index;
    index.Reset();
    std::array<Edge, 16384> linear{}, indexed{};
    std::uint16_t original = 0, optimized = 0;
    for (std::uint16_t i = 0; i < 13000; ++i)
    {
        const Edge edge{0, i};
        ToggleLinear(linear.data(), original, edge);
        index.Toggle(indexed.data(), optimized, edge);
    }
    for (unsigned i = 13000; i-- > 0;)
    {
        const Edge reverse{static_cast<std::uint16_t>(i), 0};
        Require(ToggleLinear(linear.data(), original, reverse) == index.Toggle(indexed.data(), optimized, reverse),
                "Different fallback removal");
    }
    Require(original == 0 && optimized == 0, "Fallback did not remove every edge");
}

void TestSides()
{
    const std::array<Edge, 2> edges{{{0, 1}, {1, 0}}};
    const std::array<Vec3, 2> world{{{1, 2, 3}, {4, 5, 6}}};
    std::array<Vec3, 13> output{};
    const Vec3 extrude{10, 20, 30};
    Require(BuildSides(edges.data(), 2, world.data(), extrude, output.data(), 6) == 0,
            "Stock vertex capacity is a strict limit");
    Require(BuildSides(edges.data(), 2, world.data(), extrude, output.data(), 7) == 6,
            "First silhouette quad was not emitted");
    const std::array<Vec3, 6> expected{{{1, 2, 3}, {4, 5, 6}, {11, 22, 33}, {4, 5, 6}, {14, 25, 36}, {11, 22, 33}}};
    for (unsigned i = 0; i < expected.size(); ++i)
        Require(output[i].x == expected[i].x && output[i].y == expected[i].y && output[i].z == expected[i].z,
                "Wrong side geometry or winding");
    Require(BuildSides(edges.data(), 2, world.data(), extrude, output.data(), 13) == 12,
            "Second silhouette quad was not emitted");
}

void TestShadowTopology()
{
    ShadowTopology cache;
    std::vector<Vec3> input(ShadowTopology::limit), output(input.size());
    const auto verify = [&] {
        const auto count = cache.Compact(input.data(), static_cast<unsigned>(input.size()), output.data());
        for (unsigned i = 0; i < input.size(); ++i)
        {
            const auto j = cache.Indices()[i];
            Require(j < count && !std::memcmp(&input[i], &output[j], sizeof(Vec3)), "Shadow index mismatch");
        }
        return count;
    };
    Require(verify() == 1, "Duplicate vertices");
    for (unsigned i = 0; i < input.size(); ++i)
        input[i].x = static_cast<float>(i);
    Require(verify() == input.size(), "Full index range");
    input.resize(6);
    input[3] = input[1];
    input[5] = input[2];
    Require(verify() == 4, "Quad winding");
    for (auto& v : input) v.y += 15;
    Require(verify() == 4, "Moving vertices");
    input[5].z = -0.f;
    Require(verify() == 5, "Split a shared vertex on bit change");
    Require(!cache.Compact(nullptr, 65535, nullptr), "Index overflow");
}

void TestVolumeBatches()
{
    std::array<Vec3, 2 * kSubmitVertices + 8> positions;
    for (unsigned i = 0; i < positions.size(); ++i)
        positions[i] = {static_cast<float>(i), 2.0f, 3.0f};

    ShadowObject second{};
    second.vertices = positions.data() + 9;
    second.count = static_cast<unsigned>(positions.size()) - 9;
    ShadowObject empty{};
    empty.next = &second;
    ShadowObject first{};
    first.vertices = positions.data();
    first.count = 9;
    first.next = &empty;

    std::array<ImmediateVertex, kSubmitVertices> scratch{};
    unsigned consumed = 0;
    unsigned batches = 0;
    constexpr std::uint32_t color = 0xFF000000u;
    SubmitVolumes(&first, scratch.data(), color, [&](unsigned count) {
        ++batches;
        Require(count == (batches < 3 ? kSubmitVertices : 6), "Unexpected shadow batch size");
        for (unsigned i = 0; i < count; ++i)
        {
            const auto& vertex = scratch[i];
            Require(vertex.color == color && vertex.position.x == static_cast<float>(consumed + i) &&
                        vertex.position.y == 2.0f && vertex.position.z == 3.0f,
                    "Shadow geometry or winding changed across batches");
        }
        consumed += count;
    });
    Require(batches == 3 && consumed == positions.size() - 2, "Incomplete shadow triangle submitted");
}
void TestRenderCaches()
{
    render_cache::ResourceSet resources;
    std::array<unsigned, render_cache::ResourceSet::slots / 2 + 1> keys{};
    for (unsigned i = 0; i + 1 < keys.size(); ++i)
    {
        Require(resources.Find(&keys[i], true), "Resource insertion");
        Require(resources.Find(&keys[i], true), "Repeated geometry resource");
    }
    Require(resources.size == keys.size() - 1 && !resources.Find(&keys.back(), true), "Bounded watch");
    for (unsigned i = 0; i + 1 < keys.size(); ++i)
        Require(resources.Find(&keys[i], false), "Resource collision lost a dependency");
    resources.Clear();
    Require(!resources.Find(keys.data(), false) && resources.size == 0, "Watch reset");

    render_cache::TextureChecks checks;
    unsigned queries = 0;
    auto valid = [&] { ++queries; return true; };
    auto rejected = [&] { ++queries; return false; };
    Require(checks.Accept(nullptr, valid) && !queries, "No descriptor for empty material");
    Require(!checks.Accept(&keys[0], rejected) && !checks.Accept(&keys[0], rejected), "Failed queries must retry");
    Require(checks.Accept(&keys[0], valid) && checks.Accept(&keys[0], valid) && queries == 3, "Shared texture");
    Require(!render_cache::TextureChecks{}.Accept(&keys[0], rejected), "Descriptor reused across passes");

    render_cache::TextBuckets<8> buckets;
    std::array<unsigned, 8> values{};
    bool hit{};
    auto find = [&](unsigned key) {
        return buckets.Lookup(0, [&](unsigned i) { return values[i] != 0; },
                              [&](unsigned i) { return values[i] == key; }, hit);
    };
    for (unsigned key = 1; key <= 4; ++key)
    {
        const auto i = find(key);
        Require(!hit && !values[i], "Text collision evicted another label");
        values[i] = key;
    }
    for (unsigned key = 1; key <= 4; ++key)
        Require(values[find(key)] == key && hit, "Text cache full-key match");
    values[0] = 0;
    Require(find(4) == 3 && hit, "Lookup after font invalidation");
    Require(find(5) == 0 && !hit, "Free text slot not reused");
    values[0] = 5;
    const auto first = find(6);
    Require(!hit && first < 4 && find(7) != first, "Text victims rotate within one bucket");
}
} // namespace

int main()
{
    std::array<rw_cpu::Node, 67> nodes{};
    for (int i = 0; i < 67; ++i) nodes[i].id = (i * 13) % 31;
    for (int n = 0; n <= 67; ++n)
        for (int id = -1; id < 33; ++id)
        {
            int expected = -1;
            for (int j = 0; j < n; ++j)
                if (nodes[j].id == id) { expected = j; break; }
            Require(rw_cpu::FindNode(nodes.data(), n, id) == expected, "Hierarchy lookup");
        }
    std::array<unsigned, 17> src{}, dst{};
    for (unsigned i=0; i<17; ++i) { src[i]=0x7fc00000+i; dst[i]=i; }
    rw_cpu::CopyBasis(dst.data()+1, src.data()+1);
    for (unsigned i=0; i<17; ++i)
        Require(dst[i]==(i%4 ? src[i] : i), "Matrix bits and destination flags");
    static_assert(!samp_objects::UseRadix(127, 60));
    static_assert(!samp_objects::UseRadix(1000, 2));
    static_assert(samp_objects::UseRadix(1000, 400));
    std::mt19937 generator(42);
    for (unsigned count : {128u, 257u, 512u, samp_objects::maxObjects})
        for (unsigned mask : {0u, 7u, 0xFFFFFFFFu})
        {
            std::vector<std::uint64_t> keys(count);
            for (unsigned i = 0; i < count; ++i)
                keys[i] = (std::uint64_t(generator() & mask) << 32) | i;
            auto expected = keys;
            std::sort(expected.begin(), expected.end());
            samp_objects::SortDense(keys.data(), count);
            Require(keys == expected, "Stable object distance order");
        }
    alignas(16) std::array<unsigned, 11> flags{};
    for (unsigned mask = 0; mask < 1024; ++mask)
    {
        for (unsigned i = 0; i < 10; ++i)
            flags[i + 1] = (mask & (1u << i)) ? (i % 2 ? 0x80000000u : 0x10000u) : 0;
        Require(samp_objects::AttachmentMask(flags.data() + 1) == mask, "Attachment slot mask");
    }
    TestRenderCaches();
    TestOrder();
    TestSaturation();
    TestSides();
    TestShadowTopology();
    TestVolumeBatches();
    TestOpaqueAlpha();
    TestD3DForwarders();
    TestWeatherEmission();
}
