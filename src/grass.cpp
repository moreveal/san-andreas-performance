#include "features.h"
#include "profile.h"

#include "grass.h"
#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#define SAP_GRASS_STAGE(stage) do { static const bool noted = [] { sap_benchmark::BootMarker(stage); return true; }(); (void)noted; } while (0)
#else
#define SAP_GRASS_STAGE(stage) ((void)0)
#endif

#include "performance_mode.h"
#include "frame_tuning.h"
#include "world_assets.h"
#include "world_layer.h"
#include "world_packets/buffer_capture.h"
#include "world_packets/device_route.h"
#include "world_packets/geometry_decode.h"
#include "grass_vertex_shader.h"

#include <xmmintrin.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <tuple>

namespace grass
{
namespace
{
namespace assets = world_layer::assets;
namespace route = world_packets::device_route;

constexpr auto kGrass = assets::Pass::Grass;
constexpr unsigned kPaletteSize = 32;
constexpr unsigned kRegistersPerBlade = 5;
constexpr unsigned kFogRegister = kPaletteSize * kRegistersPerBlade;
constexpr unsigned kShaderRegisters = kFogRegister + 1;
constexpr unsigned kMaxVertices = 512;
constexpr unsigned kMaxTriangles = 1024;
// Let the timed selector assess a full palette before excluding smaller scenes.
constexpr unsigned kStartBatching = kPaletteSize;
constexpr unsigned kKeepBatching = kPaletteSize / 2;
constexpr DWORD kVertexFormat = D3DFVF_XYZB1 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_DIFFUSE | D3DFVF_TEX1;

template <class T>
T Read(const void* object, std::size_t offset = 0) noexcept
{
    return *reinterpret_cast<const T*>(static_cast<const std::byte*>(object) + offset);
}

template <class T>
T Game(std::uintptr_t address) noexcept
{
    return Read<T>(reinterpret_cast<const void*>(address));
}

template <std::uintptr_t Address, class Result, class... Args>
Result Native(Args... args) noexcept
{
    return reinterpret_cast<Result(__cdecl*)(Args...)>(Address)(args...);
}

template <class T>
struct Release
{
    void operator()(T* object) const noexcept
    {
        object->Release();
    }
};
template <class T>
using Com = std::unique_ptr<T, Release<T>>;

struct Vertex
{
    float position[3];
    DWORD matrixIndex;
    DWORD diffuse;
    float uv[2];
};

struct Mesh
{
    unsigned indexCount, minVertex;
    const void* material;
    unsigned alpha;
    const void* shader;
    int baseVertex;
    unsigned vertexCount, startIndex, triangleCount;
};
static_assert(sizeof(Mesh) == 36);

struct Draw
{
    const void* geometry{};
    const void* entry{};
    IDirect3DVertexBuffer9* source{};
    IDirect3DIndexBuffer9* indices{};
    IDirect3DVertexDeclaration9* layout{};
    unsigned offset{}, stride{};
    unsigned startIndex{}, triangleCount{};
    int baseVertex{};
    unsigned vertexCount{};
    D3DPRIMITIVETYPE primitive{};

    auto Bindings() const noexcept
    {
        return std::tie(geometry, entry, source, indices, layout, offset, stride, startIndex, triangleCount, baseVertex,
                        vertexCount, primitive);
    }

    bool operator==(const Draw& rhs) const noexcept
    {
        return Bindings() == rhs.Bindings();
    }
};

struct Geometry
{
    Draw draw{};
    Com<IDirect3DVertexBuffer9> vertices;
    Com<IDirect3DIndexBuffer9> indices;

    bool Load(IDirect3DDevice9& device) noexcept
    {
        std::array<D3DVERTEXELEMENT9, MAXD3DDECLLENGTH + 1> declaration{};
        UINT elements = static_cast<UINT>(declaration.size());
        world_buffer::Layout layout;
        if (FAILED(draw.layout->GetDeclaration(declaration.data(), &elements)) || elements > declaration.size() ||
            !layout.Read(declaration.data(), elements) || draw.baseVertex < 0 || draw.vertexCount > kMaxVertices ||
            draw.triangleCount > kMaxTriangles)
            return false;
        for (const auto& attr : layout.attributes)
            if (attr.stream != 0 || attr.offset + attr.bytes > draw.stride)
                return false;

        const auto firstVertex = static_cast<std::uint64_t>(draw.baseVertex) * draw.stride + draw.offset;
        const unsigned vertexBytes = draw.vertexCount * draw.stride;
        const unsigned indexCount =
            draw.primitive == D3DPT_TRIANGLELIST ? draw.triangleCount * 3 : draw.triangleCount + 2;
        const auto indexOffset = static_cast<std::uint64_t>(draw.startIndex) * sizeof(std::uint16_t);
        D3DVERTEXBUFFER_DESC vertexDesc{};
        D3DINDEXBUFFER_DESC indexDesc{};
        if (FAILED(draw.source->GetDesc(&vertexDesc)) || FAILED(draw.indices->GetDesc(&indexDesc)) ||
            indexDesc.Format != D3DFMT_INDEX16 || firstVertex + vertexBytes > vertexDesc.Size ||
            indexOffset + indexCount * sizeof(std::uint16_t) > indexDesc.Size)
            return false;

        void* locked = nullptr;
        if (FAILED(draw.source->Lock(static_cast<UINT>(firstVertex), vertexBytes, &locked, D3DLOCK_READONLY)))
            return false;
        std::array<Vertex, kMaxVertices> model{};
        for (unsigned i = 0; i < draw.vertexCount; ++i)
        {
            const auto* native = static_cast<const std::byte*>(locked) + i * draw.stride;
            using Attr = world_buffer::Layout;
            std::memcpy(model[i].position, native + layout.attributes[Attr::Position].offset, sizeof(Vertex::position));
            std::memcpy(&model[i].diffuse, native + layout.attributes[Attr::Color].offset, sizeof(Vertex::diffuse));
            std::memcpy(model[i].uv, native + layout.attributes[Attr::UV].offset, sizeof(Vertex::uv));
        }
        if (FAILED(draw.source->Unlock()))
            return false;

        const auto indexBytes = static_cast<UINT>(indexCount * sizeof(std::uint16_t));
        if (FAILED(draw.indices->Lock(static_cast<UINT>(indexOffset), indexBytes, &locked, D3DLOCK_READONLY)))
            return false;
        const auto* source = static_cast<const std::uint16_t*>(locked);
        std::array<std::uint16_t, kMaxTriangles * 3> triangleList{};
        const bool valid =
            std::all_of(source, source + indexCount, [&](auto index) { return index < draw.vertexCount; });
        if (valid && draw.primitive == D3DPT_TRIANGLELIST)
            std::memcpy(triangleList.data(), source, indexBytes);
        else if (valid)
        {
            for (unsigned i = 0; i < draw.triangleCount; ++i)
            {
                // Preserve winding and primitive order across the strip.
                triangleList[i * 3] = source[i + (i & 1)];
                triangleList[i * 3 + 1] = source[i + (1 - (i & 1))];
                triangleList[i * 3 + 2] = source[i + 2];
            }
        }
        if (FAILED(draw.indices->Unlock()) || !valid)
            return false;

        const unsigned indicesPerBlade = draw.triangleCount * 3;
        IDirect3DVertexBuffer9* vb = nullptr;
        if (FAILED(device.CreateVertexBuffer(draw.vertexCount * kPaletteSize * sizeof(Vertex), D3DUSAGE_WRITEONLY,
                                             kVertexFormat, D3DPOOL_MANAGED, &vb, nullptr)))
            return false;
        Com<IDirect3DVertexBuffer9> vertexBuffer(vb);
        IDirect3DIndexBuffer9* ib = nullptr;
        if (FAILED(device.CreateIndexBuffer(indicesPerBlade * kPaletteSize * sizeof(std::uint16_t), D3DUSAGE_WRITEONLY,
                                            D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, nullptr)))
            return false;
        Com<IDirect3DIndexBuffer9> indexBuffer(ib);

        if (FAILED(vb->Lock(0, 0, &locked, 0)))
            return false;
        auto* outVertices = static_cast<Vertex*>(locked);
        for (unsigned slot = 0; slot < kPaletteSize; ++slot)
            for (unsigned i = 0; i < draw.vertexCount; ++i)
            {
                *outVertices = model[i];
                (outVertices++)->matrixIndex = slot;
            }
        if (FAILED(vb->Unlock()) || FAILED(ib->Lock(0, 0, &locked, 0)))
            return false;
        auto* outIndices = static_cast<std::uint16_t*>(locked);
        for (unsigned slot = 0; slot < kPaletteSize; ++slot)
            for (unsigned i = 0; i < indicesPerBlade; ++i)
                *outIndices++ = static_cast<std::uint16_t>(triangleList[i] + slot * draw.vertexCount);
        if (FAILED(ib->Unlock()))
            return false;
        vertices = std::move(vertexBuffer);
        indices = std::move(indexBuffer);
        return true;
    }
};

class ResourceCache
{
  public:
    bool Begin(IDirect3DDevice9* device, bool retainAcrossPasses) noexcept
    {
        const auto revision = assets::Current(kGrass);
        if (device_ != device)
        {
            shader_.reset();
            shaderFailed_ = false;
        }
        if (device_ != device || (count_ && (!retainAcrossPasses || revision.content != revision_)))
        {
            items_ = {};
            count_ = 0;
            device_ = device;
            assets::Watch(kGrass, nullptr, 0);
        }
        return !revision.pending;
    }

    IDirect3DVertexShader9* Shader() noexcept
    {
        if (!shader_ && !shaderFailed_)
        {
            IDirect3DVertexShader9* shader = nullptr;
            const auto created =
                device_->CreateVertexShader(reinterpret_cast<const DWORD*>(kGrassVertexShader), &shader);
            Com<IDirect3DVertexShader9> candidate(shader);
            shaderFailed_ = FAILED(created) || !candidate;
            if (!shaderFailed_)
                shader_ = std::move(candidate);
        }
        return shader_.get();
    }

    const Geometry* Find(const Draw& draw) noexcept
    {
        for (unsigned i = 0; i < count_; ++i)
            if (items_[i].draw == draw)
                return items_[i].vertices ? &items_[i] : nullptr;
        if (count_ == items_.size() || !assets::CanWatch(nullptr, draw.source, nullptr, draw.indices))
            return nullptr;

        const auto previous = assets::Current(kGrass);
        if (previous.pending || (count_ && previous.content != revision_))
            return nullptr;
        auto& item = items_[count_++];
        item.draw = draw;
        std::array<const void*, 128> watched{};
        for (unsigned i = 0; i < count_; ++i)
        {
            const auto& d = items_[i].draw;
            watched[i * 4] = d.geometry;
            watched[i * 4 + 1] = d.entry;
            watched[i * 4 + 2] = d.source;
            watched[i * 4 + 3] = d.indices;
        }
        if (!assets::Watch(kGrass, watched.data(), count_ * 4))
            return nullptr;
        const auto capturing = assets::Current(kGrass);
        const bool loaded = !capturing.pending && item.Load(*device_);
        const auto current = assets::Current(kGrass);
        revision_ = capturing.content;
        if (!loaded || current.pending || current.content != capturing.content)
        {
            item.vertices.reset();
            item.indices.reset();
            return nullptr;
        }
        return &item;
    }

    std::uint64_t Revision() const noexcept
    {
        return revision_;
    }

  private:
    std::array<Geometry, 32> items_{};
    Com<IDirect3DVertexShader9> shader_;
    IDirect3DDevice9* device_ = nullptr;
    std::uint64_t revision_ = 0;
    unsigned count_ = 0;
    bool shaderFailed_ = false;
};

struct GrassModel
{
    const Geometry* geometry{};
    void* frame{};
    void* camera{};
    bool modulate{};
};

struct Transform
{
    D3DMATRIX matrix{};
    unsigned flags{};
    bool clipping{};
};

ResourceCache* resources = nullptr;
route::Route deviceRoute;
IDirect3DDevice9* backendDevice = nullptr;

bool KnownDevice(IDirect3DDevice9* device) noexcept
{
    static IDirect3DDevice9* checkedDevice = nullptr;
    static ULONGLONG retryAt = 0;
    if (device == checkedDevice && retryAt && GetTickCount64() < retryAt)
        return false;

    checkedDevice = device;
    retryAt = 0;
    route::Regions memory;
    if (!backendDevice || !deviceRoute.Intact(device, backendDevice, memory))
    {
        backendDevice = deviceRoute.Resolve(device);
        D3DCAPS9 caps{};
        if (!backendDevice || !route::SupportsReplayDevice(backendDevice, memory, caps) ||
            caps.VertexShaderVersion < D3DVS_VERSION(3, 0) || caps.MaxVertexShaderConst < kShaderRegisters)
        {
            SAP_GRASS_STAGE("grass_device_rejected");
            backendDevice = nullptr;
            retryAt = GetTickCount64() + 2000;
            return false;
        }
    }
    const bool valid =
        assets::ResetReady() && deviceRoute.CallbacksIdle(memory) && world_layer::EnsureLayerObservers(backendDevice);
    if (!valid)
    {
        SAP_GRASS_STAGE("grass_observers_unavailable");
        retryAt = GetTickCount64() + 2000;
    }
    return valid;
}

GrassModel ReadModel(void* atomic) noexcept
{
    const auto* engine = Game<const void*>(0xC97B24);
    auto* camera = engine ? Read<void*>(engine, 0) : nullptr;
    auto* frame = Read<void*>(atomic, 4);
    const auto* geometry = Read<const void*>(atomic, 0x18);
    if (!camera || !frame || Read<const void*>(frame, 0xA0) != frame || Read<const void*>(frame, 0x98) || !geometry ||
        Read<unsigned>(geometry, 8) != 0x4F || Read<unsigned>(geometry, 0x18) != 1 ||
        Read<unsigned short>(geometry, 0xC))
        return {};

    auto* pipeline = Read<const void*>(atomic, 0x6C);
    if (!pipeline)
        pipeline = Read<const void*>(engine, Game<unsigned>(0xC9BC60) + 0x3C);
    const auto* node = pipeline && Read<unsigned>(pipeline, 4) == 1 ? Read<const void*>(pipeline, 8) : nullptr;
    const auto* definition = node ? Read<const void*>(node) : nullptr;
    const auto* methods = node ? Read<const std::uintptr_t*>(node, 0x14) : nullptr;
    if (!definition || Read<std::uintptr_t>(definition, 4) != 0x7575F0 || !methods ||
        (methods[2] && methods[2] != 0x757400) || methods[3] != 0x756DF0)
        return {};

    DWORD lighting = TRUE;
    Native<0x7FC320, void>(D3DRS_LIGHTING, &lighting);
    const auto* entry = Read<const void*>(geometry, 0x58);
    const auto* meshHeader = Read<const void*>(geometry, 0x54);
    if (lighting || !entry || !meshHeader || Read<unsigned>(entry, 24) != Read<unsigned short>(meshHeader, 6) ||
        Read<unsigned>(entry, 28) != 1 || Read<const void*>(entry, 56))
        return {};
    const auto mesh = Read<Mesh>(entry, 88);
    if (!mesh.material || mesh.shader || !mesh.triangleCount || !mesh.vertexCount)
        return {};

    const Draw draw{geometry,
                    entry,
                    Read<IDirect3DVertexBuffer9*>(entry, 40),
                    Read<IDirect3DIndexBuffer9*>(entry, 32),
                    Read<IDirect3DVertexDeclaration9*>(entry, 76),
                    Read<unsigned>(entry, 72) ? Read<unsigned>(entry, 44) : 0,
                    Read<unsigned>(entry, 48),
                    mesh.startIndex,
                    mesh.triangleCount,
                    mesh.baseVertex,
                    mesh.vertexCount,
                    Read<D3DPRIMITIVETYPE>(entry, 36)};
    if (!draw.source || !draw.indices || !draw.layout || !draw.stride || draw.stride > 128 ||
        (draw.primitive != D3DPT_TRIANGLELIST && draw.primitive != D3DPT_TRIANGLESTRIP))
        return {};

    const auto* prepared = resources->Find(draw);
    const bool modulate = Read<DWORD>(mesh.material, 4) != ~0u && Read<const void*>(mesh.material);
    return {prepared, frame, camera, modulate};
}

void SetClipping(bool needed) noexcept
{
    Native<0x7FC2D0, void>(D3DRS_CLIPPING, needed ? 1u : 0u);
}
void Modulate(bool enabled) noexcept
{
    const auto op = enabled ? D3DTOP_MODULATE : D3DTOP_DISABLE;
    Native<0x7FC340, void>(1u, D3DTSS_COLOROP, op);
    Native<0x7FC340, void>(1u, D3DTSS_ALPHAOP, op);
}
void FlushState() noexcept
{
    Native<0x7FC200, void>();
}

D3DMATRIX Multiply(const D3DMATRIX& left, const D3DMATRIX& right) noexcept
{
    const auto x = _mm_loadu_ps(right.m[0]);
    const auto y = _mm_loadu_ps(right.m[1]);
    const auto z = _mm_loadu_ps(right.m[2]);
    const auto w = _mm_loadu_ps(right.m[3]);
    D3DMATRIX result{};
    for (unsigned row = 0; row < 4; ++row)
    {
        const auto* coefficients = left.m[row];
        auto value = _mm_mul_ps(_mm_set1_ps(coefficients[0]), x);
        value = _mm_add_ps(value, _mm_mul_ps(_mm_set1_ps(coefficients[1]), y));
        value = _mm_add_ps(value, _mm_mul_ps(_mm_set1_ps(coefficients[2]), z));
        value = _mm_add_ps(value, _mm_mul_ps(_mm_set1_ps(coefficients[3]), w));
        _mm_storeu_ps(result.m[row], value);
    }
    return result;
}

class RenderPass
{
  public:
    RenderPass(IDirect3DDevice9& device, IDirect3DVertexShader9& shader) noexcept : device_(device), shader_(shader) {}
    ~RenderPass()
    {
        if (batched_)
        {
            features::UsedOnce(features::Grass);
            frame_tuning::Reused(frame_tuning::Pass::Grass, frame_tuning::Source::Grass);
        }
        if (constantsSaved_)
            device_.SetVertexShaderConstantF(0, savedConstants_.data(), kShaderRegisters);
    }

    bool BeginBuffer() noexcept
    {
        DWORD fogStart{}, fogEnd{}, fogDensity{}, fogMode{};
        if (FAILED(device_.GetTransform(D3DTS_VIEW, &view_)) ||
            FAILED(device_.GetTransform(D3DTS_PROJECTION, &projection_)) ||
            FAILED(device_.GetRenderState(D3DRS_FOGSTART, &fogStart)) ||
            FAILED(device_.GetRenderState(D3DRS_FOGEND, &fogEnd)) ||
            FAILED(device_.GetRenderState(D3DRS_FOGDENSITY, &fogDensity)) ||
            FAILED(device_.GetRenderState(D3DRS_FOGVERTEXMODE, &fogMode)) || fogMode > D3DFOG_LINEAR)
            return false;
        float start{};
        std::memcpy(&start, &fogStart, sizeof start);
        std::memcpy(&fog_[0], &fogEnd, sizeof fogEnd);
        std::memcpy(&fog_[2], &fogDensity, sizeof fogDensity);
        if (!std::isfinite(start) || !std::isfinite(fog_[0]) || !std::isfinite(fog_[2]) ||
            (fogMode == D3DFOG_LINEAR && fog_[0] <= start))
            return false;
        fog_[1] = fog_[0] > start ? 1.0f / (fog_[0] - start) : 0.0f;
        fog_[3] = static_cast<float>(fogMode);

        if (!constantsSaved_)
        {
            if (FAILED(device_.GetVertexShaderConstantF(0, savedConstants_.data(), kShaderRegisters)))
                return false;
            constantsSaved_ = true;
        }
        return true;
    }

    bool StockTextureCoordinates() noexcept
    {
        DWORD coordinates{}, transform{};
        return SUCCEEDED(device_.GetTextureStageState(0, D3DTSS_TEXCOORDINDEX, &coordinates)) && !coordinates &&
               SUCCEEDED(device_.GetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, &transform)) &&
               transform == D3DTTFF_DISABLE;
    }

    void Queue(void* atomic, const GrassModel& model) noexcept
    {
        auto* frameMatrix = Native<0x7F0990, const std::byte*>(model.frame);
        auto& blade = matrices_[count_++];
        for (unsigned row = 0; row < 4; ++row)
        {
            std::memcpy(blade.matrix.m[row], frameMatrix + row * 16, 12);
            blade.matrix.m[row][3] = row == 3 ? 1.0f : 0.0f;
        }
        blade.flags = Read<unsigned>(frameMatrix, 12);
        auto* sphere = Native<0x749330, void*>(atomic);
        blade.clipping = Native<0x7FAD30, int>(model.camera, sphere) == 0;
        if (count_ == kPaletteSize)
            Flush(model);
    }

    void Flush(const GrassModel& model) noexcept
    {
        if (!count_ || flushing_)
            return;
        flushing_ = true;
        const auto& geometry = *model.geometry;
        const auto& last = matrices_[count_ - 1];
        std::array<std::byte, sizeof(D3DMATRIX)> native{};
        std::memcpy(native.data(), &last.matrix, sizeof(D3DMATRIX));
        std::memcpy(native.data() + 12, &last.flags, sizeof(last.flags));
        Native<0x7FA520, void>(native.data());
        SetClipping(last.clipping);
        if (model.modulate)
            Modulate(true);
        FlushState();

        const assets::CacheLease lease(kGrass, resources->Revision());
        const bool rendered = count_ > 1 && lease && Replay(geometry);
        if (rendered)
            batched_ = true;
        else
        {
            const auto& draw = geometry.draw;
            for (unsigned i = 0; i < count_; ++i)
            {
                const auto& blade = matrices_[i];
                device_.SetTransform(D3DTS_WORLD, &blade.matrix);
                SetClipping(blade.clipping);
                FlushState();
                device_.DrawIndexedPrimitive(draw.primitive, draw.baseVertex, 0, draw.vertexCount, draw.startIndex,
                                             draw.triangleCount);
            }
        }

        if (model.modulate)
            Modulate(false);
        count_ = 0;
        flushing_ = false;
    }

  private:
    bool Replay(const Geometry& geometry) noexcept
    {
        const auto& draw = geometry.draw;
        for (unsigned i = 0; i < count_; ++i)
        {
            const auto worldView = Multiply(matrices_[i].matrix, view_);
            const auto worldViewProjection = Multiply(worldView, projection_);
            auto* target = constants_.data() + i * kRegistersPerBlade * 4;
            std::memcpy(target, &worldViewProjection, sizeof worldViewProjection);
            for (unsigned row = 0; row < 4; ++row)
                target[16 + row] = worldView.m[row][2];
        }
        bool ready = true;
        const auto check = [&](HRESULT result) { ready &= SUCCEEDED(result); };
        check(device_.SetVertexShader(&shader_));
        check(device_.SetStreamSource(0, geometry.vertices.get(), 0, sizeof(Vertex)));
        check(device_.SetIndices(geometry.indices.get()));
        check(device_.SetFVF(kVertexFormat));
        check(device_.SetVertexShaderConstantF(0, constants_.data(), count_ * kRegistersPerBlade));
        check(device_.SetVertexShaderConstantF(kFogRegister, fog_.data(), 1));
        const bool rendered =
            ready && SUCCEEDED(device_.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, count_ * draw.vertexCount, 0,
                                                            count_ * draw.triangleCount));
        device_.SetVertexShader(nullptr);
        device_.SetVertexDeclaration(draw.layout);
        device_.SetStreamSource(0, draw.source, draw.offset, draw.stride);
        device_.SetIndices(draw.indices);
        return rendered;
    }

    IDirect3DDevice9& device_;
    IDirect3DVertexShader9& shader_;
    std::array<Transform, kPaletteSize> matrices_{};
    std::array<float, kShaderRegisters * 4> savedConstants_{};
    std::array<float, kFogRegister * 4> constants_{};
    std::array<float, 4> fog_{};
    D3DMATRIX view_{};
    D3DMATRIX projection_{};
    unsigned count_ = 0;
    bool batched_ = false;
    bool constantsSaved_ = false;
    bool flushing_ = false;
};

struct Group
{
    void* atomic{};
    GrassModel model{};
    bool nativeMaterials{};
    const void* materialGeometry{};
    const void* materialTexture{};
    DWORD materialColor{};
};

thread_local RenderPass* pass = nullptr;
thread_local Group* group = nullptr;
thread_local unsigned* seed = nullptr;
thread_local unsigned* plantCandidates = nullptr;

void FlushPendingBlades() noexcept
{
    if (group && group->model.geometry)
        pass->Flush(group->model);
}

bool NativeRenderState(IDirect3DDevice9& device) noexcept
{
    DWORD blend = 1, indexed = 1, shade = 0, stencil = 1, clip = 1, range = 1;
    return SUCCEEDED(device.GetRenderState(D3DRS_VERTEXBLEND, &blend)) && blend == D3DVBF_DISABLE &&
           SUCCEEDED(device.GetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, &indexed)) && !indexed &&
           SUCCEEDED(device.GetRenderState(D3DRS_SHADEMODE, &shade)) && shade == D3DSHADE_GOURAUD &&
           SUCCEEDED(device.GetRenderState(D3DRS_STENCILENABLE, &stencil)) && !stencil &&
           SUCCEEDED(device.GetRenderState(D3DRS_CLIPPLANEENABLE, &clip)) && !clip &&
           SUCCEEDED(device.GetRenderState(D3DRS_RANGEFOGENABLE, &range)) && !range;
}
} // namespace

void Render(ValidateRenderCode validate) noexcept
{
    SAP_TIME(Grass);
    if (!performance::IsEnabled() || plantCandidates || Game<unsigned char>(0xB6F998) ||
        !frame_tuning::MayProbe(frame_tuning::Pass::Grass))
    {
        Native<0x5DBAE0, void>();
        return;
    }

    // Native submission is cheaper when little vegetation reaches the draw pass.
    static bool dense = false;
    unsigned candidates = 0;
    plantCandidates = &candidates;
    auto* device = Game<IDirect3DDevice9*>(0xC97C28);
    IDirect3DVertexShader9* shader = nullptr;
#ifdef SAP_BENCHMARK
    SAP_GRASS_STAGE("grass_candidates_checked");
    if (dense)
        SAP_GRASS_STAGE("grass_density_reached");
#endif
    if (dense && device && frame_tuning::Use(frame_tuning::Pass::Grass, frame_tuning::Source::Grass) &&
        !assets::beforeResourceWrite && validate() && NativeRenderState(*device) && KnownDevice(device))
    {
        SAP_GRASS_STAGE("grass_device_ready");
        if (!resources)
            resources = new (std::nothrow) ResourceCache;
        if (resources && resources->Begin(backendDevice, assets::HooksIntact()))
            shader = resources->Shader();
    }
    if (shader)
    {
        SAP_GRASS_STAGE("grass_shader_ready");
        RenderPass renderPass(*device, *shader);
        pass = &renderPass;
        Native<0x5DBAE0, void>();
        pass = nullptr;
    }
    else
        Native<0x5DBAE0, void>();
    plantCandidates = nullptr;
#ifdef SAP_BENCHMARK
    if (candidates)
        SAP_GRASS_STAGE("grass_plants_present");
#endif
    dense = candidates >= (dense ? kKeepBatching : kStartBatching);
}

int __cdecl DrawTriangles(const void* plants, int count, void* models) noexcept
{
#ifdef SAP_BENCHMARK
    if (plantCandidates && count > 0)
        SAP_GRASS_STAGE("grass_triangles_present");
#endif
    if (plantCandidates && *plantCandidates < kStartBatching && count > 0 && count <= 32)
        for (int i = 0; i < count; ++i)
            *plantCandidates += Read<unsigned short>(plants, i * 0x5C + 0x32);
    if (!pass || !pass->BeginBuffer())
        return Native<0x5DAD00, int>(plants, count, models);
    Group current{};
    auto* previousGroup = group;
    auto* previousSeed = seed;
    const auto previousWriter = assets::beforeResourceWrite;
    group = &current;
    auto* threadData = count > 0 ? Native<0x827B3D, std::byte*>() : nullptr;
    seed = threadData ? reinterpret_cast<unsigned*>(threadData + 0x14) : nullptr;
    assets::beforeResourceWrite = &FlushPendingBlades;
    const auto result = Native<0x5DAD00, int>(plants, count, models);
    FlushPendingBlades();
    assets::beforeResourceWrite = previousWriter;
    group = previousGroup;
    seed = previousSeed;
    return result;
}

void* __cdecl SetMaterials(void* geometry, void*(__cdecl* callback)(void*, void*), void* data) noexcept
{
    if (group)
    {
        const bool nativeMaterials = data && reinterpret_cast<std::uintptr_t>(callback) == 0x5DAC10;
        const auto* texture = Game<const void*>(0xC02DC0);
        const auto color = nativeMaterials ? Read<DWORD>(data) : 0;
        const bool same = group->model.geometry && nativeMaterials && group->materialGeometry == geometry &&
                          group->materialTexture == texture && group->materialColor == color;
        if (!same)
        {
            FlushPendingBlades();
            *group = {};
            group->nativeMaterials = nativeMaterials;
            group->materialGeometry = geometry;
            group->materialTexture = texture;
            group->materialColor = color;
        }
    }
    return Native<0x74C790, void*>(geometry, callback, data);
}

void __cdecl DrawBlade(void* atomic) noexcept
{
    const auto native = Read<void*(__cdecl*)(void*)>(atomic, 0x48);
    const bool defaultRender = reinterpret_cast<std::uintptr_t>(native) == 0x7491C0;
    if (group && group->atomic == atomic && group->model.geometry && defaultRender)
    {
        pass->Queue(atomic, group->model);
        return;
    }

    FlushPendingBlades();
    const auto result = native(atomic);
    if (group && group->nativeMaterials && group->atomic != atomic)
    {
        group->atomic = atomic;
        group->model = result && defaultRender && pass->StockTextureCoordinates() ? ReadModel(atomic) : GrassModel{};
    }
    else if (group && !defaultRender)
        group->model = {};
}

int __cdecl NextRandom() noexcept
{
    if (!seed)
        return Native<0x821B1E, int>();
    *seed = *seed * 214013u + 2531011u;
    return static_cast<int>((*seed >> 16) & 0x7FFFu);
}

void ReleaseCache() noexcept
{
    if (resources)
    {
        delete resources;
        resources = nullptr;
        assets::Watch(kGrass, nullptr, 0);
    }
}
} // namespace grass
