#include "stencil.h"
#include "stencil_render.h"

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
            const Edge edge{static_cast<std::uint16_t>(random() % 64),
                            static_cast<std::uint16_t>(random() % 64)};
            Require(ToggleLinear(linear.data(), original, edge) ==
                    index.Toggle(indexed.data(), optimized, edge), "Different edge index");
            Require(original == optimized &&
                    std::equal(linear.begin(), linear.begin() + original, indexed.begin()),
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
        Require(ToggleLinear(linear.data(), original, reverse) ==
                index.Toggle(indexed.data(), optimized, reverse), "Different fallback removal");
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
    const std::array<Vec3, 6> expected{{
        {1, 2, 3}, {4, 5, 6}, {11, 22, 33}, {4, 5, 6}, {14, 25, 36}, {11, 22, 33}
    }};
    for (unsigned i = 0; i < expected.size(); ++i)
        Require(output[i].x == expected[i].x && output[i].y == expected[i].y &&
                output[i].z == expected[i].z, "Wrong side geometry or winding");
    Require(BuildSides(edges.data(), 2, world.data(), extrude, output.data(), 13) == 12,
            "Second silhouette quad was not emitted");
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
            Require(vertex.color == color &&
                    vertex.position.x == static_cast<float>(consumed + i) &&
                    vertex.position.y == 2.0f && vertex.position.z == 3.0f,
                    "Shadow geometry or winding changed across batches");
        }
        consumed += count;
    });
    Require(batches == 3 && consumed == positions.size() - 2, "Incomplete shadow triangle submitted");
}
}

int main()
{
    TestOrder();
    TestSaturation();
    TestSides();
    TestVolumeBatches();
}
