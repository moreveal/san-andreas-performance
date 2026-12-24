#include "features.h"
#include "profile.h"
#include "stencil_render.h"
#include "stencil_d3d9.h"
#include "shadow_topology.h"
#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#include "frame_cost.h"
#include "benchmark_runtime.h"
#endif
#include "performance_mode.h"
#include "frame_tuning.h"

#include <cstring>
#include <memory>
#include <vector>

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
bool packedVolumeFastPath = false;
bool indexedVolumes = false;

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

template <class T>
struct Release
{
    void operator()(T* value) const noexcept
    {
        value->Release();
    }
};

bool DrawPackedVolumes(IDirect3DDevice9& device, const ShadowObject* scene, unsigned& submitted) noexcept
{
    thread_local bool submitting = false;
    if (submitting)
        return false;
    struct Submission
    {
        explicit Submission(bool& value) noexcept : active(value)
        {
            active = true;
        }
        ~Submission()
        {
            active = false;
        }
        bool& active;
    } submission(submitting);

    D3DCAPS9 caps{};
    DWORD blend{}, indexed{};
    if (FAILED(device.GetDeviceCaps(&caps)) || FAILED(device.GetRenderState(D3DRS_VERTEXBLEND, &blend)) ||
        blend != D3DVBF_DISABLE || FAILED(device.GetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, &indexed)) || indexed)
        return false;

    // Position is the only vertex input read by this stencil pass. Group
    // direct draws on native batch boundaries so a failed draw can resume
    // with the stock path at the first triangle that has not been submitted.
    const unsigned perDraw =
        ((std::min)(static_cast<unsigned>(caps.MaxPrimitiveCount), 65532u / 3) * 3 / kSubmitVertices) * kSubmitVertices;
    if (!perDraw)
        return false;
    constexpr unsigned scratchLimit = 1024 * 1024;
    unsigned count = 0;
    for (auto* volume = scene; volume; volume = volume->next)
    {
        const auto vertices = static_cast<int>(volume->count);
        if (vertices <= 0)
            continue;
        const auto complete = static_cast<unsigned>(vertices / 3 * 3);
        if (complete > scratchLimit - count || (complete && !volume->vertices))
            return false;
        count += complete;
    }
    if (count < minimumVertices)
        return false;

#ifdef SAP_BENCHMARK
    const auto beforeBatch = sap_cost::clock.active;
    struct RestorePhase
    {
        sap_cost::Phase old;
        ~RestorePhase() { if (sap_benchmark::Detailed()) sap_cost::Mark(old); }
    } restore{beforeBatch};
    if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::ShadowCopy);
#endif
    thread_local std::vector<Vec3> packed;
    try
    {
        packed.resize(count);
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
    auto* destination = packed.data();
    for (auto* volume = scene; volume; volume = volume->next)
    {
        const auto vertices = static_cast<int>(volume->count);
        if (vertices >= 3)
        {
            const auto complete = static_cast<unsigned>(vertices / 3 * 3);
            std::memcpy(destination, volume->vertices, complete * sizeof(Vec3));
            destination += complete;
        }
    }

    IDirect3DVertexDeclaration9* decl = nullptr;
    IDirect3DVertexBuffer9* stream = nullptr;
    UINT offset{}, stride{}, frequency{};
    DWORD fvf{};
    if (FAILED(device.GetVertexDeclaration(&decl)))
        return false;
    const std::unique_ptr<IDirect3DVertexDeclaration9, Release<IDirect3DVertexDeclaration9>> layout(decl);
    if (FAILED(device.GetFVF(&fvf)) || FAILED(device.GetStreamSourceFreq(0, &frequency)) || frequency != 1 ||
        FAILED(device.GetStreamSource(0, &stream, &offset, &stride)))
        return false;
    const std::unique_ptr<IDirect3DVertexBuffer9, Release<IDirect3DVertexBuffer9>> retained(stream);
    // Indexed UP clears both stream 0 and the index binding. Save both
    // through the original device, and never hold either across frames.
    IDirect3DIndexBuffer9* previousIndices = nullptr;
    thread_local std::array<ShadowTopology, 4> layouts;
    thread_local std::vector<Vec3> compact;
    const bool savedIndices = indexedVolumes && caps.MaxVertexIndex >= perDraw - 1 &&
                       SUCCEEDED(device.GetIndices(&previousIndices));
    bool indexedPath = savedIndices;
    const std::unique_ptr<IDirect3DIndexBuffer9, Release<IDirect3DIndexBuffer9>> keepIndices(previousIndices);
    if (FAILED(device.SetFVF(D3DFVF_XYZ)))
        return false;

    // Match the conventional Im3D state changes through its own cache.
    using WorldMatrix = int(__cdecl*)(const void*);
    using RenderState = int(__cdecl*)(int, int);
    using TextureStage = int(__cdecl*)(int, int, int);
    reinterpret_cast<WorldMatrix>(0x7FA520)(nullptr);
    const auto rwSet = reinterpret_cast<RenderState>(0x7FC2D0);
    rwSet(D3DRS_LIGHTING, FALSE);
    rwSet(D3DRS_NORMALIZENORMALS, FALSE);
    rwSet(D3DRS_CLIPPING, TRUE);
    const auto rwStage = reinterpret_cast<TextureStage>(0x7FC340);
    rwStage(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    rwStage(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    rwStage(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    rwStage(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    reinterpret_cast<void(__cdecl*)()>(0x7FC200)();

    while (submitted < count)
    {
        const auto batch = (std::min)(perDraw, count - submitted);
#ifdef SAP_BENCHMARK
        if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::ShadowPack);
#endif
        bool drawn = false;
        const unsigned slot = submitted / perDraw;
        if (indexedPath && slot < layouts.size() && batch >= minimumVertices)
        {
            try
            {
                compact.resize(batch);
                auto& topology = layouts[slot];
                const auto unique = topology.Compact(packed.data() + submitted, batch, compact.data());
                if (unique && unique * 3 <= batch * 2)
                {
#ifdef SAP_BENCHMARK
                    if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::ShadowDraw);
#endif
                    drawn = SUCCEEDED(device.DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, unique, batch / 3,
                        topology.Indices(), D3DFMT_INDEX16, compact.data(), sizeof(Vec3)));
                    if (!drawn)
                        indexedPath = false;
#ifdef SAP_BENCHMARK
                    if (drawn)
                    {
                        static const bool observed = [] { sap_benchmark::BootMarker("shadow_indexed"); return true; }();
                        (void)observed;
                    }
#endif
                }
            }
            catch (const std::bad_alloc&)
            {
                indexedPath = false;
            }
        }
#ifdef SAP_BENCHMARK
        if (sap_benchmark::Detailed()) sap_cost::Mark(sap_cost::ShadowDraw);
#endif
        if (!drawn && FAILED(device.DrawPrimitiveUP(D3DPT_TRIANGLELIST, batch / 3, packed.data() + submitted, sizeof(Vec3))))
            break;
        submitted += batch;

        // The recognized callback is either empty or advances the batch counter.
        for (unsigned i = 0; i < batch; i += kSubmitVertices)
            reinterpret_cast<void(__cdecl*)()>(0x541330)();
    }
    if (fvf)
        device.SetFVF(fvf);
    else
        device.SetVertexDeclaration(decl);
    if (savedIndices)
        device.SetIndices(previousIndices);
    device.SetStreamSource(0, stream, offset, stride);
    return submitted == count;
}

bool __cdecl RenderSinglePass(const std::uint32_t* color) noexcept
{
    SAP_TIME(Stencil);
    if (!performance::IsEnabled() ||
        (!frame_tuning::MayProbe(frame_tuning::Pass::Stencil) &&
         (!packedVolumeFastPath || !frame_tuning::MayProbe(frame_tuning::Pass::StencilPacked))))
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
    const bool useImmediate = frame_tuning::Use(frame_tuning::Pass::Stencil);
    const bool usePacked = packedVolumeFastPath && frame_tuning::Use(frame_tuning::Pass::StencilPacked);
    if (!useImmediate && !usePacked)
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
            getState == reinterpret_cast<GetRwState>(nativeGetRwState) && getState(TextureRaster, &texture) &&
            !texture && getState(VertexAlphaEnable, &vertexAlpha) && vertexAlpha == TRUE)
        {
            raster.EnableForOpaqueVolumes();
            if (raster.PositionOnly()) features::UsedOnce(features::Opaque);
        }

        auto* vertices = reinterpret_cast<ImmediateVertex*>(0xC4D958);
        auto& vertexCount = *reinterpret_cast<unsigned*>(0xC4B950);
        auto& indexCount = *reinterpret_cast<unsigned*>(0xC4B954);
        indexCount = 0;
        unsigned submitted = 0;
        const bool packed = usePacked && raster.PositionOnly() && DrawPackedVolumes(*device, scene, submitted);
        if (packed)
            features::UsedOnce(features::Packed);
        if (!packed && !useImmediate && !submitted)
            return false;
        if (!packed)
        {
            SubmitVolumes(
                scene, vertices, *color,
                [&](unsigned count) {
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
                },
                submitted);
        }
        vertexCount = 0;
    }

    features::UsedOnce(features::Stencil);
    // Match the RenderWare state left by the second stock pass.
    setState(23, reinterpret_cast<void*>(8)); // rwRENDERSTATESTENCILZFAIL, DECR
    setState(20, reinterpret_cast<void*>(2)); // rwRENDERSTATECULLMODE, back
    return true;
}
} // namespace

void EnableOpaqueVolumeFastPath(bool allowPackedVolumes, bool indexed) noexcept
{
    indexedVolumes = indexed;
    opaqueVolumeFastPath = true;
    features::Set(features::Opaque);
    packedVolumeFastPath = allowPackedVolumes;
    if (allowPackedVolumes)
        features::Set(features::Packed);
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
