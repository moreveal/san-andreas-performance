struct Point
{
    float x, y, z;
};
struct MeshBounds
{
    std::array<Point, 8> corners{};
};
struct SpatialBox
{
    std::array<float, 3> low, high;
    bool known = false;
};

using IndexedTuple = std::tuple<D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT>;
using SetRender = std::tuple<D3DRENDERSTATETYPE, DWORD>;
using SetSampler = std::tuple<DWORD, D3DSAMPLERSTATETYPE, DWORD>;
template <class K, class V>
struct IndexedCopy
{
    K key;
    V payload;
};
template <typename... Args>
struct Binding
{
    std::tuple<Args...> input;
    IUnknown* retained;
};
using MatrixCommand = IndexedCopy<D3DTRANSFORMSTATETYPE, D3DMATRIX>;
using TextureCommand = Binding<DWORD, IDirect3DBaseTexture9*>;
constexpr unsigned invalidIndex = ~0u;
constexpr unsigned samplerCount = 14;
constexpr unsigned softRenderCount = 3;
constexpr D3DRENDERSTATETYPE softRender[softRenderCount]{D3DRS_CULLMODE, D3DRS_LIGHTING, D3DRS_AMBIENT};

struct DrawState
{
    IDirect3DBaseTexture9* texture = nullptr;
    unsigned world = 0;
    std::array<DWORD, samplerCount> sampler{};
    std::array<DWORD, softRenderCount> render{};
};
struct PlanDraw
{
    unsigned mesh;
    unsigned world;
    std::uintptr_t texture;
};
struct DrawCommand
{
    DrawState state;
    unsigned mesh;
    unsigned command;
};

inline SpatialBox TransformBox(const MeshBounds& box, const D3DMATRIX& transform)
{
    SpatialBox result{};
    result.low.fill(INFINITY);
    result.high.fill(-INFINITY);
    result.known = true;
    for (const auto& point : box.corners)
        for (unsigned i = 0; i < 3; ++i)
        {
            const auto value =
                ((point.x * transform.m[0][i] + point.y * transform.m[1][i]) + point.z * transform.m[2][i]) +
                transform.m[3][i];
            result.known &= std::isfinite(value) && std::abs(value) <= 8000.f;
            result.low[i] = (std::min)(result.low[i], value - .125f);
            result.high[i] = (std::max)(result.high[i], value + .125f);
        }
    return result;
}
inline bool Disjoint(const SpatialBox& a, const SpatialBox& b)
{
    if (!a.known || !b.known)
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (a.high[i] + 8.f < b.low[i] || b.high[i] + 8.f < a.low[i])
            return true;
    return false;
}
struct Plan
{
    std::vector<unsigned> order;

    void Build(const std::vector<D3DMATRIX>& worlds, const std::vector<PlanDraw>& draws,
               const std::vector<MeshBounds>& geometry)
    {
        order.clear();
        order.reserve(draws.size());
        std::vector<SpatialBox> bounds;
        bounds.reserve(draws.size());
        std::vector<std::uintptr_t> materials;
        materials.reserve(draws.size());
        for (const auto& draw : draws)
        {
            bounds.push_back(TransformBox(geometry[draw.mesh], worlds[draw.world]));
            materials.push_back(draw.texture);
        }
        std::sort(materials.begin(), materials.end());
        materials.erase(std::unique(materials.begin(), materials.end()), materials.end());
        std::vector<unsigned> key;
        key.reserve(draws.size());
        for (const auto& draw : draws)
            key.push_back(
                unsigned(std::lower_bound(materials.begin(), materials.end(), draw.texture) - materials.begin()));
        std::vector<std::deque<unsigned>> ready(materials.size());

        constexpr unsigned maxWindow = 2048;
        unsigned last = ~0u;
        for (unsigned start = 0; start < draws.size(); start += maxWindow)
        {
            const auto end = (std::min)(unsigned(draws.size()), start + maxWindow);
            std::vector<std::vector<unsigned>> successors(end - start);
            std::vector<unsigned> predecessors(end - start);
            for (unsigned j = start; j < end; ++j)
            {
                for (unsigned i = start; i < j; ++i)
                    if (!Disjoint(bounds[i], bounds[j]))
                    {
                        successors[i - start].push_back(j);
                        ++predecessors[j - start];
                    }
                if (!predecessors[j - start])
                    ready[key[j]].push_back(j);
            }
            for (unsigned j = start; j < end; ++j)
            {
                if (last >= ready.size() || ready[last].empty())
                {
                    last = 0;
                    for (unsigned i = 1; i < ready.size(); ++i)
                        if (ready[i].size() > ready[last].size() ||
                            (!ready[i].empty() && ready[i].size() == ready[last].size() &&
                             ready[i].front() < ready[last].front()))
                            last = i;
                }
                auto& selected = ready[last];
                if (selected.empty())
                {
                    order.resize(draws.size());
                    for (unsigned i = 0; i < order.size(); ++i)
                        order[i] = i;
                    return;
                }
                const auto next = selected.front();
                selected.pop_front();
                order.push_back(next);
                for (auto successor : successors[next - start])
                    if (!--predecessors[successor - start])
                        ready[key[successor]].push_back(successor);
            }
        }
    }
};

struct DrawReordering
{
    enum : unsigned
    {
        Plans = 16
    };
    std::vector<D3DMATRIX> matrices;
    std::vector<DrawCommand> draws;
    std::vector<PlanDraw> keys;
    DrawState source{}, applied{};
    D3DMATRIX projection{};
    std::array<DWORD, 256> renderState{};
    unsigned segment = 0;
    bool preserveOrder = false;
    const std::vector<MeshBounds>* geometry = nullptr;

    DrawReordering()
    {
        matrices.reserve(2048);
        draws.reserve(4096);
        keys.reserve(4096);
    }
    bool CompatibleProjection() const
    {
        if (projection._14 != 0.f || projection._24 != 0.f || projection._34 != 1.f || projection._44 != 0.f ||
            projection._13 != 0.f || projection._23 != 0.f || projection._11 < 0.5f || projection._22 < 0.5f ||
            projection._33 <= 1.f || projection._43 >= -.28f)
            return false;
        const auto clipEnd = -projection._43 / (projection._33 - 1.f);
        return clipEnd > 100.f && clipEnd < 2000.f;
    }
    bool CanReorder() const
    {
        return !preserveOrder && renderState[D3DRS_ALPHABLENDENABLE] == FALSE &&
               renderState[D3DRS_ZENABLE] == D3DZB_TRUE && renderState[D3DRS_ZWRITEENABLE] == TRUE &&
               renderState[D3DRS_ZFUNC] == D3DCMP_LESSEQUAL && renderState[D3DRS_STENCILENABLE] == FALSE &&
               CompatibleProjection();
    }
    template <typename Apply, typename Run>
    void Flush(Apply& apply, Run& run)
    {
        if (draws.empty())
            return;
        const auto issue = [&](const DrawCommand& draw) {
            apply(draw.state);
            run(draw.command);
        };
        if (draws.size() < 2 || segment >= Plans)
        {
            for (const auto& draw : draws)
                issue(draw);
        }
        else
        {
            ++segment;
            Plan plan;
            keys.clear();
            for (const auto& draw : draws)
                keys.push_back({draw.mesh, draw.state.world, reinterpret_cast<std::uintptr_t>(draw.state.texture)});
            plan.Build(matrices, keys, *geometry);
            for (unsigned id : plan.order)
                issue(draws[id]);
        }
        draws.clear();
    }
    template <typename Commands, typename Run, typename WorldApply, typename TextureApply, typename SamplerApply,
              typename RenderApply>
    void Replay(const Commands& commands, unsigned begin, unsigned end, Run run, WorldApply world, TextureApply texture,
                SamplerApply sampler, RenderApply render)
    {
        const auto apply = [&](const DrawState& state) {
            if (applied.world != state.world)
            {
                world(matrices[state.world]);
            }
            if (applied.texture != state.texture)
            {
                texture(state.texture);
            }
            for (unsigned i = 1; i < samplerCount; ++i)
                if (applied.sampler[i] != state.sampler[i])
                {
                    sampler(static_cast<D3DSAMPLERSTATETYPE>(i), state.sampler[i]);
                }
            for (unsigned i = 0; i < softRenderCount; ++i)
                if (applied.render[i] != state.render[i])
                    render(softRender[i], state.render[i]);
            applied = state;
        };
        for (auto i = begin; i < end; ++i)
        {
            const auto& item = commands[i];
            switch (item.slot)
            {
            case Transform: {
                const auto& value = *reinterpret_cast<const MatrixCommand*>(item.data);
                if (value.key == D3DTS_WORLD)
                {
                    source.world = unsigned(matrices.size());
                    matrices.push_back(value.payload);
                    continue;
                }
                if (value.key == D3DTS_PROJECTION)
                {
                    Flush(apply, run);
                    apply(source);
                    run(i);
                    projection = value.payload;
                    continue;
                }
                break;
            }
            case Texture: {
                const auto& args = reinterpret_cast<const TextureCommand*>(item.data)->input;
                if (std::get<0>(args) == 0)
                {
                    source.texture = std::get<1>(args);
                    continue;
                }
                break;
            }
            case Sampler: {
                const auto& args = *reinterpret_cast<const SetSampler*>(item.data);
                const auto key = unsigned(std::get<1>(args));
                if (std::get<0>(args) == 0 && key >= 1 && key < samplerCount)
                {
                    source.sampler[key] = std::get<2>(args);
                    continue;
                }
                break;
            }
            case State: {
                const auto& args = *reinterpret_cast<const SetRender*>(item.data);
                const auto key = std::get<0>(args);
                unsigned j = 0;
                for (; j < softRenderCount; ++j)
                    if (key == softRender[j])
                    {
                        source.render[j] = std::get<1>(args);
                        break;
                    }
                if (j < softRenderCount)
                    continue;
                Flush(apply, run);
                apply(source);
                run(i);
                if (unsigned(key) < renderState.size())
                    renderState[key] = std::get<1>(args);
                continue;
            }
            case Indexed: {
                const auto mesh = item.source;
                if (mesh != invalidIndex && CanReorder())
                {
                    draws.push_back({source, mesh, i});
                    continue;
                }
                break;
            }
            default:
                break;
            }
            Flush(apply, run);
            apply(source);
            run(i);
        }
        Flush(apply, run);
        apply(source);
    }
};
