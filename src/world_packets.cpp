#include "world_compat.h"
#include "features.h"
#include "menu.h"
#include "frame_tuning.h"
#ifdef SAP_BENCHMARK
#include "boot_marker.h"
#include <cstdio>
#endif
#include "profile.h"
#include "world_packets.h"
#include "presentation.h"
#include "performance_mode.h"
#include "world_packets/early_replay.h"
#include "settings.h"
#include "world_packets/buffer_capture.h"
#include "world_packets/device_route.h"
#include "world_packets/geometry_decode.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <tuple>
#include <vector>

namespace world_packets
{
namespace
{
#ifdef SAP_BENCHMARK
#define SAP_PACKET_STAGE(stage) do { static const bool noted = [] { sap_benchmark::BootMarker(stage); return true; }(); (void)noted; } while (0)
#else
#define SAP_PACKET_STAGE(stage) ((void)0)
#endif
namespace assets = world_layer::assets;
using assets::Pass;

enum Slot : unsigned
{
    Transform = 44,
    ReadTransform = 45,
    Viewport = 47,
    ReadViewport = 48,
    Material = 49,
    ReadMaterial = 50,
    Light = 51,
    ReadLight = 52,
    EnableLight = 53,
    ReadLightEnable = 54,
    SetPlane = 55,
    ReadPlane = 56,
    State = 57,
    ReadState = 58,
    ReadTexture = 64,
    Texture = 65,
    ReadTextureStage = 66,
    TextureStage = 67,
    ReadSampler = 68,
    Sampler = 69,
    Palette = 72,
    Scissor = 74,
    ReadScissor = 75,
    Draw = 81,
    Indexed = 82,
    DrawUp = 83,
    IndexedUp = 84,
    Declaration = 87,
    ReadDeclaration = 88,
    Fvf = 89,
    ReadFvf = 90,
    VertexShader = 92,
    ReadVertexShader = 93,
    Stream = 100,
    ReadStream = 101,
    Frequency = 102,
    ReadFrequency = 103,
    IndexBuffer = 104,
    ReadIndices = 105,
    PixelShader = 107,
    ReadPixelShader = 108
};

std::array<void*, device_route::kDeviceMethods> original{};

template <unsigned Index, class... Args>
HRESULT Invoke(IDirect3DDevice9* device, Args... args) noexcept
{
    using Call = HRESULT(WINAPI*)(IDirect3DDevice9*, Args...);
    return reinterpret_cast<Call>(original[Index])(device, args...);
}

#include "world_packets/command_types.inl"

struct alignas(16) Command
{
    using Execute = HRESULT (*)(IDirect3DDevice9*, const void*) noexcept;
    Execute run = nullptr;
    unsigned slot = 0, bytes = 0, source = invalidIndex;
    alignas(16) std::byte data[112];
};

constexpr unsigned kMaxPacketBytes = 8u * 1024 * 1024;
constexpr unsigned kPacketCacheBytes = 32u * 1024 * 1024;
constexpr unsigned kMaxSourceVertices = 100000;
constexpr unsigned kMaxSourceIndices = 300000;

#include "world_packets/draw_sources.inl"
#include "world_packets/matrix_palette.inl"

constexpr std::array observedRender{D3DRS_ALPHABLENDENABLE, D3DRS_ZENABLE,
                                    D3DRS_ZWRITEENABLE,     D3DRS_ZFUNC,
                                    D3DRS_STENCILENABLE,    D3DRS_LIGHTING,
                                    D3DRS_SHADEMODE,        D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE,
                                    D3DRS_VERTEXBLEND,      D3DRS_INDEXEDVERTEXBLENDENABLE, D3DRS_FILLMODE};
constexpr std::array liveFog{D3DRS_FOGENABLE, D3DRS_FOGTABLEMODE, D3DRS_FOGVERTEXMODE, D3DRS_FOGSTART,
                             D3DRS_FOGEND, D3DRS_FOGDENSITY, D3DRS_FOGCOLOR, D3DRS_RANGEFOGENABLE};
constexpr std::array alphaRender{D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_SEPARATEALPHABLENDENABLE};
constexpr std::array observedStage{
    D3DTSS_COLOROP,   D3DTSS_COLORARG1, D3DTSS_COLORARG2,     D3DTSS_ALPHAOP,
    D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};

struct StateKey
{
    DrawState material{};
    D3DMATRIX world{}, projection{};
    bool early = false;
    std::array<DWORD, 256> render{};
    std::array<DWORD, observedStage.size()> textureStage{};
    GeometryBindings bindings;

    bool operator==(const StateKey& rhs) const noexcept
    {
        return early == rhs.early && material.texture == rhs.material.texture && material.sampler == rhs.material.sampler &&
               material.render == rhs.material.render && render == rhs.render && textureStage == rhs.textureStage &&
               bindings == rhs.bindings && !std::memcmp(&world, &rhs.world, sizeof(world)) &&
               !std::memcmp(&projection, &rhs.projection, sizeof(projection));
    }

    bool Read(IDirect3DDevice9* device, Pass pass, bool strict) noexcept
    {
        early = strict;
        IDirect3DVertexShader9* vertex = nullptr;
        IDirect3DPixelShader9* pixel = nullptr;
        DWORD nextStage = 0;
        bool valid = SUCCEEDED(device->GetVertexShader(&vertex)) && SUCCEEDED(device->GetPixelShader(&pixel)) &&
                     SUCCEEDED(device->GetTextureStageState(1, D3DTSS_COLOROP, &nextStage)) && !vertex && !pixel &&
                     nextStage == D3DTOP_DISABLE;
        if (vertex)
            vertex->Release();
        if (pixel)
            pixel->Release();
        if (!valid)
            return false;
        IDirect3DBaseTexture9* texture = nullptr;
        valid = SUCCEEDED(device->GetTransform(D3DTS_WORLD, &world)) &&
                (!strict || SUCCEEDED(device->GetTransform(D3DTS_PROJECTION, &projection))) &&
                SUCCEEDED(device->GetTexture(0, &texture)) && bindings.Read(device);
        material.texture = texture;
        if (texture)
            texture->Release();
        if (!valid)
            return false;
        for (unsigned i = 1; i < samplerCount; ++i)
            valid &= SUCCEEDED(device->GetSamplerState(0, static_cast<D3DSAMPLERSTATETYPE>(i), &material.sampler[i]));
        for (unsigned i = 0; i < softRenderCount; ++i)
            valid &= SUCCEEDED(device->GetRenderState(softRender[i], &material.render[i]));
        static_assert(softRender[1] == D3DRS_LIGHTING);
        for (auto state : observedRender)
        {
            if (state == D3DRS_LIGHTING)
                render[state] = material.render[1];
            else if (FAILED(device->GetRenderState(state, &render[state])))
                return false;
        }
        // Normal replay compares the live command stream in original order.
        // Neither projection nor fog is baked into the vertex buffer.
        if (strict)
            for (auto state : liveFog)
                valid &= SUCCEEDED(device->GetRenderState(state, &render[state]));
        if (pass == Pass::Alpha)
            for (auto state : alphaRender)
                valid &= SUCCEEDED(device->GetRenderState(state, &render[state]));
        for (unsigned i = 0; i < observedStage.size(); ++i)
            valid &= SUCCEEDED(device->GetTextureStageState(0, observedStage[i], &textureStage[i]));
        return valid && render[D3DRS_FILLMODE] == D3DFILL_SOLID;
    }
};

bool SameEntities(const std::vector<const void*>& saved, const void* const* entities, unsigned count) noexcept
{
    return saved.size() == count && !std::memcmp(saved.data(), entities, count * sizeof(*entities));
}

struct EarlyReplay
{
    ReplayInputs inputs;
    RenderWareState before, after;
    std::vector<IDirect3DBaseTexture9*> textures;

    ~EarlyReplay()
    {
        for (auto* texture : textures)
            texture->Release();
    }
    void KeepTexture(IDirect3DBaseTexture9* texture)
    {
        if (texture && std::find(textures.begin(), textures.end(), texture) == textures.end())
        {
            textures.push_back(texture);
            texture->AddRef();
        }
    }
};

auto* NativeStateAt(std::uintptr_t address) noexcept
{
    return reinterpret_cast<std::byte*>(address);
}

struct Job
{
    enum class Status
    {
        Preparing,
        Obsolete,
        Prepared,
        Unsupported
    };
    std::atomic<Status> status{Status::Preparing};
    StateKey initial;
    Pass pass = Pass::Visible;
    std::vector<Command> commands;
    MirroredSources geometry;
    MatrixPalette palette;
    std::array<std::unique_ptr<EarlyReplay>, 2> early;
    unsigned nextReplay = 0;
};

bool KnownDrawState(const Job& job) noexcept
{
    auto render = job.initial.render;
    auto stages = job.initial.textureStage;
    auto* image = job.initial.material.texture;
    static_assert(D3DSAMP_SRGBTEXTURE < samplerCount);
    DWORD srgbRead = job.initial.material.sampler[D3DSAMP_SRGBTEXTURE];
    for (const auto& command : job.commands)
    {
        if (command.slot == State)
        {
            const auto& state = *reinterpret_cast<const SetRender*>(command.data);
            const auto index = static_cast<unsigned>(std::get<0>(state));
            if (index < render.size())
                render[index] = std::get<1>(state);
        }
        else if (command.slot == Sampler)
        {
            const auto& [slot, kind, value] = *reinterpret_cast<const SetSampler*>(command.data);
            if (!slot && kind == D3DSAMP_SRGBTEXTURE)
                srgbRead = value;
        }
        else if (command.slot == Texture)
        {
            const auto& binding = *reinterpret_cast<const TextureCommand*>(command.data);
            if (std::get<0>(binding.input))
                return false;
            image = std::get<1>(binding.input);
        }
        else if (command.slot == TextureStage)
        {
            using Change = std::tuple<DWORD, D3DTEXTURESTAGESTATETYPE, DWORD>;
            const auto& [stage, kind, value] = *reinterpret_cast<const Change*>(command.data);
            if (stage)
            {
                if (stage == 1 && kind == D3DTSS_COLOROP && value != D3DTOP_DISABLE)
                    return false;
                continue;
            }
            const auto found = std::find(observedStage.begin(), observedStage.end(), kind);
            if (found != observedStage.end())
                stages[found - observedStage.begin()] = value;
            else
                return false;
        }
        else if (command.slot == Indexed)
        {
            const bool transparency = job.pass == Pass::Alpha;
            // Packet submission is only validated for the stock colour path.
            if (srgbRead || render[D3DRS_SRGBWRITEENABLE])
                return false;
            if ((!transparency && (render[D3DRS_ALPHABLENDENABLE] || !render[D3DRS_ZWRITEENABLE])) ||
                render[D3DRS_STENCILENABLE] || render[D3DRS_ZENABLE] != D3DZB_TRUE ||
                render[D3DRS_ZFUNC] != D3DCMP_LESSEQUAL || render[D3DRS_COLORWRITEENABLE] != 15 ||
                render[D3DRS_VERTEXBLEND] || render[D3DRS_INDEXEDVERTEXBLENDENABLE] || stages[6] || stages[7])
                return false;
            const auto diffuse = [](DWORD argument) { return argument == D3DTA_CURRENT || argument == D3DTA_DIFFUSE; };
            const auto sourceBlend = render[D3DRS_SRCBLEND];
            const auto destBlend = render[D3DRS_DESTBLEND];
            const bool sourceAlpha =
                sourceBlend == D3DBLEND_SRCALPHA && (destBlend == D3DBLEND_INVSRCALPHA || destBlend == D3DBLEND_ONE);
            const bool additive = sourceBlend == D3DBLEND_ONE && destBlend == D3DBLEND_ONE;
            if (transparency && render[D3DRS_ALPHABLENDENABLE] &&
                ((!sourceAlpha && !additive) || render[D3DRS_BLENDOP] != D3DBLENDOP_ADD ||
                 render[D3DRS_SEPARATEALPHABLENDENABLE]))
                return false;
            if (transparency && image &&
                (stages[3] != D3DTOP_MODULATE || !((stages[4] == D3DTA_TEXTURE && diffuse(stages[5])) ||
                                                   (stages[5] == D3DTA_TEXTURE && diffuse(stages[4])))))
                return false;
            if (image && (stages[0] != D3DTOP_MODULATE || !((stages[1] == D3DTA_TEXTURE && diffuse(stages[2])) ||
                                                            (stages[2] == D3DTA_TEXTURE && diffuse(stages[1])))))
                return false;
        }
    }
    return true;
}

bool BuildPacket(Job& job, world_buffer::StaticMeshes& geometry)
{
    if (!KnownDrawState(job))
    {
        SAP_PACKET_STAGE("packet_draw_state_rejected");
        return false;
    }
    SAP_PACKET_STAGE("packet_draw_state_accepted");
    std::vector<MeshSource> meshes;
    meshes.reserve(job.geometry.meshes.size());
    unsigned vertices = 0, indices = 0;
    for (auto& source : job.geometry.meshes)
    {
        if (!performance::InForeground())
            return false;
        std::vector<world_buffer::Vertex> decoded;
        auto& mesh = meshes.emplace_back();
        bool reused = false;
        if (!geometry.Decode(source, decoded, mesh.indices, reused))
            return false;
        if (reused && !sap_menu::meshReuse.load(std::memory_order_relaxed))
        {
            sap_menu::meshReuse.store(true, std::memory_order_relaxed);
            SAP_PACKET_STAGE("static_mesh_reused");
        }
        vertices += static_cast<unsigned>(decoded.size());
        indices += static_cast<unsigned>(mesh.indices.size());
        if (vertices > kMaxSourceVertices || indices > kMaxSourceIndices)
            return false;
        mesh.vertices.reserve(decoded.size());
        for (const auto& v : decoded)
        {
            if ((job.pass != Pass::Alpha && (v.color >> 24) != 255) ||
                !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                return false;
            mesh.vertices.push_back({v.x, v.y, v.z, v.color, v.u, v.v});
        }
    }
    job.geometry.meshes.clear();
    return job.palette.Prepare(job.commands, job.initial.world, job.initial.material, meshes);
}

class Cache
{
    static constexpr unsigned kEntriesPerGroup = 24;
    struct Entry
    {
        std::shared_ptr<Job> job;
        std::vector<const void*> entities;
        StateKey state;
        unsigned frame = 0;
        unsigned failedAt = 0;
        std::uint64_t used = 0;
        Pass pass = Pass::Visible;
        bool failed = false;
    };

  public:
    void BeginFrame(unsigned frame) noexcept
    {
        if (frame_ != frame)
        {
            frame_ = frame;
            canUpload_ = true;
        }
    }

    // The first appearance of a range cannot hit. Record a cheap hint
    // without querying the device. Never authorize replay from a hint.
    bool WorthReading(const void* const* list, unsigned size, Pass pass) noexcept
    {
        if (!size) return false;
        unsigned hash = static_cast<unsigned>(pass);
        for (unsigned i = 0; i < size; ++i)
            hash = (hash ^ (reinterpret_cast<std::uintptr_t>(list[i]) >> 2)) * 16777619u;
        auto& hint = hints_[hash >> 23];
        const bool recent = hint.hash == hash && frame_ - hint.frame <= 32;
        hint = {hash, frame_};
        if (recent) return true;
        const auto& group = pass == Pass::Alpha ? alphaEntries_ : opaqueEntries_;
        return std::any_of(group.begin(), group.end(), [&](const Entry& entry) {
            return entry.job && entry.pass == pass && SameEntities(entry.entities, list, size);
        });
    }

    enum class Result
    {
        Stock,
        Capture,
        Replay
    };
    Result Select(IDirect3DDevice9* device, const void* const* entities, unsigned count, Pass pass,
                  const StateKey& state)
    {
        SAP_TIME(Select);
        active_ = nullptr;
        auto& entries = pass == Pass::Alpha ? alphaEntries_ : opaqueEntries_;
        Entry* oldest = &entries.front();
        Entry* match = nullptr;
        Entry* upload = nullptr;
        for (auto& entry : entries)
        {
            if (entry.job && entry.job->status.load(std::memory_order_acquire) == Job::Status::Unsupported)
                MarkFailed(entry);
            if (entry.used < oldest->used)
                oldest = &entry;
            const bool sameRange = entry.pass == pass && SameEntities(entry.entities, entities, count);
            const bool hit = sameRange && entry.state == state;
#ifdef SAP_BENCHMARK
            if (sameRange && !hit)
            {
                if (std::memcmp(&entry.state.projection, &state.projection, sizeof(state.projection)))
                    SAP_PACKET_STAGE("miss_projection");
                if (!(entry.state.bindings == state.bindings))
                    SAP_PACKET_STAGE("miss_bindings");
                if (std::memcmp(&entry.state.world, &state.world, sizeof(state.world)))
                    SAP_PACKET_STAGE("miss_world");
                if (entry.state.render != state.render)
                    SAP_PACKET_STAGE("miss_render");
                if (entry.state.material.texture != state.material.texture)
                    SAP_PACKET_STAGE("miss_texture");
            }
#endif
            if (hit)
            {
                if (entry.job && (entry.job->status.load(std::memory_order_acquire) == Job::Status::Obsolete ||
                                  !assets::SourceBuffers().Current(entry.job->geometry.dependencies)))
                {
                    SAP_PACKET_STAGE("miss_revision");
                    entry.job.reset();
                    entry.failed = false;
                }
                match = &entry;
            }
            if (entry.job && !entry.failed &&
                entry.job->status.load(std::memory_order_acquire) == Job::Status::Prepared &&
                !entry.job->palette.Ready() && (!upload || entry.used > upload->used))
                upload = &entry;
        }
        if (upload && canUpload_)
        {
            canUpload_ = false;
            // The worker publishes completion and drops ownership under this lock.
            // Only the render thread may own a palette once it contains COM objects.
            {
                std::lock_guard held(lock_);
            }
            if (!assets::SourceBuffers().Current(upload->job->geometry.dependencies))
                upload->job.reset();
            else
            {
                assets::excludePacketOutput = true;
                upload->failed = upload->job->palette.Upload(device, 512 * 1024) == MatrixPalette::UploadStatus::Failed;
                assets::excludePacketOutput = false;
                if (upload->failed)
                    MarkFailed(*upload);
            }
        }
        if (match)
        {
            if (match->failed && frame_ - match->failedAt >= 120)
            {
                match->failed = false;
                match->job.reset();
            }
            const auto repeated = match->frame != frame_;
            match->frame = frame_;
            match->used = ++clock_;
            if (match->job && !match->failed &&
                match->job->status.load(std::memory_order_acquire) == Job::Status::Prepared &&
                match->job->palette.Ready())
            {
                active_ = match;
                return Result::Replay;
            }
            if (!match->job && !match->failed && repeated && WorkerAvailable())
            {
                active_ = match;
                return Result::Capture;
            }
            return Result::Stock;
        }
        oldest->job.reset();
        oldest->entities.assign(entities, entities + count);
        oldest->state = state;
        oldest->frame = frame_;
        oldest->used = ++clock_;
        oldest->pass = pass;
        oldest->failed = false;
        // A repeated entity list can start a fresh capture even if the
        // preceding draw left a different initial state. Replay still checks it.
        if (WorkerAvailable())
        {
            active_ = oldest;
            return Result::Capture;
        }
        return Result::Stock;
    }

    Job& Selected() noexcept
    {
        return *active_->job;
    }
    void RejectReplay() noexcept
    {
        if (active_)
        {
            active_->job.reset();
            active_->frame = frame_ - 1;
        }
        active_ = nullptr;
    }

    void Submit(const Command* commands, unsigned count, std::uint64_t sourceEpoch) noexcept
    {
        try
        {
            auto job = std::make_shared<Job>();
            job->initial = active_->state;
            job->pass = active_->pass;
            job->commands.assign(commands, commands + count);
            if (!job->geometry.Freeze(job->initial.bindings, job->commands))
            {
                frame_tuning::AwaitPacketData();
                SAP_PACKET_STAGE("packet_freeze_rejected");
                MarkFailed(*active_);
                return;
            }
            if (assets::SourceBuffers().Epoch() != sourceEpoch)
                return;
            TrimForCapture();
            if (!worker_.joinable())
                worker_ = std::thread([this] { Work(); });
            {
                std::lock_guard held(lock_);
                active_->job = job;
                pending_ = std::move(job);
            }
            ready_.notify_one();
        }
        catch (const std::exception&)
        {
            MarkFailed(*active_);
        }
    }

    void Retire() noexcept
    {
        Clear();
        {
            std::lock_guard held(lock_);
            pending_.reset();
            discardGeometry_ = true;
        }
        ready_.notify_one();
    }

    void Clear() noexcept
    {
        active_ = nullptr;
        hints_ = {};
        opaqueEntries_ = {};
        alphaEntries_ = {};
    }

  private:
    void MarkFailed(Entry& entry) noexcept
    {
        entry.job.reset();
        entry.failed = true;
        entry.failedAt = frame_;
    }

    void TrimForCapture() noexcept
    {
        // Only one capture can be in flight. Reserve room for its largest
        // possible payload before submitting it to the worker.
        std::array<Entry*, 2 * kEntriesPerGroup> retained{};
        unsigned count = 0, bytes = 0;
        for (auto* entries : {&opaqueEntries_, &alphaEntries_})
        {
            for (auto& entry : *entries)
            {
                if (!entry.job || entry.job->status.load(std::memory_order_acquire) != Job::Status::Prepared)
                    continue;
                retained[count++] = &entry;
                bytes += entry.job->palette.PayloadBytes();
            }
        }
        if (bytes <= kPacketCacheBytes - kMaxPacketBytes)
            return;
        std::sort(retained.begin(), retained.begin() + count,
                  [](const Entry* a, const Entry* b) { return a->used < b->used; });
        for (unsigned i = 0; bytes > kPacketCacheBytes - kMaxPacketBytes; ++i)
        {
            bytes -= retained[i]->job->palette.PayloadBytes();
            retained[i]->job.reset();
        }
    }

    bool WorkerAvailable()
    {
        std::lock_guard held(lock_);
        return !busy_ && !pending_;
    }

    void Work()
    {
        for (;;)
        {
            std::shared_ptr<Job> job;
            {
                std::unique_lock held(lock_);
                ready_.wait(held, [this] { return discardGeometry_ || pending_; });
                if (discardGeometry_)
                {
                    geometry_ = {};
                    discardGeometry_ = false;
                    if (!pending_)
                        continue;
                }
                job = std::move(pending_);
                busy_ = true;
            }
            Job::Status result = Job::Status::Unsupported;
            try
            {
                auto& mirror = assets::SourceBuffers();
                const auto& dependencies = job->geometry.dependencies;
                if (!performance::InForeground() || !mirror.Current(dependencies))
                    result = Job::Status::Obsolete;
                else if (job->geometry.Capture(job->initial.bindings, job->commands))
                {
                    if (BuildPacket(*job, geometry_))
                    {
                        SAP_PACKET_STAGE("packet_prepared");
                        result = Job::Status::Prepared;
                    }
                }
                else if (!mirror.Current(dependencies))
                    result = Job::Status::Obsolete;
                else
                    SAP_PACKET_STAGE("packet_buffer_capture_failed");
            }
            catch (const std::bad_alloc&)
            {
            }
            job->geometry.meshes.clear();
            {
                std::lock_guard held(lock_);
                job->status.store(result, std::memory_order_release);
                job.reset();
                busy_ = false;
            }
        }
    }

    struct Hint { unsigned hash, frame; };
    std::array<Hint, 512> hints_{};
    world_buffer::StaticMeshes geometry_;
    std::array<Entry, kEntriesPerGroup> opaqueEntries_;
    std::array<Entry, kEntriesPerGroup> alphaEntries_;
    Entry* active_ = nullptr;
    unsigned frame_ = ~0u;
    std::uint64_t clock_ = 0;
    bool canUpload_ = false, busy_ = false, discardGeometry_ = false;
    std::mutex lock_;
    std::condition_variable ready_;
    std::shared_ptr<Job> pending_;
    std::thread worker_;
};

class Recorder;
thread_local Recorder* recorder = nullptr;
void ResourceWrite() noexcept;

void RecordPlayback(Pass pass, bool early) noexcept
{
    using Trial = frame_tuning::Pass;
    const auto trial = pass == Pass::Lod ? (early ? Trial::LodEarly : Trial::Lod)
                     : pass == Pass::Alpha ? (early ? Trial::AlphaEarly : Trial::Alpha)
                                           : (early ? Trial::WorldEarly : Trial::World);
    frame_tuning::Reused(trial, frame_tuning::Source::Packet);
    features::UsedOnce(features::Packets);
    if (assets::FullObservation()) features::UsedOnce(features::Assets);
    features::UsedOnce(pass == Pass::Lod ? features::Lod : pass == Pass::Alpha ? features::Alpha : features::Visible);
}

class Recorder
{
    enum class Mode
    {
        Stock,
        Capture,
        Replay
    };
    static constexpr unsigned kCommandCapacity = 8192;

  public:
    explicit Recorder(IDirect3DDevice9* device) noexcept : device_(device) {}
    IDirect3DDevice9* Device() const noexcept
    {
        return device_;
    }
    void BeginFrame(unsigned frame) noexcept
    {
        cache_.BeginFrame(frame);
    }
    void Reset() noexcept
    {
        ReleaseCache();
        usable_ = false;
    }
    void Retire() noexcept
    {
        Interrupt();
        cache_.Retire();
    }
    void ReleaseCache() noexcept
    {
        Interrupt();
        cache_.Clear();
    }
    bool Usable() const noexcept
    {
        return usable_;
    }

    bool Begin(const void* const* entities, unsigned count, Pass pass, ReadReplayInputs readInputs) noexcept
    {
        StateKey state;
        SAP_PACKET_STAGE("packet_begin");
#ifdef SAP_BENCHMARK
        if (frame_tuning::probePackets == 3 && frame_tuning::probePhase == 1) return false;
#endif
        SAP_EVENT(BeginJob);
        SAP_COUNT(Ranges);
        if (!cache_.WorthReading(entities, count, pass))
        {
            SAP_EVENT(Stock);
            return false;
        }
        {
            SAP_TIME(State);
            if (recorder || !usable_ || !state.Read(device_, pass, readInputs != nullptr))
            {
                SAP_PACKET_STAGE("packet_state_skip");
                SAP_EVENT(StateSkip);
                return false;
            }
        }
        cursor_ = 0;
        armEarly_ = false;
        try
        {
            const auto selected = cache_.Select(device_, entities, count, pass, state);
            if (selected == Cache::Result::Stock)
            {
                SAP_EVENT(Stock);
                return false;
            }
            if (selected == Cache::Result::Replay)
            {
                SAP_EVENT(Matched);
                SAP_PACKET_STAGE("packet_matched");
                SAP_COUNT(Replay);
                const auto version = assets::Current(pass);
                replayVersion_ = version.content;
                if (version.pending || !assets::SourceBuffers().Current(cache_.Selected().geometry.dependencies))
                {
                    return false;
                }
                if (readInputs && readInputs(entities, count, pass, earlyInputs_) && earlyBefore_.Read(NativeStateAt))
                {
                    SAP_PACKET_STAGE("early_inputs_valid");
                    auto& job = cache_.Selected();
                    const auto known = std::find_if(job.early.begin(), job.early.end(), [&](const auto& entry) {
                        return entry && entry->inputs == earlyInputs_ && entry->before == earlyBefore_;
                    });
                    if (known != job.early.end())
                    {
                        assets::CacheLease lease(pass, replayVersion_);
                        if (!lease || !assets::SourceBuffers().Current(job.geometry.dependencies))
                            return false;
                        const bool consumed = SubmitEarlyReplay(
                            [&](bool& started) { usable_ = SUCCEEDED(job.palette.Play(device_, started)); },
                            [&] { (*known)->after.Restore(NativeStateAt); });
                        if (consumed)
                        {
                            SAP_COUNT(Early);
                            if (usable_)
                            {
                                SAP_EVENT(Fast);
                                SAP_PACKET_STAGE("packet_early_played");
                                features::UsedOnce(features::Early);
                                RecordPlayback(pass, true);
                            }
                        }
                        return consumed;
                    }
                    armEarly_ = true;
                }
                mode_ = Mode::Replay;
            }
            else
            {
                SAP_EVENT(CaptureJob);
                SAP_COUNT(Capture);
                mode_ = Mode::Capture;
                epoch_ = assets::SourceBuffers().Epoch();
                Retain(state.material.texture);
                Retain(state.bindings.indices);
                Retain(state.bindings.declaration);
                for (const auto& stream : state.bindings.streams)
                    Retain(
                        const_cast<IDirect3DVertexBuffer9*>(static_cast<const IDirect3DVertexBuffer9*>(stream.buffer)));
            }
            recorder = this;
            assets::beforeResourceWrite = &ResourceWrite;
        }
        catch (const std::bad_alloc&)
        {
            Interrupt();
        }
        return false;
    }

    void Finish() noexcept
    {
        const auto mode = mode_;
        Disarm();
        if (mode == Mode::Capture)
        {
            Flush(commands_.data(), cursor_);
            SAP_PACKET_STAGE("packet_capture_finished");
            if (cursor_ && epoch_ == assets::SourceBuffers().Epoch())
            {
                cache_.Submit(commands_.data(), cursor_, epoch_);
            }
        }
        else if (mode == Mode::Replay)
        {
            auto& job = cache_.Selected();
            bool started = false;
            // Do not hold a shared SRW lock across native callbacks. Revalidate
            // immediately before submission and unlock before fallback draws.
            std::optional<assets::CacheLease> lease;
            if (cursor_ == job.commands.size())
                lease.emplace(job.pass, replayVersion_);
            if (lease && *lease && assets::SourceBuffers().Current(job.geometry.dependencies))
            {
                SAP_PACKET_STAGE("packet_play_begin");
                const auto result = job.palette.Play(device_, started);
                lease.reset();
                if (started)
                {
                    SAP_COUNT(Played);
                    if (SUCCEEDED(result))
                    {
                        SAP_EVENT(Normal);
                        SAP_PACKET_STAGE("packet_normal_played");
                        features::UsedOnce(features::Replay);
                        RecordPlayback(job.pass, false);
                    }
                }
                if (FAILED(result))
                    usable_ = false;
                else if (started && armEarly_)
                {
                    LearnEarlyReplay(job);
                }
            }
            lease.reset();
            if (!started)
            {
                Flush(job.commands.data(), cursor_);
                cache_.RejectReplay();
            }
        }
        Release();
    }

    void Interrupt() noexcept
    {
        const auto mode = mode_;
        Disarm();
        if (mode == Mode::Capture)
        {
            SAP_PACKET_STAGE("packet_capture_interrupted");
            Flush(commands_.data(), cursor_);
        }
        else if (mode == Mode::Replay)
        {
            Flush(cache_.Selected().commands.data(), cursor_);
            cache_.RejectReplay();
        }
        Release();
    }

    void Hold(IUnknown* resource) noexcept
    {
        if (!Retain(resource))
            Interrupt();
    }

    template <class Payload>
    HRESULT CommandFor(unsigned slot, const Payload& payload, Command::Execute execute) noexcept
    {
        static_assert(sizeof(Payload) <= sizeof(Command::data) && alignof(Payload) <= 16);
        if (mode_ == Mode::Replay)
        {
            const auto& stream = cache_.Selected().commands;
            if (cursor_ < stream.size())
            {
                const auto& expected = stream[cursor_];
                if (expected.slot == slot && expected.run == execute && expected.bytes == sizeof(payload) &&
                    !std::memcmp(expected.data, &payload, sizeof(payload)))
                {
                    ++cursor_;
                    return D3D_OK;
                }
            }
            Interrupt();
        }
        else if (mode_ == Mode::Capture && cursor_ < commands_.size())
        {
            auto& command = commands_[cursor_++];
            command = {};
            command.run = execute;
            command.slot = slot;
            command.bytes = sizeof(payload);
            new (command.data) Payload(payload);
            return D3D_OK;
        }
        else
            Interrupt();
        return execute(device_, &payload);
    }

  private:
    void LearnEarlyReplay(Job& job) noexcept
    {
        for (const auto& command : job.commands)
            if (command.slot == Transform &&
                reinterpret_cast<const MatrixCommand*>(command.data)->key != D3DTS_WORLD)
                return;
        const auto draws = std::count_if(job.commands.begin(), job.commands.end(),
                                         [](const auto& cmd) { return cmd.slot == Indexed; });
        if (draws != static_cast<decltype(draws)>(earlyInputs_.draws))
            return;
        try
        {
            auto early = std::make_unique<EarlyReplay>();
            if (!early->after.Read(NativeStateAt))
                return;
            early->before = earlyBefore_;
            early->inputs = earlyInputs_;
            early->KeepTexture(job.initial.material.texture);
            for (const auto& command : job.commands)
                if (command.slot == Texture)
                    early->KeepTexture(std::get<1>(reinterpret_cast<const TextureCommand*>(command.data)->input));
            SAP_PACKET_STAGE("early_state_saved");
            job.early[job.nextReplay] = std::move(early);
            job.nextReplay = (job.nextReplay + 1) % job.early.size();
        }
        catch (const std::bad_alloc&)
        {
        }
    }

    void Disarm() noexcept
    {
        if (recorder == this)
        {
            assets::beforeResourceWrite = nullptr;
            recorder = nullptr;
        }
        mode_ = Mode::Stock;
    }

    void Flush(const Command* commands, unsigned count) noexcept
    {
        for (unsigned i = 0; i < count; ++i)
            if (FAILED(commands[i].run(device_, commands[i].data)))
                usable_ = false;
    }

    bool Retain(IUnknown* resource) noexcept
    {
        if (!resource)
            return true;
        // A hint is valid only inside the live prefix. The pointer check
        // rejects stale indices after Release, even on address reuse.
        auto& hint = refHints_[(reinterpret_cast<std::uintptr_t>(resource) >> 4) % refHints_.size()];
        if (hint < referenceCount_ && references_[hint] == resource) return true;
        const auto end = references_.begin() + referenceCount_;
        const auto found = std::find(references_.begin(), end, resource);
        if (found != end)
        {
            hint = static_cast<unsigned>(found - references_.begin());
            return true;
        }
        if (referenceCount_ == references_.size())
            return false;
        resource->AddRef();
        hint = referenceCount_;
        references_[referenceCount_++] = resource;
        return true;
    }

    void Release() noexcept
    {
        while (referenceCount_)
            references_[--referenceCount_]->Release();
    }

    IDirect3DDevice9* const device_;
    Cache cache_;
    std::array<Command, kCommandCapacity> commands_;
    std::array<IUnknown*, 256> references_{};
    std::array<unsigned,256> refHints_{};
    std::uint64_t replayVersion_ = 0;
    std::uint64_t epoch_ = 0;
    unsigned cursor_ = 0, referenceCount_ = 0;
    Mode mode_ = Mode::Stock;
    ReplayInputs earlyInputs_;
    RenderWareState earlyBefore_;
    bool usable_ = true, armEarly_ = false;
};

void ResourceWrite() noexcept
{
    if (recorder)
        recorder->Interrupt();
}

template <unsigned Index, class... Args>
HRESULT WINAPI Scalar(IDirect3DDevice9* device, Args... args) noexcept
{
    if (!recorder || recorder->Device() != device)
        return Invoke<Index>(device, args...);
    using Payload = std::tuple<Args...>;
    return recorder->CommandFor(Index, Payload(args...), [](IDirect3DDevice9* target, const void* raw) noexcept {
        return std::apply([&](Args... values) { return Invoke<Index>(target, values...); },
                          *static_cast<const Payload*>(raw));
    });
}

template <unsigned Index, class... Args>
HRESULT WINAPI Fence(IDirect3DDevice9* device, Args... args) noexcept
{
    if (recorder && recorder->Device() == device)
        recorder->Interrupt();
    return Invoke<Index>(device, args...);
}

template <unsigned Index, class T>
HRESULT WINAPI Copy(IDirect3DDevice9* device, const T* input) noexcept
{
    if (!recorder || recorder->Device() != device || !input)
        return Fence<Index>(device, input);
    return recorder->CommandFor(Index, *input, [](IDirect3DDevice9* target, const void* raw) noexcept {
        return Invoke<Index>(target, static_cast<const T*>(raw));
    });
}

template <unsigned Index, class K, class T>
HRESULT WINAPI CopyIndexed(IDirect3DDevice9* device, K key, const T* input) noexcept
{
    if (!recorder || recorder->Device() != device || !input)
        return Fence<Index>(device, key, input);
    using Payload = IndexedCopy<K, T>;
    return recorder->CommandFor(Index, Payload{key, *input}, [](IDirect3DDevice9* target, const void* raw) noexcept {
        const auto& value = *static_cast<const Payload*>(raw);
        return Invoke<Index>(target, value.key, &value.payload);
    });
}

template <unsigned Index, unsigned Resource, class... Args>
HRESULT WINAPI Bind(IDirect3DDevice9* device, Args... args) noexcept
{
    if (!recorder || recorder->Device() != device)
        return Invoke<Index>(device, args...);
    using Payload = Binding<Args...>;
    auto values = std::tuple<Args...>(args...);
    recorder->Hold(static_cast<IUnknown*>(std::get<Resource>(values)));
    if (!recorder)
        return Invoke<Index>(device, args...);
    return recorder->CommandFor(
        Index, Payload{values, nullptr}, [](IDirect3DDevice9* target, const void* raw) noexcept {
            const auto& payload = *static_cast<const Payload*>(raw);
            return std::apply([&](Args... values) { return Invoke<Index>(target, values...); }, payload.input);
        });
}

struct Hook
{
    unsigned index;
    void* replacement;
    DWORD protection = 0;
};

#define PACKET_HOOK(index, ...)                                                                                        \
    Hook                                                                                                               \
    {                                                                                                                  \
        index, reinterpret_cast<void*>(&__VA_ARGS__)                                                                   \
    }
std::array hooks{
    PACKET_HOOK(17, Fence<17, const RECT*, const RECT*, HWND, const RGNDATA*>),
    PACKET_HOOK(37, Fence<37, DWORD, IDirect3DSurface9*>),
    PACKET_HOOK(38, Fence<38, DWORD, IDirect3DSurface9**>),
    PACKET_HOOK(39, Fence<39, IDirect3DSurface9*>),
    PACKET_HOOK(40, Fence<40, IDirect3DSurface9**>),
    PACKET_HOOK(41, Fence<41>),
    PACKET_HOOK(42, Fence<42>),
    PACKET_HOOK(43, Fence<43, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD>),
    PACKET_HOOK(Transform, CopyIndexed<Transform, D3DTRANSFORMSTATETYPE, D3DMATRIX>),
    PACKET_HOOK(ReadTransform, Fence<ReadTransform, D3DTRANSFORMSTATETYPE, D3DMATRIX*>),
    PACKET_HOOK(46, Fence<46, D3DTRANSFORMSTATETYPE, const D3DMATRIX*>),
    PACKET_HOOK(Viewport, Fence<Viewport, const D3DVIEWPORT9*>),
    PACKET_HOOK(ReadViewport, Fence<ReadViewport, D3DVIEWPORT9*>),
    PACKET_HOOK(Material, Copy<Material, D3DMATERIAL9>),
    PACKET_HOOK(ReadMaterial, Fence<ReadMaterial, D3DMATERIAL9*>),
    PACKET_HOOK(Light, Fence<Light, DWORD, const D3DLIGHT9*>),
    PACKET_HOOK(ReadLight, Fence<ReadLight, DWORD, D3DLIGHT9*>),
    PACKET_HOOK(EnableLight, Fence<EnableLight, DWORD, BOOL>),
    PACKET_HOOK(ReadLightEnable, Fence<ReadLightEnable, DWORD, BOOL*>),
    PACKET_HOOK(SetPlane, Fence<SetPlane, DWORD, const float*>),
    PACKET_HOOK(ReadPlane, Fence<ReadPlane, DWORD, float*>),
    PACKET_HOOK(State, Scalar<State, D3DRENDERSTATETYPE, DWORD>),
    PACKET_HOOK(ReadState, Fence<ReadState, D3DRENDERSTATETYPE, DWORD*>),
    PACKET_HOOK(ReadTexture, Fence<ReadTexture, DWORD, IDirect3DBaseTexture9**>),
    PACKET_HOOK(Texture, Bind<Texture, 1, DWORD, IDirect3DBaseTexture9*>),
    PACKET_HOOK(ReadTextureStage, Fence<ReadTextureStage, DWORD, D3DTEXTURESTAGESTATETYPE, DWORD*>),
    PACKET_HOOK(TextureStage, Scalar<TextureStage, DWORD, D3DTEXTURESTAGESTATETYPE, DWORD>),
    PACKET_HOOK(ReadSampler, Fence<ReadSampler, DWORD, D3DSAMPLERSTATETYPE, DWORD*>),
    PACKET_HOOK(Sampler, Scalar<Sampler, DWORD, D3DSAMPLERSTATETYPE, DWORD>),
    PACKET_HOOK(Palette, Fence<Palette, UINT>),
    PACKET_HOOK(Scissor, Fence<Scissor, const RECT*>),
    PACKET_HOOK(ReadScissor, Fence<ReadScissor, RECT*>),
    PACKET_HOOK(Draw, Fence<Draw, D3DPRIMITIVETYPE, UINT, UINT>),
    PACKET_HOOK(Indexed, Scalar<Indexed, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT>),
    PACKET_HOOK(DrawUp, Fence<DrawUp, D3DPRIMITIVETYPE, UINT, const void*, UINT>),
    PACKET_HOOK(IndexedUp,
                Fence<IndexedUp, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT>),
    PACKET_HOOK(85, Fence<85, UINT, UINT, UINT, IDirect3DVertexBuffer9*, IDirect3DVertexDeclaration9*, DWORD>),
    PACKET_HOOK(Declaration, Bind<Declaration, 0, IDirect3DVertexDeclaration9*>),
    PACKET_HOOK(ReadDeclaration, Fence<ReadDeclaration, IDirect3DVertexDeclaration9**>),
    PACKET_HOOK(Fvf, Fence<Fvf, DWORD>),
    PACKET_HOOK(ReadFvf, Fence<ReadFvf, DWORD*>),
    PACKET_HOOK(VertexShader, Fence<VertexShader, IDirect3DVertexShader9*>),
    PACKET_HOOK(ReadVertexShader, Fence<ReadVertexShader, IDirect3DVertexShader9**>),
    PACKET_HOOK(Stream, Bind<Stream, 1, UINT, IDirect3DVertexBuffer9*, UINT, UINT>),
    PACKET_HOOK(ReadStream, Fence<ReadStream, UINT, IDirect3DVertexBuffer9**, UINT*, UINT*>),
    PACKET_HOOK(Frequency, Fence<Frequency, UINT, UINT>),
    PACKET_HOOK(ReadFrequency, Fence<ReadFrequency, UINT, UINT*>),
    PACKET_HOOK(IndexBuffer, Bind<IndexBuffer, 0, IDirect3DIndexBuffer9*>),
    PACKET_HOOK(ReadIndices, Fence<ReadIndices, IDirect3DIndexBuffer9**>),
    PACKET_HOOK(PixelShader, Fence<PixelShader, IDirect3DPixelShader9*>),
    PACKET_HOOK(ReadPixelShader, Fence<ReadPixelShader, IDirect3DPixelShader9**>)};
#undef PACKET_HOOK

void** deviceTable = nullptr;
Recorder* runtime = nullptr;
assets::ResetObserver resetLayers = nullptr;
device_route::Route deviceRoute;

bool InstallDeviceCommands(IDirect3DDevice9* device, const void* codeOwner) noexcept
{
    auto** table = *reinterpret_cast<void***>(device);
    if (!device_route::Region(table, device_route::kDeviceMethods * sizeof(void*)))
        return false;
    unsigned writable = 0, installed = 0;
    for (; writable < hooks.size(); ++writable)
    {
        auto& hook = hooks[writable];
        auto* raw = table[hook.index];
        if (device_route::Region(raw, 1, true) != codeOwner ||
            !VirtualProtect(table + hook.index, sizeof(void*), PAGE_READWRITE, &hook.protection))
        {
#ifdef SAP_BENCHMARK
            char reason[64]{};
            std::snprintf(reason, sizeof(reason), "packet_command_rejected_%u", unsigned(hook.index));
            sap_benchmark::BootMarker(reason);
#endif
            break;
        }
        original[hook.index] = raw;
    }
    if (writable == hooks.size())
        for (; installed < hooks.size(); ++installed)
        {
            const auto& hook = hooks[installed];
            if (InterlockedCompareExchangePointer(table + hook.index, hook.replacement, original[hook.index]) !=
                original[hook.index])
                break;
        }
    const bool success = installed == hooks.size();
    if (!success)
        while (installed)
        {
            const auto& hook = hooks[--installed];
            InterlockedCompareExchangePointer(table + hook.index, original[hook.index], hook.replacement);
        }
    while (writable)
    {
        const auto& hook = hooks[--writable];
        DWORD unused = 0;
        VirtualProtect(table + hook.index, sizeof(void*), hook.protection, &unused);
    }
    if (success)
        deviceTable = table;
    return success;
}

void RemoveDeviceCommands() noexcept
{
    if (!deviceTable)
        return;
    for (const auto& hook : hooks)
    {
        DWORD previous = 0;
        auto** slot = deviceTable + hook.index;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous))
        {
            InterlockedCompareExchangePointer(slot, original[hook.index], hook.replacement);
            DWORD unused = 0;
            VirtualProtect(slot, sizeof(void*), previous, &unused);
        }
    }
    deviceTable = nullptr;
}

void ResetDevice(void*) noexcept
{
    // Reset keeps the COM device and its method table. Only discard
    // device-dependent jobs here. Available revalidates the whole route.
    if (runtime)
        runtime->ReleaseCache();
    resetLayers(nullptr);
}

void PrepareDevice(IDirect3DDevice9* gameDevice) noexcept
{
    features::Set(features::Packets, features::Unavailable);
    auto* device = deviceRoute.Resolve(gameDevice);
    auto** table = device_route::Methods(device);
    if (!table)
    {
        SAP_PACKET_STAGE("packet_route_failed");
        return;
    }
    const auto* backend = device_route::Region(table[Indexed], 1, true);
    device_route::Regions regions;
    D3DCAPS9 caps{};
    if (!backend || !device_route::SupportsReplayDevice(device, regions, caps))
    {
        SAP_PACKET_STAGE("packet_device_contract_failed");
        return;
    }
    if (!MatrixPalette::Supported(caps) || caps.MaxTextureBlendStages < 2 || caps.MaxSimultaneousTextures < 2)
    {
        SAP_PACKET_STAGE("packet_caps_failed");
        return;
    }
    if (runtime && runtime->Device() != device)
        return;
    std::unique_ptr<Recorder> pending;
    if (!runtime)
        pending.reset(new (std::nothrow) Recorder(device));
    if ((!runtime && !pending) || !presentation::YieldToRecorder(table) || !InstallDeviceCommands(device, backend))
    {
        SAP_PACKET_STAGE("packet_commands_failed");
        return;
    }
    if (!assets::EnsureDevice(device, &ResetDevice, true))
    {
        SAP_PACKET_STAGE("packet_resource_observers_failed");
        RemoveDeviceCommands();
        return;
    }
    // The plugin is pinned. The worker and recorder have process lifetime.
    if (pending)
        runtime = pending.release();
    features::Set(features::Replay, features::Waiting);
    features::Set(features::Early, assets::FullObservation() ? features::Waiting : features::Blocked);
    features::Set(features::Packets);
}

bool pendingDevice = false;
} // namespace

bool Install(HMODULE module, assets::ResetObserver reset) noexcept
{
    // Recording intercepts every draw, even when no packet can be replayed.
    // Keep that cost and the device method hooks out of the default installation.
    if (settings::Read(module, L"World", L"PacketRenderer") != 1)
    {
        for (auto id : {features::Packets, features::Replay, features::Early, features::Alpha})
            features::Set(id, features::Disabled);
        return false;
    }
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) != 0x400000)
        return false;
    resetLayers = reset;
    pendingDevice = true;
    return true;
}

bool Recording() noexcept
{
    return pendingDevice || (runtime && deviceTable);
}

bool Bound() noexcept
{
    return deviceTable != nullptr;
}

bool Retire(IDirect3DDevice9* device, bool shared) noexcept
{
    if (!runtime || !deviceTable || recorder || !device)
        return false;
    device_route::Regions memory;
    auto* backend = runtime->Device();
    if (!deviceRoute.Intact(device, backend, memory) || !deviceRoute.CallbacksIdle(memory) ||
        !device_route::BackendTableIntact(backend, deviceTable, memory))
        return false;

    // Keep only the selector and an asleep worker. The next trial must
    // start with fresh lifetimes and acquire the device from presentation.
    if (!assets::ReleaseDeviceHooks(backend, shared))
    {
        SAP_PACKET_STAGE("packet_detach_deferred");
        return false;
    }
    RemoveDeviceCommands();
    runtime->Retire();
    pendingDevice = true;
    features::Set(features::Packets, features::Disabled);
    features::Set(features::Replay, features::Disabled);
    features::Set(features::Alpha, features::Disabled);
#ifdef SAP_BENCHMARK
    char line[80]{};
    sprintf_s(line, "packet_recorder_retired_frame_%u", *reinterpret_cast<unsigned*>(0xB7CB4C));
    sap_benchmark::BootMarker(line);
#endif
    return true;
}

bool Available(IDirect3DDevice9* device, device_route::Regions& memory) noexcept
{
    // Loading can replace the device table. Start only when an eligible
    // render range actually needs observation, outside presentation.
    if (pendingDevice && device)
    {
#ifdef SAP_BENCHMARK
        char line[80]{};
        sprintf_s(line, "packet_recorder_start_frame_%u", *reinterpret_cast<unsigned*>(0xB7CB4C));
        sap_benchmark::BootMarker(line);
#endif
        pendingDevice = false;
        SAP_PACKET_STAGE("packet_range_setup");
        PrepareDevice(device);
    }
    if (!runtime || !deviceTable)
    {
        SAP_EVENT(NoRecorder);
        return false;
    }
    if (!assets::ResetReady())
    {
        SAP_EVENT(ResetPending);
        return false;
    }
    auto* backend = runtime->Device();
    const bool sameDevice = runtime->Usable() &&
        (deviceRoute.Intact(device, backend, memory) || deviceRoute.Resolve(device) == backend) &&
        device_route::BackendTableIntact(backend, deviceTable, memory);
    const bool needsBinding = sameDevice && deviceTable[Indexed] == original[Indexed] &&
        device_route::OriginalDispatch(deviceTable, hooks, original);
    if (needsBinding)
    {
        if (!deviceRoute.CallbacksIdle(memory))
            return false;
        if (assets::RestoreDeviceHooks(backend))
        {
            for (const auto& hook : hooks)
                if (InterlockedCompareExchangePointer(deviceTable + hook.index, hook.replacement,
                                                       original[hook.index]) != original[hook.index])
                    break;
            // The common validation below rejects and rolls back a partial bind.
        }
    }
    const bool valid = sameDevice &&
        assets::DeviceHooksIntact(backend) && std::all_of(hooks.begin(), hooks.end(), [](const auto& hook) {
            return deviceTable[hook.index] == hook.replacement;
        });
    if (valid)
    {
        if (needsBinding)
            SAP_PACKET_STAGE("packet_dispatch_restored");
        if (deviceRoute.CallbacksIdle(memory))
            return true;
        SAP_EVENT(CallbacksBusy);
        return false;
    }
#ifdef SAP_BENCHMARK
    if (!runtime->Usable())
        SAP_PACKET_STAGE("packet_runtime_failed");
    else if (deviceRoute.Resolve(device) != backend)
        SAP_PACKET_STAGE("packet_device_changed");
    else if (!device_route::BackendTableIntact(backend, deviceTable, memory))
        SAP_PACKET_STAGE("packet_table_changed");
    else
    {
        if (!assets::DeviceHooksIntact(backend))
            SAP_PACKET_STAGE("packet_resource_hook_changed");
        if (!needsBinding)
        {
            MEMORY_BASIC_INFORMATION info{};
            VirtualQuery(deviceTable, &info, sizeof(info));
            char line[64]{};
            sprintf_s(line, "packet_dispatch_rejected_protection_%lx", info.Protect);
            sap_benchmark::BootMarker(line);
        }
        unsigned restored = 0, changed = 0;
        for (const auto& hook : hooks)
        {
            restored += deviceTable[hook.index] == original[hook.index];
            changed += deviceTable[hook.index] != hook.replacement;
        }
        char reason[96]{};
        std::snprintf(reason, sizeof(reason), "packet_slots_changed_%u_restored_%u", changed, restored);
        sap_benchmark::BootMarker(reason);
    }
#endif
    SAP_EVENT(RouteLost);
    for (auto id : {features::Packets, features::Replay, features::Early})
        features::Set(id, features::Unavailable);
    runtime->Reset();
    assets::StopBufferCapture();
    RemoveDeviceCommands();
    return false;
}

void BeginFrame(unsigned frame) noexcept
{
    runtime->BeginFrame(frame);
}

void ReleaseCache() noexcept
{
    if (runtime)
        runtime->ReleaseCache();
}

bool BeginRange(const void* const* entities, unsigned count, Pass pass, ReadReplayInputs readInputs) noexcept
{
    const bool valid = runtime && deviceTable && assets::ResetReady() && runtime->Usable() && deviceRoute.CallbacksIdle();
    const auto mode = world_compat::Choose(valid, valid && readInputs && assets::HooksIntact());
    if (mode == world_compat::Mode::Stock)
        return false;
    // Loss of an observer never authorizes skipping the native render callback.
    // Recorder::CommandFor compares each payload and Finish rechecks the
    // mirrored buffer lifetimes and revisions immediately before submission.
#ifdef SAP_BENCHMARK
    if (readInputs)
    {
        SAP_PACKET_STAGE("early_requested");
        if (mode == world_compat::Mode::Full)
            SAP_PACKET_STAGE("early_observers_intact");
    }
#endif
    if (mode == world_compat::Mode::VerifiedCommands)
        readInputs = nullptr;
    return runtime->Begin(entities, count, pass, readInputs);
}

void EndRange() noexcept
{
    if (deviceRoute.CallbacksIdle())
        runtime->Finish();
    else
        runtime->Interrupt();
}

} // namespace world_packets
