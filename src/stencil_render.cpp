#include "stencil_render.h"
#include "stencil_d3d9.h"
#include "performance_mode.h"

namespace stencil
{
namespace
{
constexpr std::uintptr_t nativeRenderVolumes = 0x710D50;
constexpr std::uintptr_t afterSecondPass = 0x711513;
constexpr std::uintptr_t nativeSetRwState = 0x7FE420;
constexpr std::uintptr_t nativeGetRwState = 0x7FD810;
constexpr unsigned minimumVertices = 1024;
bool opaqueVolumeFastPath = false;

enum RenderState
{
    TextureRaster = 1,
    VertexAlphaEnable = 12
};

struct ImmediatePipelines
{
    const void* transform;
    const void* triangles;
    const void* otherRenderPipelines[5];
    const void* platformTransform;
    const void* platformTriangles;
};

static_assert(offsetof(ImmediatePipelines, platformTransform) == 0x1C);

bool HasLargeBatch(const ShadowObject* volume) noexcept
{
    unsigned total = 0;
    for (; volume; volume = volume->next)
    {
        const auto count = static_cast<int>(volume->count);
        if (count > 0)
            total += static_cast<unsigned>(count / 3 * 3);
        if (total >= minimumVertices)
            return true;
    }
    return false;
}

bool __cdecl RenderSinglePass(const std::uint32_t* color) noexcept
{
    if (!performance::IsEnabled())
        return false;

    using FlushStates = void(__cdecl*)();
    using SetRwState = int(__cdecl*)(int state, void* value);
    using GetRwState = int(__cdecl*)(int state, void* value);
    using Transform = void*(__cdecl*)(ImmediateVertex*, unsigned, const void*, unsigned);
    using RenderTriangles = int(__cdecl*)(int primitive);
    using Im3DEnd = int(__cdecl*)();

    const auto* scene = *reinterpret_cast<const ShadowObject* const*>(0xC6A16C);
    auto* device = *reinterpret_cast<IDirect3DDevice9* const*>(0xC97C28);
    const auto* engine = *reinterpret_cast<const std::byte* const*>(0xC97B24);
    const auto pipelineOffset = *reinterpret_cast<const unsigned*>(0xC9C078);
    if (!device || !engine || !pipelineOffset || !color || *color != 0xFF000000u || !HasLargeBatch(scene))
        return false;

    const auto& pipelines = *reinterpret_cast<const ImmediatePipelines*>(engine + pipelineOffset);
    if (!pipelines.transform || !pipelines.triangles || pipelines.transform != pipelines.platformTransform ||
        pipelines.triangles != pipelines.platformTriangles)
        return false;

    const auto setState = *reinterpret_cast<const SetRwState*>(engine + 0x20);
    const auto getState = *reinterpret_cast<const GetRwState*>(engine + 0x24);

    // The stock pass enqueues its first-face state in RenderWare. Apply it
    // before temporarily overriding device states outside RenderWare's cache.
    reinterpret_cast<FlushStates>(0x7FC200)();
    {
        TwoSidedStencil state(*device);
        if (!state.Enable())
            return false;

        VolumeRasterState raster(*device);
        const void* texture{};
        int vertexAlpha{};
        // With a null raster and vertex alpha already enabled, Im3D leaves
        // the cached blend and alpha-test states alone during submission.
        if (opaqueVolumeFastPath && setState == reinterpret_cast<SetRwState>(nativeSetRwState) &&
            getState == reinterpret_cast<GetRwState>(nativeGetRwState) &&
            getState(TextureRaster, &texture) && !texture &&
            getState(VertexAlphaEnable, &vertexAlpha) && vertexAlpha == TRUE)
            raster.EnableForOpaqueVolumes();

        auto* vertices = reinterpret_cast<ImmediateVertex*>(0xC4D958);
        auto& vertexCount = *reinterpret_cast<unsigned*>(0xC4B950);
        auto& indexCount = *reinterpret_cast<unsigned*>(0xC4B954);
        indexCount = 0;
        SubmitVolumes(scene, vertices, *color, [&](unsigned count) {
            vertexCount = count;
            setState(TextureRaster, nullptr);
            reinterpret_cast<void(__cdecl*)()>(0x541330)(); // Native flush callback
            if (reinterpret_cast<Transform>(0x7EF450)(vertices, count, nullptr, 0x18))
            {
                // The native index buffer is [0, 1, 2, ...]. Both RenderWare
                // entry points feed the same triangle-list pipeline.
                reinterpret_cast<RenderTriangles>(0x7EF6B0)(3);
                reinterpret_cast<Im3DEnd>(0x7EF520)();
            }
        });
        vertexCount = 0;
    }

    // Match the RenderWare state left by the second stock pass.
    setState(23, reinterpret_cast<void*>(8)); // rwRENDERSTATESTENCILZFAIL, DECR
    setState(20, reinterpret_cast<void*>(2)); // rwRENDERSTATECULLMODE, back
    return true;
}
} // namespace

void EnableOpaqueVolumeFastPath() noexcept
{
    opaqueVolumeFastPath = true;
}

__declspec(naked) void RenderVolumesHook()
{
    __asm
    {
        push dword ptr [esp+4]
        call RenderSinglePass
        add esp, 4
        test al, al
        jnz drawn
        jmp dword ptr [nativeRenderVolumes]
    drawn:
     // Both stock calls leave one cdecl argument on the stack here.
        add esp, 4
        jmp dword ptr [afterSecondPass]
    }
}
} // namespace stencil
