#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace world_packets
{
struct ReplayInputs
{
    std::vector<std::uint32_t> words;
    unsigned draws = 0;

    bool operator==(const ReplayInputs& other) const noexcept
    {
        return draws == other.draws && words == other.words;
    }
};

// RenderWare keeps pending and applied D3D state separately. Queue tails
// contain old entries and must not make an otherwise identical state miss.
struct RenderWareState
{
    struct Region
    {
        std::uintptr_t address;
        std::size_t size;
    };
    static constexpr Region regions[]{
        {0x8E2418, 16},    // Saturated ambient light
        {0x8E2440, 20},    // FVF, declaration, shaders and indices
        {0x8E24D0, 64},    // World transform scratch
        {0x8E2538, 68},    // Surface material scratch
        {0xC97BD8, 32},    // Vertex streams
        {0xC97C68, 4},     // Identity world transform flag
        {0xC98070, 64},    // Last world transform
        {0xC980F8, 0xA44}, // Texture-stage cache, samplers, last material
        {0xC98E88, 0xDF8}, // Applied and pending render state, applied stage state
        {0xC9A4C0, 0x128}, // RenderWare state and last material ambient
        {0xC9A5F4, 16},    // Last surface properties
        {0xC9BC48, 4},     // Pipeline execution result
    };
    // Include only the live prefixes. Leave unused entries at their current values.
    unsigned renderCount = 0, stageCount = 0;
    std::array<std::uint32_t, 210> renderQueue{};
    std::array<std::uint32_t, 264 * 2> stageQueue{};
    std::array<std::byte,
               []() constexpr {
                   std::size_t total = 0;
                   for (const auto& region : regions)
                       total += region.size;
                   return total;
               }()>
        bytes{};

    template <class Memory>
    bool Read(Memory&& at) noexcept
    {
        std::memcpy(&renderCount, at(0xC9A5EC), sizeof(renderCount));
        std::memcpy(&stageCount, at(0xC9A5F0), sizeof(stageCount));
        if (renderCount > renderQueue.size() || stageCount > stageQueue.size() / 2)
            return false;
        std::memcpy(renderQueue.data(), at(0xC98B40), renderCount * sizeof(std::uint32_t));
        std::memcpy(stageQueue.data(), at(0xC99C80), stageCount * 2 * sizeof(std::uint32_t));
        std::size_t offset = 0;
        for (const auto& region : regions)
        {
            std::memcpy(bytes.data() + offset, at(region.address), region.size);
            offset += region.size;
        }
        return true;
    }

    template <class Memory>
    void Restore(Memory&& at) const noexcept
    {
        std::size_t offset = 0;
        for (const auto& region : regions)
        {
            std::memcpy(at(region.address), bytes.data() + offset, region.size);
            offset += region.size;
        }
        std::memcpy(at(0xC98B40), renderQueue.data(), renderCount * sizeof(std::uint32_t));
        std::memcpy(at(0xC99C80), stageQueue.data(), stageCount * 2 * sizeof(std::uint32_t));
        std::memcpy(at(0xC9A5EC), &renderCount, sizeof(renderCount));
        std::memcpy(at(0xC9A5F0), &stageCount, sizeof(stageCount));
    }

    bool operator==(const RenderWareState& other) const noexcept
    {
        return renderCount == other.renderCount && stageCount == other.stageCount && bytes == other.bytes &&
               !std::memcmp(renderQueue.data(), other.renderQueue.data(), renderCount * sizeof(std::uint32_t)) &&
               !std::memcmp(stageQueue.data(), other.stageQueue.data(), stageCount * 2 * sizeof(std::uint32_t));
    }
};
// A device failure after submission cannot safely draw the same group again.
template <class Play, class Commit>
bool SubmitEarlyReplay(Play&& play, Commit&& commit) noexcept
{
    bool started = false;
    play(started);
    if (started)
        commit();
    return started;
}
} // namespace world_packets
