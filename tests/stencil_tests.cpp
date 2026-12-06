#include "stencil.h"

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
}

int main()
{
    TestOrder();
    TestSaturation();
    TestSides();
}
