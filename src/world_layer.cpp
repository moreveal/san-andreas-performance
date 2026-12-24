#include "features.h"
#include "menu.h"
#include "profile.h"
#include "world_layer.h"
#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#include "world_compat.h"
#include <cstdio>
#endif
#include "world_assets.h"
#include "world_packets.h"
#include "world_packets/static_runs.h"
#include "world_packets/early_replay.h"
#include "world_packets/device_route.h"
#include "performance_mode.h"
#include "frame_tuning.h"
#include "grass.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include "world_layer_shader.h"

namespace world_layer
{
namespace
{
using assets::Pass;
using performance::enabled;
using world_packets::device_route::Regions;
constexpr std::uintptr_t kLoop = 0x553CA7;
constexpr std::uintptr_t kVisibleHook = 0x553B07;
constexpr std::uintptr_t kAlphaLoop = 0x733F10;
const unsigned kAlphaContinue = 0x733F17;
const unsigned kAlphaBoatPass = 0x733EC0;
const unsigned kVisibleContinue = 0x553B0E;
const unsigned kVisibleAdvance = 0x553C5A;
constexpr unsigned kNoVisibleSpan = 0xFFFFFFFFu;
unsigned nextVisibleSpan = kNoVisibleSpan;
const void* visibleLoopFrame = nullptr;
bool lodHookInstalled = false;
bool alphaPacketsInstalled = false;
constexpr std::uintptr_t kNativeLoop = 0x553CB0;
constexpr std::uintptr_t kAfterLoop = 0x553CCA;
constexpr unsigned kMaxVisible = 1000;
constexpr unsigned kMaxDraws = 3072;
constexpr unsigned kResourcesPerItem = 5;
constexpr std::size_t kMaxLayerPixels = 8 * 1024 * 1024;
constexpr std::size_t kLayerBudgetPixels = 16 * 1024 * 1024;

template <class T>
const T& Field(const void* object, std::size_t offset) noexcept
{
    return *reinterpret_cast<const T*>(static_cast<const std::byte*>(object) + offset);
}

template <class T>
T& Game(std::uintptr_t address) noexcept
{
    return *reinterpret_cast<T*>(address);
}

template <class T>
struct Release
{
    void operator()(T* value) const noexcept
    {
        value->Release();
    }
};

template <class T>
using Com = std::unique_ptr<T, Release<T>>;

struct ResourceLink
{
    ResourceLink* next;
    ResourceLink* prev;
};

struct Stream
{
    IDirect3DVertexBuffer9* buffer;
    unsigned offset, stride, flags;
};

struct Entry
{
    ResourceLink link;
    std::byte resource[16];
    unsigned serial, meshCount;
    IDirect3DIndexBuffer9* indices;
    unsigned primitive;
    Stream streams[2];
    unsigned useOffsets;
    IDirect3DVertexDeclaration9* declaration;
    unsigned indexCount, vertexCount;
};

struct Mesh
{
    unsigned indices, minimumVertex;
    const void* material;
    unsigned alpha;
    const void* shader;
    unsigned baseVertex, vertices, start, triangles;
};

static_assert(sizeof(Entry) == 88 && sizeof(Mesh) == 36);

struct Region
{
    std::uintptr_t address;
    unsigned size;
    std::uint64_t fingerprint;
    unsigned unusedCallOperand = 0;
};

const unsigned char* ReadCode(const Region& region, Regions& memory) noexcept
{
    const auto* code = reinterpret_cast<const unsigned char*>(region.address);
    return memory.Find(code, region.size, true) == reinterpret_cast<const void*>(0x400000) ? code : nullptr;
}

bool Matches(const Region& region, Regions& memory) noexcept
{
    const auto* code = ReadCode(region, memory);
    if (!code)
        return false;
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned i = 0; i < region.size; ++i)
    {
        const auto byte = region.unusedCallOperand && i - region.unusedCallOperand < 4 ? 0 : code[i];
        hash = (hash ^ byte) * 1099511628211ull;
    }
    return hash == region.fingerprint;
}

constexpr std::uintptr_t visibleLoad = 0x553B00;
void* const* visibleList = nullptr;

void* const* ReadVisibleList(Regions& memory, unsigned count) noexcept
{
    // Limit adjusters can move the array while keeping the native indexed load.
    const unsigned char opcode[]{0x8B, 0x34, 0xBD};
    const auto* code = ReadCode({visibleLoad, 7, 0}, memory);
    if (!code || std::memcmp(code, opcode, sizeof(opcode)) != 0 || !count || count > kMaxVisible)
        return nullptr;
    void* const* list;
    std::memcpy(&list, code + sizeof(opcode), sizeof(list));
    if (reinterpret_cast<std::uintptr_t>(list) % alignof(void*) || !memory.Find(list, count * sizeof(void*)))
        return nullptr;
    return list;
}

bool StockLoop(Pass pass, Regions& memory) noexcept
{
    if (pass == Pass::Lod)
        return Matches({kLoop + 6, 0x1D, 0x98512AD4CEC46387ull}, memory);
    return Matches({0x553AE5, 0x11, 0x6845CE774FE02FB7ull}, memory) &&
           ReadVisibleList(memory, 1) &&
           Matches({0x553B0E, 0x15A, 0x34B4492F85F2E87Dull}, memory);
}

constexpr Region kNativeContracts[]{
    {0x553260, 0x104, 0x8A4075A003B28FA4ull}, // CRenderer::RenderOneNonRoad
    {0x534310, 0xDE, 0x6D615ED2C2E1BEB5ull},  // CEntity::Render
    // SA-MP wraps particle emission. ReadObject excludes entities that can reach that call.
    {0x5342B0, 0x52, 0xDFBF8B28A743D2E5ull, 0x4A}, // CEntity::RenderEffects
    {0x7575F0, 0x297, 0x286EFF38F9FFB4B7ull},      // D3D9AtomicAllInOneNode
    {0x5D6480, 0x2CC, 0xC98F584D3960CC9Dull},      // Building pipeline render callback
    {0x5DA6A0, 0xEC, 0xF3CDD10BAEDD6EA8ull},       // Building material draw
    {0x7FDE70, 0x22C, 0x7FD0ED6EEA98D657ull},      // RenderWare texture binding
    {0x7FE420, 0x5D5, 0x0C28994E95727C6Cull},      // RenderWare render states
    {0x7FC200, 0xC3, 0xE3C78BD7390CF61Cull},       // RenderWare D3D9 state flush
    {0x7491C0, 0x2F, 0x8EC7654B4B786CE8ull}        // Atomic default render callback
};

constexpr unsigned kContractBytes = [] {
    unsigned size = 0;
    for (const auto& region : kNativeContracts)
        size += region.size;
    return size;
}();
std::array<unsigned char, kContractBytes> nativeCode{};

bool CaptureNativeContracts(Regions& memory) noexcept
{
    auto* copy = nativeCode.data();
    for (const auto& region : kNativeContracts)
    {
        if (!Matches(region, memory))
        {
            sap_menu::world = "contract";
            sap_menu::region = static_cast<unsigned>(region.address);
            return false;
        }
        std::memcpy(copy, reinterpret_cast<const void*>(region.address), region.size);
        copy += region.size;
    }
    return true;
}

bool NativeContracts(Regions& memory) noexcept
{
    const auto* copy = nativeCode.data();
    for (const auto& region : kNativeContracts)
    {
        const auto* code = ReadCode(region, memory);
        if (!code)
            return false;
        const auto operand = region.unusedCallOperand;
        if (operand)
        {
            if (std::memcmp(code, copy, operand) ||
                std::memcmp(code + operand + 4, copy + operand + 4, region.size - operand - 4))
                return false;
        }
        else if (std::memcmp(code, copy, region.size))
            return false;
        copy += region.size;
    }
    return true;
}

void RenderStock(void* const* visible, unsigned begin, unsigned end) noexcept
{
    using Draw = void(__cdecl*)(void*);
    const auto renderOne = reinterpret_cast<Draw>(0x553260);
    for (unsigned i = begin; i < end; ++i)
        renderOne(visible[i]);
}

void* __cdecl TouchResource(void* atomic) noexcept
{
    auto* geometry = Field<void*>(atomic, 0x18);
    auto* entry = Field<Entry*>(geometry, 0x58);
    auto& link = entry->link;
    if (!link.next)
        return atomic;

    auto* engine = Game<void*>(0xC97B24);
    const auto offset = Game<unsigned>(0xC9BC58);
    auto* root = Field<ResourceLink*>(engine, offset + 0x24);
    link.prev->next = link.next;
    link.next->prev = link.prev;
    link.next = root->next;
    link.prev = root;
    root->next->prev = &link;
    root->next = &link;
    return atomic;
}

void VisitStock(void* const* visible, unsigned begin, unsigned end) noexcept
{
    using Draw = void(__cdecl*)(void*);
    using Atomic = void*(__cdecl*)(void*);
    const auto renderOne = reinterpret_cast<Draw>(0x553260);
    for (unsigned i = begin; i < end; ++i)
    {
        auto* entity = visible[i];
        auto* atomic = Field<std::byte*>(entity, 0x18);
        auto& callback = *reinterpret_cast<Atomic*>(atomic + 0x48);
        const auto original = callback;
        callback = &TouchResource;
        renderOne(entity);
        callback = original;
    }
}

// RenderWare can change the sign of a zero when orthonormalizing a
// stationary camera. Keep exact equality for every nonzero component.
bool SameTransform(const D3DMATRIX& a, const D3DMATRIX& b) noexcept
{
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 4; ++col)
            if (a.m[row][col] != b.m[row][col])
                return false;
    return true;
}

struct Camera
{
    D3DMATRIX view{}, projection{};
    DWORD width = 0, height = 0, format = 0;
    bool operator==(const Camera& rhs) const noexcept
    {
        return width == rhs.width && height == rhs.height && format == rhs.format &&
               SameTransform(view, rhs.view) && SameTransform(projection, rhs.projection);
    }
};

constexpr D3DRENDERSTATETYPE observedStates[]{D3DRS_ZENABLE,
                                              D3DRS_ZWRITEENABLE,
                                              D3DRS_ZFUNC,
                                              D3DRS_COLORWRITEENABLE,
                                              D3DRS_STENCILENABLE,
                                              D3DRS_SCISSORTESTENABLE,
                                              D3DRS_CLIPPLANEENABLE,
                                              D3DRS_DEPTHBIAS,
                                              D3DRS_SLOPESCALEDEPTHBIAS,
                                              D3DRS_SRGBWRITEENABLE,
                                              D3DRS_FILLMODE,
                                              D3DRS_ALPHAFUNC,
                                              D3DRS_ALPHAREF,
                                              D3DRS_FOGENABLE,
                                              D3DRS_FOGCOLOR,
                                              D3DRS_FOGSTART,
                                              D3DRS_FOGEND,
                                              D3DRS_FOGDENSITY,
                                              D3DRS_FOGTABLEMODE,
                                              D3DRS_FOGVERTEXMODE,
                                              D3DRS_RANGEFOGENABLE,
                                              D3DRS_CULLMODE,
                                              D3DRS_COLORVERTEX,
                                              D3DRS_AMBIENT,
                                              D3DRS_AMBIENTMATERIALSOURCE,
                                              D3DRS_EMISSIVEMATERIALSOURCE,
                                              D3DRS_DIFFUSEMATERIALSOURCE,
                                              D3DRS_SPECULARMATERIALSOURCE,
                                              D3DRS_SPECULARENABLE,
                                              D3DRS_LIGHTING,
                                              D3DRS_ALPHABLENDENABLE};
struct State
{
    std::array<DWORD, std::size(observedStates)> render{};
    std::array<DWORD, 5> texture{};
    std::array<DWORD, 36> lights{};
    bool operator==(const State& rhs) const noexcept
    {
        return render == rhs.render && texture == rhs.texture && lights == rhs.lights;
    }
};

bool LightingKey(State& state) noexcept
{
    struct Color
    {
        float r, g, b, a;
    };
    const auto* engine = Game<void*>(0xC97B24);
    if (!engine)
        return false;
    const auto* world = Field<const std::byte*>(engine, 4);
    std::memcpy(state.lights.data(), reinterpret_cast<void*>(0x8E2418), sizeof(Color));
    if (!world)
        return true;
    const auto* head = reinterpret_cast<const ResourceLink*>(world + 0x3C);
    unsigned at = 4, count = 0;
    for (const auto* link = head->next; link != head; link = link->next)
    {
        if (!link || ++count > 32 || at + 4 > state.lights.size())
            return false;
        const auto* light = reinterpret_cast<const std::byte*>(link) - 0x34;
        const auto type = Field<std::uint8_t>(light, 1);
        const auto flags = Field<std::uint8_t>(light, 2);
        if (!(flags & 1) || type == 1)
            continue;
        std::memcpy(&state.lights[at], light + 0x18, sizeof(Color));
        at += 4;
    }
    return true;
}

bool ReadState(IDirect3DDevice9& device, State& state) noexcept
{
    for (std::size_t i = 0; i < std::size(observedStates); ++i)
        if (FAILED(device.GetRenderState(observedStates[i], &state.render[i])))
            return false;

    const auto& r = state.render;
    if (r[0] != D3DZB_TRUE || r[1] != TRUE || r[2] != D3DCMP_LESSEQUAL || r[3] != 15 || r[4] || r[5] || r[6] || r[7] ||
        r[8] || r[9] || r[10] != D3DFILL_SOLID || r.back())
        return false;
    constexpr D3DSAMPLERSTATETYPE sampler[]{D3DSAMP_SRGBTEXTURE, D3DSAMP_MIPMAPLODBIAS, D3DSAMP_MAXMIPLEVEL};
    for (unsigned i = 0; i < std::size(sampler); ++i)
        if (FAILED(device.GetSamplerState(0, sampler[i], &state.texture[i])))
            return false;
    return SUCCEEDED(device.GetTextureStageState(0, D3DTSS_TEXCOORDINDEX, &state.texture[3])) &&
           SUCCEEDED(device.GetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, &state.texture[4])) &&
           !state.texture[3] && !state.texture[4] && LightingKey(state);
}

bool ReadCamera(IDirect3DDevice9& device, Camera& camera) noexcept
{
    IDirect3DSurface9* target = nullptr;
    if (FAILED(device.GetRenderTarget(0, &target)) || !target)
        return false;
    const Com<IDirect3DSurface9> release(target);
    D3DSURFACE_DESC desc{};
    D3DVIEWPORT9 viewport{};
    if (FAILED(target->GetDesc(&desc)) || FAILED(device.GetViewport(&viewport)) ||
        desc.MultiSampleType != D3DMULTISAMPLE_NONE || viewport.X || viewport.Y || viewport.Width != desc.Width ||
        viewport.Height != desc.Height || viewport.MinZ != 0.f || viewport.MaxZ != 1.f || !desc.Width || !desc.Height ||
        desc.Height > kMaxLayerPixels / desc.Width ||
        (desc.Format != D3DFMT_X8R8G8B8 && desc.Format != D3DFMT_A8R8G8B8))
        return false;
    camera.width = desc.Width;
    camera.height = desc.Height;
    camera.format = desc.Format;
    return SUCCEEDED(device.GetTransform(D3DTS_VIEW, &camera.view)) &&
           SUCCEEDED(device.GetTransform(D3DTS_PROJECTION, &camera.projection));
}

struct Item
{
    const void* entity = nullptr;
    const void* atomic = nullptr;
    const void* geometry = nullptr;
    const Entry* entry = nullptr;
    const void* frame = nullptr;
    unsigned culling = 0;
    std::array<std::uint32_t, 16> matrix{};
    std::array<std::uint32_t, 4> bounds{};
    bool operator==(const Item& rhs) const noexcept
    {
        return entity == rhs.entity && atomic == rhs.atomic && geometry == rhs.geometry && entry == rhs.entry &&
               frame == rhs.frame && culling == rhs.culling && matrix == rhs.matrix && bounds == rhs.bounds;
    }
};

struct DrawStamp
{
    std::array<std::uint32_t, 28> fields{};
    bool operator==(const DrawStamp& rhs) const noexcept
    {
        return fields == rhs.fields;
    }
};

std::uint32_t Address(const void* p) noexcept
{
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p));
}

bool FarPlaneSafe(const std::array<double, 4>& farEquation, const Item& item) noexcept
{
    float sphere[4];
    std::memcpy(sphere, item.bounds.data(), sizeof(sphere));
    const auto& matrix = Field<D3DMATRIX>(item.frame, 0x50);
    const double radius = sphere[3];
    if (!(radius > 0) || !std::isfinite(radius))
        return false;

    // A strict far-plane separation makes depth 1 a reliable empty-pixel marker.
    double local[4]{};
    for (unsigned i = 0; i < 4; ++i)
    {
        for (unsigned j = 0; j < 3; ++j)
            local[i] += static_cast<double>(matrix.m[i][j]) * farEquation[j];
    }
    local[3] += farEquation[3];
    double maximum = local[3] + radius * std::sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
    for (unsigned i = 0; i < 3; ++i)
        maximum += local[i] * sphere[i];
    return maximum < -0.002;
}

bool KnownBuildingPipeline() noexcept
{
    const auto* pipeline = Game<const void*>(0xC02C1C);
    if (!pipeline || Field<unsigned>(pipeline, 4) != 1)
        return false;
    const auto* node = Field<const void*>(pipeline, 8);
    const auto* definition = node ? Field<const void*>(node, 0) : nullptr;
    const auto* callbacks = node ? Field<const std::uintptr_t*>(node, 0x14) : nullptr;
    return definition && callbacks && Field<std::uintptr_t>(definition, 4) == 0x7575F0 && callbacks[3] == 0x5D6480 &&
           (callbacks[2] == 0x757400 || callbacks[2] == 0);
}
constexpr std::uintptr_t kMappedObjectVtable = 0x866F60;

bool SupportsObjectPackets(Regions& memory, bool requireNativeRender = false) noexcept
{
    constexpr std::uintptr_t entry = 0x59F180;
    constexpr std::uintptr_t tail = 0x59F1ED;
    constexpr Region nativeLighting[] = {
        {0x554FA0, 0x40, 0x1D1CA8AC47FB3851ull},
        {0x553E10, 0x24, 0xE6BE4C74305A744Aull},
    };
    const auto& methods = Game<std::array<std::uintptr_t, 3>>(kMappedObjectVtable + 0x48);
    if (methods[1] != 0x554FA0 || methods[2] != 0x553E10 ||
        !std::all_of(std::begin(nativeLighting), std::end(nativeLighting),
                     [&](const auto& code) { return Matches(code, memory); }) ||
        Game<unsigned char>(tail) != 0xE9)
        return false;

    const auto destination = tail + 5 + Game<std::uint32_t>(tail + 1);
    const bool stock = Matches({entry, 0x6D, 0xBDAEB5A573148AB6ull}, memory) &&
                       Matches({0x59F1F2, 0x02, 0x09578D07B5E507A6ull}, memory);
    if (requireNativeRender)
        return stock && destination == 0x534310 && methods[0] == entry;
    if (!stock || destination != 0x534310)
    {
        const auto* engine = Game<const void*>(0xC97B24);
        if (!engine || Field<std::uintptr_t>(engine, 0x20) != 0x7FE420 ||
            Field<std::uintptr_t>(engine, 0x24) != 0x7FD810)
            return false;
        using namespace world_packets::device_route;
        if (stock)
        {
            if (!KnownDetachedPartRender(destination, memory))
                return false;
        }
        else if (destination != 0x534310 || Game<unsigned char>(entry) != 0xE9 ||
                 !KnownObjectRenderReplacement(entry + 5 + Game<std::uint32_t>(entry + 1), memory))
            return false;
    }

    return methods[0] == 0x59F180 || world_packets::device_route::KnownMappingRender(methods[0], memory);
}

bool ReadObject(const void* entity, Item& item, Pass pass, bool objectPackets = false,
                bool dummyPackets = false, bool allowFade = false) noexcept
{
    constexpr std::array<std::uintptr_t, 3> virtuals{0x534310, 0x553dc0, 0x553370};
    if (Game<std::array<std::uintptr_t, 3>>(0x858610) != virtuals)
        return false;
    if (!entity)
        return false;
    const auto type = Field<unsigned char>(entity, 0x36) & 7;
    const auto vtable = Field<std::uintptr_t>(entity, 0);
    if (objectPackets && type == 4 && vtable == kMappedObjectVtable)
    {
        if (Field<unsigned>(entity, 0x40) & 0x20000000)
            return false;
        const auto flags = Field<unsigned>(entity, 0x140);
        if ((flags & 0x02000000) ||
            ((flags & 0x80) && Field<unsigned char>(entity, 0x13C) == 3 && Field<short>(entity, 0x14A) != -1))
            return false;
    }
    else if (dummyPackets && type == 5 && vtable == 0x866E78)
    {
        if (Game<std::array<std::uintptr_t, 3>>(vtable + 0x48) != virtuals)
            return false;
    }
    else if (type != 1 || vtable != 0x8585C8)
        return false;
    const auto flags = Field<unsigned>(entity, 0x1C);
    if (flags & (allowFade ? 0x11004000u : 0x1100C000u))
        return false;
    const auto* engine = Game<const void*>(0xC97B24);
    if (!(flags & 0x08000000) && (!engine || Field<std::uintptr_t>(engine, 0x20) != 0x7FE420))
        return false;
    const auto model = Field<unsigned short>(entity, 0x22);
    if (model >= 20000 || model == Game<short>(0x8CD644) || model == Game<short>(0x8CD648))
        return false;
    const auto* info = Game<void*>(0xA9B0C8 + model * sizeof(void*));
    if (!info || Field<std::uint8_t>(info, 0xC) != 255 || Field<std::uint8_t>(info, 0xD) ||
        (pass == Pass::Visible && (Field<std::uint8_t>(info, 0x13) & 1)))
        return false;
    using Tag = bool(__cdecl*)(const void*);
    if (reinterpret_cast<Tag>(0x49CCE0)(entity))
        return false;
    const auto* atomic = Field<const void*>(entity, 0x18);
    const auto* pipeline = Game<const void*>(0xC02C1C);
    if (!atomic || !pipeline || Field<std::uint8_t>(atomic, 0) != 1 ||
        Field<std::uintptr_t>(atomic, 0x48) != 0x7491C0 || Field<const void*>(atomic, 0x6C) != pipeline)
        return false;
    const auto* frame = Field<const void*>(atomic, 4);
    const auto* geometry = Field<const void*>(atomic, 0x18);
    if (!frame || !geometry || Field<void*>(frame, 0xA0) != frame || (Field<unsigned char>(frame, 3) & 3) != 0 ||
        (Field<unsigned>(geometry, 8) & ~1u) != 0x2E || Field<unsigned short>(geometry, 0xC) ||
        Field<unsigned>(geometry, 0x18) != 1 || Field<unsigned>(geometry, 0x1C) != 1)
        return false;
    const auto* entry = Field<const Entry*>(geometry, 0x58);
    const auto* mesh = Field<const void*>(geometry, 0x54);
    if (!entry || !mesh || !entry->indices || !entry->streams[0].buffer || !entry->declaration || !entry->meshCount ||
        entry->meshCount > 64 || entry->meshCount != Field<unsigned short>(mesh, 4) ||
        entry->serial != Field<unsigned short>(mesh, 6) ||
        (entry->primitive != D3DPT_TRIANGLELIST && entry->primitive != D3DPT_TRIANGLESTRIP) ||
        (entry->link.next && (!entry->link.prev || !Game<void*>(0xC97B24) || Game<unsigned>(0xC9BC58) > 0x10000)))
        return false;
    item.entity = entity;
    item.atomic = atomic;
    item.frame = frame;
    item.geometry = geometry;
    item.entry = entry;
    item.culling = flags & 0x08000000;
    std::memcpy(item.matrix.data(), static_cast<const std::byte*>(frame) + 0x50, 64);
    std::memcpy(item.bounds.data(), static_cast<const std::byte*>(atomic) + 0x20, 16);
    return true;
}

template <class ReadDraw>
bool DescribeDraws(const Item& item, bool watched, ReadDraw&& readDraw, bool alpha = false)
{
    const auto* entry = item.entry;
    const auto* meshes = reinterpret_cast<const Mesh*>(entry + 1);
    const auto rasterOffset = Game<unsigned>(0xB4E9E0);
    const auto anisoOffset = Game<unsigned>(0xC9A5E8);
    if (rasterOffset < 52 || rasterOffset > 1024 || anisoOffset > 1024)
        return false;
    for (unsigned i = 0; i < entry->meshCount; ++i)
    {
        const auto& m = meshes[i];
        auto* material = m.material;
        if (!material || (!alpha && m.alpha) || m.shader || !m.triangles || Field<unsigned char>(material, 7) != 255 ||
            (Field<unsigned>(material, 0x10) & 1))
            return false;
        const auto* texture = Field<const void*>(material, 0);
        const void* raster = nullptr;
        const void* parent = nullptr;
        IDirect3DTexture9* deviceTexture = nullptr;
        if (texture)
        {
            raster = Field<const void*>(texture, 0);
            if (!raster || (!alpha && Field<unsigned char>(raster, rasterOffset + 8)) ||
                Field<void*>(raster, rasterOffset + 4))
                return false;
            deviceTexture = Field<IDirect3DTexture9*>(raster, rasterOffset);
            if (!deviceTexture || (Field<std::uint8_t>(raster, 0x20) & 7) != 4)
                return false;
            parent = Field<const void*>(raster, 0);
            if (!parent)
                parent = raster;
        }
        if (watched &&
            !assets::CanWatch(deviceTexture, entry->streams[0].buffer, entry->streams[1].buffer, entry->indices))
            return false;
        const DrawStamp stamp{{Address(material),
                               Address(texture),
                               Address(raster),
                               Address(parent),
                               Address(deviceTexture),
                               Address(entry->streams[0].buffer),
                               Address(entry->streams[1].buffer),
                               Address(entry->indices),
                               Address(entry->declaration),
                               entry->primitive,
                               entry->streams[0].offset,
                               entry->streams[0].stride,
                               entry->streams[1].offset,
                               entry->streams[1].stride,
                               entry->useOffsets,
                               m.indices,
                               m.minimumVertex,
                               m.baseVertex,
                               m.vertices,
                               m.start,
                               m.triangles,
                               Field<unsigned>(material, 4),
                               Field<unsigned>(material, 12),
                               Field<unsigned>(material, 16),
                               Field<unsigned>(material, 20),
                               texture ? Field<unsigned>(texture, 0x50) : 0u,
                               texture && anisoOffset ? Field<unsigned char>(texture, anisoOffset) : 0u,
                               entry->serial}};
        if (!readDraw(stamp, parent, deviceTexture))
            return false;
    }
    return true;
}

std::size_t layerPixels = 0;

class Layer
{
  public:
    std::size_t Pixels() const noexcept
    {
        return static_cast<std::size_t>(width_) * height_;
    }

    void Reset() noexcept
    {
        layerPixels -= Pixels();
        modifiers_.reset();
        state_.reset();
        shader_.reset();
        colorSurface_.reset();
        depthSurface_.reset();
        color_.reset();
        depth_.reset();
        width_ = height_ = 0;
    }

    bool Initialize(IDirect3DDevice9& device, const Camera& camera) noexcept
    {
        if (width_ == camera.width && height_ == camera.height && state_)
            return true;
        Reset();
        const auto pixels = static_cast<std::size_t>(camera.width) * camera.height;
        if (pixels > kLayerBudgetPixels - layerPixels)
            return false;

        constexpr auto intz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
        IDirect3DTexture9* texture = nullptr;
        if (FAILED(device.CreateTexture(camera.width, camera.height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                        D3DPOOL_DEFAULT, &texture, nullptr)))
            return false;
        color_.reset(texture);
        if (FAILED(device.CreateTexture(camera.width, camera.height, 1, D3DUSAGE_DEPTHSTENCIL, intz, D3DPOOL_DEFAULT,
                                        &texture, nullptr)))
        {
            Reset();
            return false;
        }
        depth_.reset(texture);
        IDirect3DSurface9* textureSurface = nullptr;
        if (FAILED(color_->GetSurfaceLevel(0, &textureSurface)))
        {
            Reset();
            return false;
        }
        colorSurface_.reset(textureSurface);
        if (FAILED(depth_->GetSurfaceLevel(0, &textureSurface)))
        {
            Reset();
            return false;
        }
        depthSurface_.reset(textureSurface);
        IDirect3DPixelShader9* compiled = nullptr;
        if (FAILED(device.CreatePixelShader(reinterpret_cast<const DWORD*>(kLayerPixelShader), &compiled)))
        {
            Reset();
            return false;
        }
        shader_.reset(compiled);
        if (!RecordStateBlock(device, modifiers_) || !RecordStateBlock(device, state_))
        {
            Reset();
            return false;
        }
        width_ = camera.width;
        height_ = camera.height;
        layerPixels += pixels;
        return true;
    }

    bool Bake(IDirect3DDevice9& device, void* const* visible, unsigned begin, unsigned end) noexcept
    {
        IDirect3DSurface9* dst = nullptr;
        if (FAILED(device.GetRenderTarget(0, &dst)) || !dst)
            return false;
        const Com<IDirect3DSurface9> target(dst);
        if (FAILED(device.GetDepthStencilSurface(&dst)) || !dst)
            return false;
        const Com<IDirect3DSurface9> depth(dst);
        D3DSURFACE_DESC desc{};
        // ReadState requires stencil to be disabled. Both layouts provide
        // the same 24-bit fixed-point depth for the layer.
        if (FAILED(depth->GetDesc(&desc)) || (desc.Format != D3DFMT_D24S8 && desc.Format != D3DFMT_D24X8) ||
            desc.MultiSampleType != D3DMULTISAMPLE_NONE || desc.Width != width_ || desc.Height != height_)
            return false;
        const auto restore = [&] {
            const auto a = device.SetDepthStencilSurface(nullptr);
            const auto b = device.SetRenderTarget(0, target.get());
            const auto c = device.SetDepthStencilSurface(depth.get());
            return SUCCEEDED(a) && SUCCEEDED(b) && SUCCEEDED(c);
        };
        if (FAILED(device.SetDepthStencilSurface(nullptr)) || FAILED(device.SetRenderTarget(0, colorSurface_.get())) ||
            FAILED(device.SetDepthStencilSurface(depthSurface_.get())) ||
            FAILED(device.Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1, 0)))
        {
            restore();
            return false;
        }
        RenderStock(visible, begin, end);
        return restore();
    }

    bool Compose(IDirect3DDevice9& device) noexcept
    {
        if (!state_ || FAILED(state_->Capture()))
            return false;
        bool ok = SUCCEEDED(modifiers_->Apply());
        struct QuadVertex
        {
            float x, y, z, w, u, v;
        };
        const float x = static_cast<float>(width_) - .5f, y = static_cast<float>(height_) - .5f;
        const QuadVertex quad[]{
            {-.5f, -.5f, 0, 1, 0, 0}, {x, -.5f, 0, 1, 1, 0}, {-.5f, y, 0, 1, 0, 1}, {x, y, 0, 1, 1, 1}};
        if (ok)
            ok = SUCCEEDED(device.DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(QuadVertex)));
        return SUCCEEDED(state_->Apply()) && ok;
    }

  private:
    bool RecordStateBlock(IDirect3DDevice9& device, Com<IDirect3DStateBlock9>& destination) noexcept
    {
        if (FAILED(device.BeginStateBlock()))
            return false;
        bool ok = true;
        const auto set = [&](D3DRENDERSTATETYPE id, DWORD value) { ok &= SUCCEEDED(device.SetRenderState(id, value)); };
        set(D3DRS_CULLMODE, D3DCULL_NONE);
        set(D3DRS_ALPHABLENDENABLE, FALSE);
        set(D3DRS_ALPHATESTENABLE, FALSE);
        set(D3DRS_FOGENABLE, FALSE);
        set(D3DRS_ZENABLE, TRUE);
        set(D3DRS_ZWRITEENABLE, TRUE);
        set(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        set(D3DRS_COLORWRITEENABLE, 15);
        ok &= SUCCEEDED(device.SetVertexShader(nullptr));
        ok &= SUCCEEDED(device.SetPixelShader(shader_.get()));
        ok &= SUCCEEDED(device.SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1));
        ok &= SUCCEEDED(device.SetTexture(0, color_.get()));
        ok &= SUCCEEDED(device.SetTexture(1, depth_.get()));
        for (unsigned i = 0; i < 2; ++i)
        {
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT));
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT));
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_SRGBTEXTURE, FALSE));
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP));
            ok &= SUCCEEDED(device.SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP));
        }
        ok &= SUCCEEDED(device.SetStreamSource(0, nullptr, 0, 0)); // DrawPrimitiveUP clears the current stream.
        IDirect3DStateBlock9* block = nullptr;
        const auto result = device.EndStateBlock(&block);
        Com<IDirect3DStateBlock9> created(block);
        if (!ok || FAILED(result) || !created)
            return false;
        destination = std::move(created);
        return true;
    }

    unsigned width_ = 0, height_ = 0;
    Com<IDirect3DTexture9> color_, depth_;
    Com<IDirect3DSurface9> colorSurface_, depthSurface_;
    Com<IDirect3DPixelShader9> shader_;
    Com<IDirect3DStateBlock9> state_, modifiers_;
};

constexpr unsigned kMaxSpans = 4;

struct Span
{
    unsigned begin = 0, end = 0;
    std::vector<Item> items;
    std::vector<DrawStamp> draws;
    std::vector<const void*> resources;
    IDirect3DTexture9* sample = nullptr;

    void Clear() noexcept
    {
        begin = end = 0;
        sample = nullptr;
        items.clear();
        draws.clear();
        resources.clear();
    }
};

struct CachedSpan
{
    Layer layer;
    State state{};
    unsigned age = 0;
    bool ready = false, stateKnown = false;

    void Invalidate() noexcept
    {
        ready = false;
        age = 0;
        stateKnown = false;
    }
};

void ResetLayers(void*) noexcept;

class Renderer
{
  public:
    explicit Renderer(Pass pass) noexcept : pass_(pass) {}

    bool Prepare(unsigned count, IDirect3DDevice9& device, const Camera& camera)
    {
        if (device_ != &device)
        {
            Reset();
            device_ = &device;
            observed_ = false;
            savedCount_ = 0;
        }
        // Count wall time, not trial frames. A disabled pass may go several
        // seconds between trials and must not spend each one counting down.
        if (retryInitAt_)
        {
            if (GetTickCount64() < retryInitAt_)
                return false;
            retryInitAt_ = 0;
        }
        if (!(camera_ == camera))
        {
            camera_ = camera;
            InvalidateSpans();
            savedCount_ = 0;
            retryFrames_ = 4;
            return false;
        }
        if (retryFrames_)
        {
            --retryFrames_;
            return false;
        }
        Regions memory;
        if (!StockLoop(pass_, memory) || !NativeContracts(memory) || !KnownBuildingPipeline())
        {
            savedCount_ = 0;
            InvalidateSpans();
            return false;
        }

        if (observed_ && (!assets::HooksIntact() || !assets::DeviceHooksIntact(&device)))
        {
            // A wrapper may have changed resources while the observers were
            // disconnected. Rebuild from native draws when they return.
            savedCount_ = 0;
            InvalidateSpans();
            return false;
        }

        if (observed_ && savedCount_)
        {
            const auto revision = assets::Current(pass_);
            if (revision.pending)
            {
                InvalidateSpans();
                return false;
            }
            if (revision.content == version_ && (pass_ == Pass::Visible || CheckSpans(count)))
                return true;
            savedCount_ = 0;
            InvalidateSpans();
            return false;
        }

        const auto imagePixels = static_cast<std::size_t>(camera.width) * camera.height;
        std::size_t retained = 0;
        for (const auto& span : layers_)
            retained += span.layer.Pixels();
        auto available = kLayerBudgetPixels - layerPixels + retained;
        if (pass_ == Pass::Visible && lodHookInstalled && Game<int>(0xB76840) >= 16)
            available = (std::min)(available, kLayerBudgetPixels / 2);
        const auto limit = (std::min)(kMaxSpans, static_cast<unsigned>(available / imagePixels));
        SelectSpans(count, limit);
        for (unsigned i = nextCount_; i < layers_.size(); ++i)
        {
            layers_[i].layer.Reset();
            layers_[i].Invalidate();
        }
        if (!nextCount_)
        {
            retryFrames_ = 15;
            return false;
        }

        if (!observed_)
        {
            const auto* entry = next_[0].items[0].entry;
            const auto end = next_.begin() + nextCount_;
            const auto found =
                std::find_if(next_.begin(), end, [](const Span& span) { return span.sample != nullptr; });
            auto* texture = found != end ? found->sample : nullptr;
            if (!texture && !assets::DeviceHooksIntact(&device))
            {
                retryFrames_ = 15;
                return false;
            }
            if (!layers_[0].layer.Initialize(device, camera) ||
                !assets::InstallDevice(&device, texture, entry->streams[0].buffer, entry->indices, nullptr,
                                       &ResetLayers))
            {
                // A failed allocation or a busy resource observer need not
                // disable this pass for the entire device lifetime.
                Reset();
                retryInitAt_ = GetTickCount64() + 2000;
                return false;
            }
            observed_ = true;
        }

        if (!assets::HooksIntact() || !assets::DeviceHooksIntact(&device))
            return false;

        const auto revision = assets::Current(pass_);
        if (revision.pending)
        {
            for (auto& part : layers_)
                part.Invalidate();
            return false;
        }

        std::swap(saved_, next_);
        watched_.clear();
        for (unsigned i = 0; i < nextCount_; ++i)
        {
            const auto& part = saved_[i];
            watched_.insert(watched_.end(), part.resources.begin(), part.resources.end());
        }
        std::sort(watched_.begin(), watched_.end(), std::less<const void*>{});
        watched_.erase(std::unique(watched_.begin(), watched_.end()), watched_.end());
        if (assets::Watch(pass_, watched_.data(), watched_.size()))
        {
            savedCount_ = nextCount_;
            version_ = assets::Current(pass_).content;
        }
        else
        {
            retryFrames_ = 15;
        }
        return false;
    }

    void DrawLods(unsigned count) noexcept
    {
        unsigned cursor = 0;
        for (unsigned i = 0; i < savedCount_; ++i)
        {
            const auto& span = saved_[i];
            RenderStock(List(), cursor, span.begin);
            RenderSpan(*device_, camera_, span, layers_[i]);
            cursor = span.end;
        }
        RenderStock(List(), cursor, count);
    }

    unsigned NextVisibleSpan(unsigned slot) const noexcept
    {
        return slot < savedCount_ ? saved_[slot].begin : kNoVisibleSpan;
    }

    unsigned DrawVisibleSpan(unsigned index, unsigned slot, unsigned count) noexcept
    {
        const auto& span = saved_[slot];
        if (!CheckSpan(span, count))
        {
            savedCount_ = 0;
            InvalidateSpans();
            return index;
        }
        RenderSpan(*device_, camera_, span, layers_[slot]);
        return span.end - 1;
    }

    void Reset() noexcept
    {
        observed_ = false;
        retryInitAt_ = 0;
        retryFrames_ = 0;
        savedCount_ = 0;
        for (auto& cached : layers_)
        {
            cached.layer.Reset();
            cached.Invalidate();
        }
    }

  private:
    void* const* List() const noexcept
    {
        return pass_ == Pass::Lod ? Game<void* [kMaxVisible]>(0xB748F8) : visibleList;
    }

    void InvalidateSpans() noexcept
    {
        for (auto& span : layers_)
            span.Invalidate();
    }

    bool CheckSpan(const Span& span, unsigned count) const noexcept
    {
        const auto* visible = List();
        if (span.end >= count)
            return false;
        unsigned draw = 0;
        for (unsigned i = span.begin; i < span.end; ++i)
        {
            Item current;
            if (!ReadObject(visible[i], current, pass_) || !(current == span.items[i - span.begin]) ||
                !DescribeDraws(current, true, [&](const DrawStamp& stamp, const void*, IDirect3DTexture9*) noexcept {
                    return draw < span.draws.size() && stamp == span.draws[draw++];
                }))
                return false;
        }
        return draw == span.draws.size();
    }

    bool CheckSpans(unsigned count) const noexcept
    {
        return std::all_of(saved_.begin(), saved_.begin() + savedCount_,
                           [&](const Span& span) { return CheckSpan(span, count); });
    }

    bool AddToRun(const Item& item)
    {
        if (!DescribeDraws(item, observed_,
                           [&](const DrawStamp& stamp, const void* raster, IDirect3DTexture9* texture) {
                               D3DSURFACE_DESC surface{};
                               if (run_.draws.size() >= kMaxDraws ||
                                   (texture && (FAILED(texture->GetLevelDesc(0, &surface)) ||
                                                (surface.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)))))
                                   return false;
                               run_.draws.push_back(stamp);
                               run_.resources.push_back(raster);
                               run_.resources.push_back(texture);
                               if (!run_.sample)
                                   run_.sample = texture;
                               return true;
                           }))
            return false;
        run_.resources.push_back(item.geometry);
        run_.resources.push_back(item.entry);
        run_.resources.push_back(item.entry->streams[0].buffer);
        run_.resources.push_back(item.entry->streams[1].buffer);
        run_.resources.push_back(item.entry->indices);
        run_.items.push_back(item);
        return true;
    }

    void SelectSpans(unsigned count, unsigned limit)
    {
        nextCount_ = 0;
        for (auto& span : next_)
            span.Clear();
        run_.Clear();
        std::array<double, 4> farEquation{};
        for (unsigned i = 0; i < 4; ++i)
            for (unsigned j = 0; j < 4; ++j)
                farEquation[i] += static_cast<double>(camera_.view.m[i][j]) *
                                  (static_cast<double>(camera_.projection.m[j][2]) - camera_.projection.m[j][3]);

        const auto* visible = List();
        for (unsigned i = 0; i <= count; ++i)
        {
            Item item;
            const auto drawSize = run_.draws.size(), resourceSize = run_.resources.size();
            if (i < count && ReadObject(visible[i], item, pass_) && FarPlaneSafe(farEquation, item) && AddToRun(item))
                continue;

            run_.draws.resize(drawSize);
            run_.resources.resize(resourceSize);
            const bool hasNativeEdges = run_.items.size() >= 10;
            if (hasNativeEdges)
            {
                // Keep both edges native. The first draw establishes the
                // incoming opaque state, and the last establishes the state
                // expected by the next object, including its texture state.
                const auto* tail = run_.items.back().entry;
                const auto* head = run_.items.front().entry;
                run_.draws.resize(run_.draws.size() - tail->meshCount);
                run_.resources.resize(run_.resources.size() - tail->meshCount * 2 - kResourcesPerItem);
                run_.items.pop_back();
                run_.draws.erase(run_.draws.begin(), run_.draws.begin() + head->meshCount);
                run_.resources.erase(run_.resources.begin(),
                                     run_.resources.begin() + head->meshCount * 2 + kResourcesPerItem);
                run_.items.erase(run_.items.begin());
                ++run_.begin;
            }
            const unsigned minimumDraws = pass_ == Pass::Visible ? 32 : 64;
            if (hasNativeEdges && run_.draws.size() >= minimumDraws && limit)
            {
                run_.end = i - 1;
                if (nextCount_ < limit)
                    std::swap(run_, next_[nextCount_++]);
                else
                {
                    auto* smallest =
                        std::min_element(next_.data(), next_.data() + nextCount_,
                                         [](const auto& a, const auto& b) { return a.draws.size() < b.draws.size(); });
                    if (run_.draws.size() > smallest->draws.size())
                        std::swap(run_, *smallest);
                }
            }
            run_.Clear();
            run_.begin = i + 1;
        }
        std::sort(next_.begin(), next_.begin() + nextCount_,
                  [](const auto& a, const auto& b) { return a.begin < b.begin; });
    }

    void RenderSpan(IDirect3DDevice9& device, const Camera& camera, const Span& span, CachedSpan& cached) noexcept
    {
        reinterpret_cast<void(__cdecl*)()>(0x7FC200)();
        State state{};
        Camera current;
        const auto revision = assets::Current(pass_);
        if (revision.content != version_ || revision.pending || !ReadState(device, state) ||
            !ReadCamera(device, current) || !(camera == current))
        {
            cached.Invalidate();
            RenderStock(List(), span.begin, span.end);
            return;
        }
        if (!cached.stateKnown || !(state == cached.state))
        {
            cached.state = state;
            cached.age = 0;
            cached.ready = false;
            cached.stateKnown = true;
        }
        if ((!cached.ready && ++cached.age < 6) || !cached.layer.Initialize(device, camera))
        {
            RenderStock(List(), span.begin, span.end);
            return;
        }
        if (cached.ready)
        {
            bool used = false;
            {
                assets::CacheLease lease(pass_, version_);
                used = bool(lease) && cached.layer.Compose(device);
            }
            if (used)
            {
                frame_tuning::Reused(pass_ == Pass::Lod ? frame_tuning::Pass::Lod : frame_tuning::Pass::World,
                                     frame_tuning::Source::Layer);
                features::UsedOnce(pass_ == Pass::Lod ? features::Lod : features::Visible);
                VisitStock(List(), span.begin, span.end);
                return;
            }
        }
        else if (cached.layer.Bake(device, List(), span.begin, span.end) && cached.layer.Compose(device))
        {
            const auto after = assets::Current(pass_);
            cached.ready = after.content == version_ && !after.pending;
            return;
        }

        cached.Invalidate();
        RenderStock(List(), span.begin, span.end);
    }

    const Pass pass_;
    IDirect3DDevice9* device_ = nullptr;
    Camera camera_{};
    std::array<CachedSpan, kMaxSpans> layers_;
    std::array<Span, kMaxSpans> saved_, next_;
    Span run_;
    std::vector<const void*> watched_;
    unsigned savedCount_ = 0, nextCount_ = 0, retryFrames_ = 0;
    std::uint64_t version_ = 0;
    ULONGLONG retryInitAt_ = 0;
    bool observed_ = false;
};

struct Renderers
{
    Renderer visible{Pass::Visible};
    Renderer lod{Pass::Lod};
};

Renderers* renderers = nullptr;

void ResetLayers(void*) noexcept
{
    if (renderers)
    {
        renderers->visible.Reset();
        renderers->lod.Reset();
    }
}

Renderer* Prepare(Pass pass, int count) noexcept
{
    // Baked layers omit native draws, so they cannot rely on command comparison.
    if (!assets::FullObservation())
        return nullptr;
    auto* device = Game<IDirect3DDevice9*>(0xC97C28);
    if (!device || count < 16 || count > static_cast<int>(kMaxVisible) ||
        reinterpret_cast<bool(__cdecl*)()>(0x7034F0)())
        return nullptr;
    Camera camera;
    if (!ReadCamera(*device, camera))
        return nullptr;

    if (!renderers)
        renderers = new (std::nothrow) Renderers;
    if (!renderers)
        return nullptr;
    auto& renderer = pass == Pass::Lod ? renderers->lod : renderers->visible;
    try
    {
        return renderer.Prepare(static_cast<unsigned>(count), *device, camera) ? &renderer : nullptr;
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}

unsigned visibleSlot = 0;

// Early playback covers the native rigid-building pipeline and its cache
// writes. A substituted function can still use ordinary recorded playback.
constexpr Region earlyReplayCode[]{
    {0x756D90, 0x51, 0x43CC7964DB692D99ull}, // clipping
    {0x7FA520, 0x140, 0x9ED82584F6D7D1AEull}, // world transform
    {0x7FA090, 0x12A, 0x23BDC705B552EB61ull}, // vertex streams
    {0x7FC4D0, 0x5E8, 0x016E2707405B4C81ull}, // surface properties
    {0x7FE0A0, 0xEB, 0xC3A8DD042342F026ull}, // vertex alpha
    {0x7FA1C0, 0x24, 0xD566E9072A1FDB5Eull}, // index buffer
    {0x7F9F70, 0x38, 0x2C2AE2ED8DF54DE7ull}, // declaration
    {0x7F9FF0, 0x33, 0xED60596278DF7EEFull}, // pixel shader
    {0x7F9FB0, 0x33, 0x595850FF8C087CCFull}, // vertex shader
    {0x7FC2D0, 0x43, 0x3D7608E28E90AB3Bull}, // render-state setter
    {0x7F0990, 0x1F, 0x4622BEB3E5827105ull}, // frame LTM
    {0x749330, 0x147, 0xE138E3A5A8E6D6A8ull}, // world sphere
    {0x7FAD30, 0x52, 0x14E944DC1F8F9755ull}, // sphere vs frustum
    {0x5DA640, 0x52, 0x297038EC71683EBDull}, // unlit draw
    {0x7FDCD0, 0x177, 0xF1AFA971C427D6F8ull}, // raster binding
    {0x7FC320, 0x12, 0xBEFE0211BE489A71ull}, // render-state getter
    {0x7FA320, 0x32, 0xF3D92B462B322519ull}, // indexed draw
    {0x7FC340, 0x5A, 0x337F4B1138807123ull}, // texture-stage setter
    {0x805710, 0x9F, 0x637FF8574BE62CD6ull}, // pipeline runner
    {0x757400, 0x1EB, 0x6B12641522978CE5ull}, // atomic lighting
    {0x553DC0, 0x45, 0x0A176C8188CBEAABull}, // entity lighting
    {0x553370, 0x1A, 0xFE779D6890A46457ull}, // remove entity lighting
    {0x49CCE0, 0x4A, 0x6139D2C2BD3A79C2ull}, // tag check
    {0x7034F0, 0x21, 0xA64DBC69696F200Eull}, // vision effects
    {0x756600, 0x10C, 0x1929958174BBB66Eull}, // enable lights
    {0x7F0340, 0x17, 0x8BA44A77E95BBA18ull}, // dirty frame
    {0x4096D0, 0x05, 0xDEEEA17B881D9356ull}, // streaming LRU thunk, 1.0 US
    {0x156D750, 0x4B, 0xA12CA99E11AE6DD0ull}, // streaming LRU and its last-used link
};

bool EarlyReplayCodeIntact() noexcept
{
    Regions memory;
    for (const auto& code : earlyReplayCode)
    {
        if (Matches(code, memory)) continue;
        sap_menu::earlyChanged.store(static_cast<unsigned>(code.address), std::memory_order_relaxed);
        features::Set(features::Early, features::External);
#ifdef SAP_BENCHMARK
        static const bool noted = [&] {
            char line[64];
            sprintf_s(line, "early_changed_code_%08X", static_cast<unsigned>(code.address));
            sap_benchmark::BootMarker(line);
            for (const auto& region : earlyReplayCode)
                if (!Matches(region, memory))
                {
                    sprintf_s(line, "early_mismatch_%08X", static_cast<unsigned>(region.address));
                    sap_benchmark::BootMarker(line);
                }
            return true;
        }();
        (void)noted;
#endif
        return false;
    }
    if (sap_menu::earlyChanged.exchange(0, std::memory_order_relaxed))
        features::Set(features::Early, features::Waiting);
    return true;
}

bool AppendWorldLights(const void* engine, std::vector<std::uint32_t>& words)
{
    if (Game<unsigned>(0xC926CC) || Game<unsigned>(0xC926D8))
        return false;
    const auto* world = Field<const std::byte*>(engine, 4);
    words.push_back(Address(world));
    if (!world)
        return true;

    const auto* end = world + 0x3C;
    auto* link = Field<const std::byte*>(end, 0);
    unsigned count = 0;
    for (; link != end; link = Field<const std::byte*>(link, 0))
    {
        if (!link || ++count > 32)
            return false;
        const auto* light = link - 0x34;
        // This geometry has no normals. The native callback ignores
        // directional lights and only accumulates these RGB values.
        if ((Field<unsigned char>(light, 2) & 1) && Field<unsigned char>(light, 1) != 1)
        {
            words.push_back(Address(light));
            for (unsigned channel = 0; channel < 3; ++channel)
                words.push_back(Field<std::uint32_t>(light, 0x18 + channel * 4));
        }
    }
    return true;
}

bool ReadEarlyReplayInputs(const void* const* entities, unsigned count, Pass pass, world_packets::ReplayInputs& input)
{
    SAP_TIME(Validate);
    const auto* engine = Game<const void*>(0xC97B24);
    const auto* heap = Game<const void*>(0xC9A6B0);
    const auto* pipeline = Game<const void*>(0xC02C1C);
    if (!engine || !heap || !pipeline || Field<unsigned>(heap, 0x18) || Field<unsigned>(pipeline, 0x10) ||
        Field<std::uintptr_t>(engine, 0x20) != 0x7FE420 || Game<const void*>(0xC9BC40))
        return false;
    const auto* camera = Field<const void*>(engine, 0);
    if (!camera)
        return false;

    auto& words = input.words;
    words.clear();
    input.draws = 0;
    words.push_back(_mm_getcsr() & ~0x3fu);
    unsigned short x87;
    __asm fnstcw x87
    words.push_back(x87);
    words.push_back(Address(engine));
    words.push_back(Address(pipeline));
    const auto* node = Field<const void*>(pipeline, 8);
    const auto* callbacks = Field<const std::uintptr_t*>(node, 0x14);
    words.push_back(callbacks[2]);
    words.push_back(Game<unsigned>(0xB4E9E0));
    words.push_back(Game<unsigned>(0xC9A5E8));
    words.push_back(Game<unsigned>(0x8D12C4));
    if (pass == Pass::Alpha)
        words.push_back(Game<int>(0xB72914));
    const auto lightCount = words.size();
    words.push_back(0);
    if (!AppendWorldLights(engine, words))
        return false;
    words[lightCount] = static_cast<unsigned>(words.size() - lightCount - 1);

    using InsideFrustum = int(__cdecl*)(const void*, const void*);
    constexpr auto FrustumTest = 0x7FAD30;
    Regions memory;
    const bool nativeObject = SupportsObjectPackets(memory, true);
    for (unsigned i = 0; i < count; ++i)
    {
        Item item;
        if (!ReadObject(entities[i], item, pass, nativeObject, true) || Field<unsigned>(item.entity, 0x1C) & 0x2000 ||
            Field<unsigned char>(item.atomic, 3) & 1 || Field<unsigned char>(item.atomic, 0x4C) & 2 ||
            Field<int>(item.geometry, 0x14) <= 0)
            return false;
        if (input.draws + item.entry->meshCount > 512)
            return false;

        words.insert(words.end(), {Address(item.entity), Address(item.atomic), Address(item.geometry),
                                  Address(item.entry), Address(item.frame), item.culling,
                                  Field<unsigned>(item.geometry, 8), item.entry->meshCount});
        if (pass == Pass::Alpha)
        {
            const auto model = Field<unsigned short>(item.entity, 0x22);
            const auto* info = Game<void*>(0xA9B0C8 + model * sizeof(void*));
            words.push_back(Field<unsigned short>(info, 0x12));
        }
        words.insert(words.end(), item.matrix.begin(), item.matrix.end());
        const auto* sphere = static_cast<const std::byte*>(item.atomic) + 0x2C;
        words.push_back(reinterpret_cast<InsideFrustum>(FrustumTest)(camera, sphere) != 0);
        if (!DescribeDraws(item, true, [&](const DrawStamp& draw, const void*, IDirect3DTexture9*) {
                words.insert(words.end(), draw.fields.begin(), draw.fields.end());
                return true;
            }, pass == Pass::Alpha))
            return false;
        input.draws += item.entry->meshCount;
    }
    return true;
}

void TouchEarlyReplayResources(const void* const* entities, unsigned count) noexcept
{
    using MarkStreamed = void(__cdecl*)(const void*);
    for (unsigned i = 0; i < count; ++i)
    {
        const auto* entity = entities[i];
        TouchResource(Field<void*>(entity, 0x18));
        reinterpret_cast<MarkStreamed>(0x4096D0)(Field<const void*>(entity, 0x28));
    }
}

struct PacketRanges
{
    struct Range
    {
        unsigned begin, end;
    };
    std::array<Range, 16> ranges{};
    unsigned count = 0, slot = 0;
    bool earlyReplay = false;

    unsigned Next() const noexcept
    {
        return slot < count ? ranges[slot].begin : kNoVisibleSpan;
    }

    bool Prepare(Pass pass, int total, bool tryEarly) noexcept
    {
        SAP_TIME(Prepare);
        count = slot = 0;
        auto* device = Game<IDirect3DDevice9*>(0xC97C28);
        Regions memory;
        SAP_EVENT(Trial);
        if (total < 16 || total > static_cast<int>(kMaxVisible))
        {
            SAP_EVENT(SizeSkip);
            return false;
        }
        if (!device || !world_packets::Available(device, memory))
        {
            SAP_EVENT(DeviceSkip);
            return false;
        }
        if (!StockLoop(pass, memory))
        {
            SAP_EVENT(LoopSkip);
            return false;
        }
        if (!NativeContracts(memory))
        {
            SAP_EVENT(ContractSkip);
            return false;
        }
        if (!KnownBuildingPipeline())
        {
            SAP_EVENT(PipelineSkip);
            return false;
        }
        if (reinterpret_cast<bool(__cdecl*)()>(0x7034F0)())
        {
            SAP_EVENT(SceneSkip);
            return false;
        }
        world_packets::BeginFrame(Game<unsigned>(0xB7CB4C));
        auto* const* list = List(pass);
        const auto size = static_cast<unsigned>(total);
        const auto objectPackets = SupportsObjectPackets(memory);
        const auto inspect = [&](unsigned i) -> unsigned {
            Item item;
            const bool object = ReadObject(list[i], item, pass, objectPackets, true);
            if (!object ||
                !DescribeDraws(item, true, [](const DrawStamp&, const void*, IDirect3DTexture9*) { return true; }))
            {
                if (object) SAP_EVENT(MaterialSkip);
                else SAP_EVENT(ObjectSkip);
                return 0;
            }
            SAP_EVENT(Eligible);
            return item.entry->meshCount;
        };
        const auto split = [&](unsigned i, unsigned length) {
            const auto hash = (Address(list[i]) >> 4) * 2654435761u;
            return length >= 88 || (length >= 40 && (hash ^ (hash >> 11)) % 37 == 0);
        };
        retained::FindRuns<16>(size, inspect, split,
            [&](unsigned begin, unsigned end, unsigned draws) { Add(begin, end, draws); });
        earlyReplay = count && tryEarly && EarlyReplayCodeIntact();
        return count != 0;
    }

    static void* const* List(Pass pass) noexcept
    {
        return pass == Pass::Lod ? Game<void* [kMaxVisible]>(0xB748F8) : visibleList;
    }

    void Add(unsigned begin, unsigned end, unsigned draws) noexcept
    {
        if (count < ranges.size() && end - begin >= 16 && draws >= 32)
        {
            SAP_EVENT(Accepted);
            ranges[count++] = {begin, end};
        }
        else if (begin < end)
            SAP_EVENT(ShortRun);
    }

    unsigned DrawNext(Pass pass) noexcept
    {
        const auto range = ranges[slot++];
        auto* const* list = List(pass);
        auto* const* entities = list + range.begin;
        const auto size = range.end - range.begin;
        if (world_packets::BeginRange(entities, size, pass, earlyReplay ? &ReadEarlyReplayInputs : nullptr))
            TouchEarlyReplayResources(entities, size);
        else
        {
            RenderStock(list, range.begin, range.end);
            world_packets::EndRange();
        }
        return range.end;
    }
};

PacketRanges visiblePackets, lodPackets;
bool useVisiblePackets = false;

// Baked layers require an identical camera across multiple frames. Keep
// moving scenes out of calibration and avoid scanning lists / querying
// render targets until the view settles. Full validation still runs on use.
struct ViewGate
{
    D3DMATRIX view{};
    unsigned consecutive = 0;

    bool Ready() noexcept
    {
        auto* device = Game<IDirect3DDevice9*>(0xC97C28);
        D3DMATRIX next;
        if (!device || !assets::FullObservation() || FAILED(device->GetTransform(D3DTS_VIEW, &next)))
        {
            consecutive = 0;
            return false;
        }
        if (!consecutive || !SameTransform(next, view))
        {
            view = next;
            consecutive = 1;
            return false;
        }
        if (consecutive < 5) ++consecutive;
        return consecutive == 5;
    }
};

unsigned __cdecl RenderVisible(unsigned index, const void* loopFrame, const void* currentEntity) noexcept
{
    SAP_TIME(Visible);
    const auto count = Game<int>(0xB76844);
    if (index == 0)
    {
        visibleSlot = 0;
        visibleLoopFrame = loopFrame;
        nextVisibleSpan = kNoVisibleSpan;
        if (count < 16 || count > static_cast<int>(kMaxVisible))
            return index;
        static ViewGate gate;
        const bool recording = world_packets::Recording();
        if (!recording && (!frame_tuning::MayProbe(frame_tuning::Pass::World) || !gate.Ready()))
            return index;
        const auto source = recording ? frame_tuning::Source::Packet : frame_tuning::Source::Layer;
        const bool packets = frame_tuning::Use(frame_tuning::Pass::World, source);
        const bool early = recording && assets::FullObservation() &&
                           frame_tuning::Use(frame_tuning::Pass::WorldEarly, frame_tuning::Source::Packet);
        if (!packets && !early)
            return index;
        Regions memory;
        visibleList = ReadVisibleList(memory, static_cast<unsigned>(count));
        if (!visibleList || visibleList[0] != currentEntity)
            return index;
        useVisiblePackets = recording && visiblePackets.Prepare(Pass::Visible, count, early);
        if (useVisiblePackets)
        {
            nextVisibleSpan = visiblePackets.Next();
            if (nextVisibleSpan == 0)
            {
                const auto end = visiblePackets.DrawNext(Pass::Visible);
                nextVisibleSpan = visiblePackets.Next();
                return end - 1;
            }
        }
        else if (auto* renderer = Prepare(Pass::Visible, count))
            nextVisibleSpan = renderer->NextVisibleSpan(0);
        return index;
    }
    if (visibleLoopFrame != loopFrame || index != nextVisibleSpan)
        return index;

    Regions memory;
    if (count <= 0 || index >= static_cast<unsigned>(count) ||
        ReadVisibleList(memory, static_cast<unsigned>(count)) != visibleList || visibleList[index] != currentEntity)
    {
        nextVisibleSpan = kNoVisibleSpan;
        return index;
    }
    if (useVisiblePackets)
    {
        if (visiblePackets.ranges[visiblePackets.slot].end > static_cast<unsigned>(count))
        {
            nextVisibleSpan = kNoVisibleSpan;
            return index;
        }
        const auto end = visiblePackets.DrawNext(Pass::Visible);
        nextVisibleSpan = visiblePackets.Next();
        return end - 1;
    }
    auto& renderer = renderers->visible;
    const auto consumed = renderer.DrawVisibleSpan(index, visibleSlot++, static_cast<unsigned>(count));
    nextVisibleSpan = renderer.NextVisibleSpan(visibleSlot);
    return consumed;
}

__declspec(naked) void HookVisible()
{
    __asm {
        cmp dword ptr [enabled], 0
        je stock
        test edi, edi
        jz attempt
        cmp edi, dword ptr [nextVisibleSpan]
        jne stock
    attempt:
        mov eax, esp
        push esi
        push eax
        push edi
        call RenderVisible
        add esp, 12
        cmp eax, edi
        je stock
        mov edi, eax
        jmp dword ptr [kVisibleAdvance]
    stock:
        mov al, [esi+36h]
        and al, 7
        cmp al, 1
        jmp dword ptr [kVisibleContinue]
    }
}

bool __cdecl RenderLods() noexcept
{
    SAP_TIME(Lod);
    if (!performance::IsEnabled())
        return false;
    const auto count = Game<int>(0xB76840);
    if (count < 16 || count > static_cast<int>(kMaxVisible))
        return false;
    static ViewGate gate;
    const bool recording = world_packets::Recording();
    if (!recording && (!frame_tuning::MayProbe(frame_tuning::Pass::Lod) || !gate.Ready()))
        return false;
    const auto source = recording ? frame_tuning::Source::Packet : frame_tuning::Source::Layer;
    const bool packets = frame_tuning::Use(frame_tuning::Pass::Lod, source);
    const bool early = recording && assets::FullObservation() &&
                       frame_tuning::Use(frame_tuning::Pass::LodEarly, frame_tuning::Source::Packet);
    if (!packets && !early)
        return false;
    if (recording && lodPackets.Prepare(Pass::Lod, count, early))
    {
        unsigned cursor = 0;
        auto* const* list = PacketRanges::List(Pass::Lod);
        while (lodPackets.slot < lodPackets.count)
        {
            RenderStock(list, cursor, lodPackets.Next());
            cursor = lodPackets.DrawNext(Pass::Lod);
        }
        RenderStock(list, cursor, static_cast<unsigned>(count));
        return true;
    }
    auto* renderer = Prepare(Pass::Lod, count);
    if (!renderer)
        return false;
    renderer->DrawLods(static_cast<unsigned>(count));
    return true;
}

struct AlphaLink
{
    const void* entity;
    void(__cdecl* draw)(const void*, float);
    float distance;
    const AlphaLink* previous;
};

bool AlphaRangeItem(const AlphaLink& link, unsigned& draws, bool objectPackets) noexcept
{
    Item item;
    if (reinterpret_cast<std::uintptr_t>(link.draw) != 0x732B40 ||
        !ReadObject(link.entity, item, Pass::Alpha, objectPackets, true, true) ||
        !DescribeDraws(item, true, [](const DrawStamp&, const void*, IDirect3DTexture9*) { return true; }, true))
        return false;
    draws += item.entry->meshCount;
    return true;
}

constexpr unsigned kAlphaMinEntities = 8;
constexpr unsigned kAlphaMinDraws = 16;
constexpr unsigned kAlphaWindowMinimum = 64;
constexpr unsigned kAlphaWindowLimit = 88;
constexpr unsigned kAlphaWindows = kMaxVisible / kAlphaWindowMinimum + 1;

struct AlphaWindow
{
    const AlphaLink* first = nullptr;
    const AlphaLink* end = nullptr;
    std::uint64_t hash = 0;
    unsigned count = 0;
    bool stable = false;
};

struct AlphaPlan
{
    std::array<AlphaWindow, kAlphaWindows> windows;
    unsigned count = 0;

    bool Prepare(const AlphaLink* first, const AlphaLink* head) noexcept
    {
        struct Signature
        {
            const void* firstEntity;
            decltype(AlphaLink::draw) firstDraw;
            std::uint64_t hash;
            unsigned count;
        };
        static std::array<Signature, kAlphaWindows> previous{};
        static unsigned previousCount = 0;

        const auto previousBoundary = [&](const AlphaLink* next) {
            for (unsigned i = 1; i < previousCount; ++i)
                if (previous[i].firstEntity == next->entity && previous[i].firstDraw == next->draw)
                    return true;
            return false;
        };
        // Allow a small insertion before a familiar boundary without shifting
        // all following packets. The draw recorder still caps each packet at 88.
        constexpr unsigned boundarySlack = 8;
        unsigned total = 0;
        auto* next = first;
        while (next != head)
        {
            if (count == windows.size())
                return false;
            auto& window = windows[count++];
            window.first = next;
            window.hash = 14695981039346656037ull;
            while (next != head)
            {
                if (!next || ++total > kMaxVisible)
                    return false;
                window.hash = (window.hash ^ Address(next->entity)) * 1099511628211ull;
                window.hash = (window.hash ^ reinterpret_cast<std::uintptr_t>(next->draw)) * 1099511628211ull;
                ++window.count;
                next = next->previous;
                if (!next || next == head || window.count == kAlphaWindowLimit + boundarySlack)
                    break;
                if (window.count >= kAlphaWindowMinimum && previousBoundary(next))
                    break;
                if (window.count == kAlphaWindowLimit)
                {
                    auto* lookahead = next;
                    unsigned distance = 0;
                    for (; distance < boundarySlack && lookahead && lookahead != head; ++distance)
                    {
                        if (previousBoundary(lookahead))
                            break;
                        lookahead = lookahead->previous;
                    }
                    if (distance == boundarySlack || !lookahead || lookahead == head)
                        break;
                }
            }
            window.end = next;
        }
        if (total < kAlphaMinEntities)
        {
            previousCount = 0;
            return false;
        }
        bool anyStable = false;
        for (unsigned i = 0; i < count; ++i)
        {
            auto& window = windows[i];
            const bool same =
                std::any_of(previous.begin(), previous.begin() + previousCount, [&](const Signature& prior) {
                    return prior.count == window.count && prior.hash == window.hash;
                });
            window.stable = window.count >= kAlphaMinEntities && same;
            anyStable |= window.stable;
        }
        for (unsigned i = 0; i < count; ++i)
            previous[i] = {windows[i].first->entity, windows[i].first->draw, windows[i].hash, windows[i].count};
        previousCount = count;
        return anyStable;
    }
};

void DrawNativeAlpha(const AlphaLink*& next) noexcept
{
    next->draw(next->entity, next->distance);
    next = next->previous;
}

bool __cdecl RenderAlphaPackets() noexcept
{
    SAP_TIME(Alpha);
    auto* const head = reinterpret_cast<const AlphaLink*>(0xC88120);
    auto* next = Game<const AlphaLink*>(0xC88140);
    if (!alphaPacketsInstalled || !world_packets::Recording() || !performance::IsEnabled() || next == head)
        return false;
    const bool packets = frame_tuning::Use(frame_tuning::Pass::Alpha, frame_tuning::Source::Packet);
    const bool early = assets::FullObservation() &&
                       frame_tuning::Use(frame_tuning::Pass::AlphaEarly, frame_tuning::Source::Packet);
    if (!packets && !early)
        return false;
    AlphaPlan plan;
    if (!plan.Prepare(next, head))
        return false;
    Regions memory;
    auto* device = Game<IDirect3DDevice9*>(0xC97C28);
    if (!device || !Matches({kAlphaContinue, 0x27, 0x1A93FDA91F6F5653ull}, memory) ||
        !world_packets::Available(device, memory) || !Matches({0x732B40, 0x133, 0xD0A8F2BD603C6A9Dull}, memory) ||
        !NativeContracts(memory) || !KnownBuildingPipeline() || reinterpret_cast<bool(__cdecl*)()>(0x7034F0)())
        return false;

    const auto objectPackets = SupportsObjectPackets(memory);
    const bool earlyReplay = early && EarlyReplayCodeIntact();
    world_packets::BeginFrame(Game<unsigned>(0xB7CB4C));
    for (unsigned i = 0; i < plan.count && next != head; ++i)
    {
        const auto& window = plan.windows[i];
        if (next != window.first)
            break;
        unsigned remaining = window.count;
        while (next != head && next != window.end && remaining)
        {
            if (!window.stable)
            {
                DrawNativeAlpha(next);
                --remaining;
                continue;
            }
            std::array<const AlphaLink*, kAlphaWindowLimit> links;
            std::array<const void*, links.size()> entities;
            unsigned count = 0, draws = 0;
            auto* last = next;
            while (last != head && last != window.end && count < remaining && count < links.size() &&
                   AlphaRangeItem(*last, draws, objectPackets))
            {
                links[count] = last;
                entities[count++] = last->entity;
                last = last->previous;
            }
            if (!count)
            {
                DrawNativeAlpha(next);
                --remaining;
                continue;
            }
            const bool packet = count >= kAlphaMinEntities && draws >= kAlphaMinDraws;
            if (packet && world_packets::BeginRange(entities.data(), count, Pass::Alpha,
                                                   earlyReplay ? &ReadEarlyReplayInputs : nullptr))
            {
                // Every callback in this packet was the native alpha callback,
                // and ReadEarlyReplayInputs excluded distance-based fades.
                TouchEarlyReplayResources(entities.data(), count);
                next = last;
                remaining -= count;
                continue;
            }
            unsigned drawn = 0;
            while (drawn < count && next == links[drawn])
            {
                DrawNativeAlpha(next);
                ++drawn;
            }
            remaining -= drawn;
            if (packet)
                world_packets::EndRange();
            if (drawn != count)
                break;
        }
        if (next != window.end)
            break;
    }
    while (next != head)
        DrawNativeAlpha(next);
    return true;
}

__declspec(naked) void HookAlpha()
{
    __asm {
        call RenderAlphaPackets
        test al, al
        jne boats
        push esi
        mov esi, dword ptr ds:[0C88140h]
        jmp dword ptr [kAlphaContinue]
    boats:
        jmp dword ptr [kAlphaBoatPass]
    }
}

__declspec(naked) void HookLods()
{
    __asm {
        call RenderLods
        test al, al
        jne done
        xor esi, esi
        mov eax, dword ptr ds:[0B76840h]
        test eax, eax
        jle done
        jmp dword ptr [kNativeLoop]
    done:
        jmp dword ptr [kAfterLoop]
    }
}
} // namespace

bool EnsureLayerObservers(IDirect3DDevice9* device) noexcept
{
    return assets::EnsureDevice(device, &ResetLayers, false);
}

void ServiceFrame() noexcept
{
#ifdef SAP_PROFILE
    if (world_packets::Bound() && (frame_tuning::PacketsIdle() || !performance::IsEnabled()))
    {
        const bool grassActive = performance::IsEnabled() && frame_tuning::Keeping(frame_tuning::Pass::Grass);
        if (world_packets::Retire(Game<IDirect3DDevice9*>(0xC97C28), grassActive))
        {
            ResetLayers(nullptr);
            if (!grassActive)
                grass::ReleaseCache();
        }
    }
#endif
    // Shared resource observers can leave once the final cache user stops.
    if (!world_packets::Bound() && assets::ObservingDevice() &&
        (!performance::IsEnabled() ||
         (!frame_tuning::Keeping(frame_tuning::Pass::Grass) &&
          !frame_tuning::Keeping(frame_tuning::Pass::World) && !frame_tuning::Keeping(frame_tuning::Pass::Lod))) &&
        assets::ReleaseDeviceHooks(Game<IDirect3DDevice9*>(0xC97C28), false))
    {
        ResetLayers(nullptr);
        grass::ReleaseCache();
    }
    static ULONGLONG inactiveSince = 0;
    static bool released = false;
    if (performance::IsEnabled() && performance::InForeground() && performance::HasCacheHeadroom())
    {
        inactiveSince = 0;
        released = false;
        return;
    }
    if (released)
        return;
    const auto now = GetTickCount64();
    if (!inactiveSince)
        inactiveSince = now;
    if (!performance::IsEnabled() || !performance::HasCacheHeadroom() || now - inactiveSince >= 2000)
    {
        world_packets::ReleaseCache();
        ResetLayers(nullptr);
        grass::ReleaseCache();
        released = true;
    }
}

bool Install(HMODULE module) noexcept
{
    Regions memory;
    for (auto id : {features::Visible, features::Lod, features::Alpha, features::Packets, features::Replay, features::Early})
        features::Set(id, features::Blocked);
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000 || !CaptureNativeContracts(memory))
        return false;
    const bool lod = Matches({kLoop, 0x23, 0x1F7055BBC13E8AFCull}, memory);
    const bool visible = Matches({kVisibleHook, 7, 0x00F5A2C408786423ull}, memory) && StockLoop(Pass::Visible, memory);
    const bool alpha = Matches({kAlphaLoop, 0x2E, 0x68F370916BB4174Eull}, memory);
    sap_menu::world = "loop_mismatch";
    if (!lod && !visible && !alpha)
        return false;

    // Normal packets compare the actual D3D stream. Only baked layers and
    // early replay may replace native callbacks, and need every RW observer.
    const bool full = assets::InstallHooks();
#ifdef SAP_BENCHMARK
    if (frame_tuning::probePackets)
    {
        char line[128];
        sprintf_s(line, "asset_observers_%s_mask_%X", world_compat::report.reason, world_compat::report.mismatches);
        sap_benchmark::BootMarker(line);
    }
#endif
    if (full)
        features::Set(features::Assets);
    features::Set(features::Packets, features::Missing);
    sap_menu::packets = world_packets::Install(module, &ResetLayers);
    if (sap_menu::packets)
        features::Set(features::Packets, features::Waiting);
    else if (!full)
    {
        sap_menu::world = "asset_hooks";
        return false;
    }

    const auto redirect = [](std::uintptr_t address, unsigned size, void (*hook)()) {
        auto* site = reinterpret_cast<unsigned char*>(address);
        DWORD old = 0;
        if (!VirtualProtect(site, size, PAGE_EXECUTE_READWRITE, &old))
            return false;
        site[0] = 0xE9;
        const auto offset = reinterpret_cast<std::uintptr_t>(hook) - (address + 5);
        std::memcpy(site + 1, &offset, sizeof(offset));
        std::memset(site + 5, 0x90, size - 5);
        DWORD unused = 0;
        VirtualProtect(site, size, old, &unused);
        FlushInstructionCache(GetCurrentProcess(), site, size);
        return true;
    };
    lodHookInstalled = lod && redirect(kLoop, 6, &HookLods);
    const bool installedVisible = visible && redirect(kVisibleHook, 7, &HookVisible);
    features::Set(features::Visible, installedVisible ? features::Installed : features::Missing);
    features::Set(features::Lod, lodHookInstalled ? features::Installed : features::Missing);
    if (sap_menu::packets)
    {
        alphaPacketsInstalled = alpha && redirect(kAlphaLoop, 7, &HookAlpha);
        features::Set(features::Alpha, alphaPacketsInstalled ? features::Installed : features::Missing);
    }
    const bool any = lodHookInstalled || installedVisible || alphaPacketsInstalled;
    sap_menu::world = !any ? "redirect_failed" : !full ? "verified_commands" :
                      lodHookInstalled ? (installedVisible ? "visible_lod" : "lod_only") :
                      installedVisible ? "visible_only" : "alpha_only";
    return any;
}
} // namespace world_layer
