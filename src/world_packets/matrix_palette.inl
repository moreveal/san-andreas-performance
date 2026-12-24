struct SourceVertex
{
    float x, y, z;
    DWORD color;
    float u, v;
};
struct SlotVertex
{
    float x, y, z;
    DWORD slot, color;
    float u, v;
};
struct MeshSource
{
    std::vector<SourceVertex> vertices;
    std::vector<std::uint16_t> indices;
};
static_assert(sizeof(SourceVertex) == 24 && sizeof(SlotVertex) == 28);

class MatrixPalette
{
    static constexpr unsigned Slots = 8;
    static constexpr DWORD FvfCode =
        D3DFVF_XYZB1 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_DIFFUSE | D3DFVF_TEX1;

    struct TextureState
    {
        IDirect3DBaseTexture9* texture = nullptr;
        std::array<DWORD, samplerCount> sampler{};
        bool operator==(const TextureState& rhs) const
        {
            return texture == rhs.texture && sampler == rhs.sampler;
        }
    };
    struct Item
    {
        unsigned mesh, matrix;
    };
    struct Group
    {
        std::vector<Item> draws;
        std::vector<unsigned> matrices;
        TextureState material{};
        std::vector<std::pair<unsigned, unsigned>> binds;
        unsigned start = 0, minimum = 0, count = 0, triangles = 0;
        unsigned instanceStart = 0, instances = 0, firstSlot = 0;
    };
    struct Operation
    {
        unsigned index;
        bool draw;
    };
    struct SavedStreams
    {
        struct Stream
        {
            IDirect3DVertexBuffer9* buffer = nullptr;
            UINT offset = 0, stride = 0;
        };
        std::array<Stream, 2> streams{};
        IDirect3DIndexBuffer9* indices = nullptr;
        IDirect3DVertexDeclaration9* layout = nullptr;
        std::array<D3DMATRIX, Slots - 1> transforms{};

        DWORD blend = 0, indexed = 0;
        TextureState material{};
        IDirect3DPixelShader9* pixelShader = nullptr;
        ~SavedStreams()
        {
            for (auto& stream : streams)
                if (stream.buffer)
                    stream.buffer->Release();
            if (indices)
                indices->Release();

            if (layout)
                layout->Release();
            if (pixelShader)
                pixelShader->Release();
            if (material.texture)
                material.texture->Release();
        }
    };
    std::vector<Operation> ops_;
    std::vector<D3DMATRIX> transforms_;
    std::vector<Group> groups_;
    std::vector<Command> original_, finalBindings_;

    D3DMATRIX lastWorld_{};
    TextureState lastTexture_{};
    IDirect3DVertexBuffer9* vertices_ = nullptr;
    IDirect3DIndexBuffer9* indices_ = nullptr;
    std::vector<SlotVertex> stagingVertices_;
    std::vector<std::uint32_t> stagingIndices_;
    std::vector<std::uint16_t> compact_;
    std::vector<DWORD> instanceSlots_;
    retained::Instances instances_;
    bool narrow_{};
#ifdef SAP_BENCHMARK
    unsigned savedBytes_{};
#endif
    unsigned verticesUploaded_ = 0, indicesUploaded_ = 0;
    unsigned payloadBytes_ = 0;
    bool uploadComplete_ = false;
    unsigned matrixSlots_ = 1;

  public:
    bool Ready() const noexcept
    {
        return uploadComplete_;
    }
    unsigned PayloadBytes() const noexcept
    {
        return payloadBytes_;
    }
    ~MatrixPalette()
    {
        Reset();
    }
    void Reset() noexcept
    {
        if (vertices_)
            vertices_->Release();
        if (indices_)
            indices_->Release();
        vertices_ = nullptr;
        indices_ = nullptr;
        instances_.Reset();
        compact_.clear();
        instanceSlots_.clear();
        narrow_ = false;
        stagingVertices_.clear();
        stagingIndices_.clear();
        verticesUploaded_ = indicesUploaded_ = 0;
        payloadBytes_ = 0;
        uploadComplete_ = false;
        matrixSlots_ = 1;
        ops_.clear();
        groups_.clear();
        transforms_.clear();
        original_.clear();
    }

    enum class UploadStatus
    {
        Pending,
        Ready,
        Failed
    };
    // Called on a fresh object. This stage only touches immutable snapshots.
    bool Prepare(const std::vector<Command>& tape, const D3DMATRIX& world, const DrawState& initial,
                 const std::vector<MeshSource>& sources, bool retain)
    {
        original_.clear();
        finalBindings_.clear();
        auto current = world;
        TextureState material{initial.texture, initial.sampler};
        Group run;
        const auto flush = [&] {
            if (run.draws.empty())
                return;
            ops_.push_back({unsigned(groups_.size()), true});
            groups_.push_back(std::move(run));
            run = {};
        };
        unsigned matrixId = invalidIndex;
        for (unsigned i = 0; i < tape.size(); ++i)
        {
            const auto& cmd = tape[i];
            if (Structural(cmd.slot))
            {
                finalBindings_.push_back(cmd);
                continue;
            }
            if (cmd.slot == Transform)
            {
                if (cmd.bytes != sizeof(MatrixCommand)) return false;
                const auto& value = *reinterpret_cast<const MatrixCommand*>(cmd.data);
                if (value.key == D3DTS_WORLD)
                {
                    current = value.payload;
                    matrixId = invalidIndex;
                    continue;
                }
                if (value.key != D3DTS_PROJECTION && value.key != D3DTS_VIEW)
                    return false;
            }

            if (cmd.slot == Texture)
            {
                if (cmd.bytes != sizeof(TextureCommand)) return false;
                const auto& args = reinterpret_cast<const TextureCommand*>(cmd.data)->input;
                if (std::get<0>(args) != 0)
                    return false;
                material.texture = std::get<1>(args);
                continue;
            }
            if (cmd.slot == Sampler)
            {
                const auto& args = *reinterpret_cast<const SetSampler*>(cmd.data);
                const auto key = unsigned(std::get<1>(args));
                if (std::get<0>(args) != 0 || key < 1 || key >= samplerCount)
                    return false;
                material.sampler[key] = std::get<2>(args);
                continue;
            }
            if (cmd.slot == Indexed)
            {
                const auto& args = *reinterpret_cast<const IndexedTuple*>(cmd.data);
                const auto mesh = cmd.source;
                if (mesh >= sources.size() || !std::get<5>(args))
                    return false;
                if (matrixId == invalidIndex)
                {
                    const auto found = std::find_if(transforms_.begin(), transforms_.end(), [&](const auto& m) {
                        return !std::memcmp(&m, &current, sizeof(m));
                    });
                    matrixId = unsigned(found - transforms_.begin());
                    if (found == transforms_.end())
                        transforms_.push_back(current);
                }

                const bool newMatrix =
                    std::find(run.matrices.begin(), run.matrices.end(), matrixId) == run.matrices.end();
                // Keep the native texture stage. A material boundary includes
                // sampler state and transitions to or from a null texture.
                if (!run.draws.empty() && ((newMatrix && run.matrices.size() == Slots) || !(run.material == material)))
                    flush();
                run.material = material;
                if (std::find(run.matrices.begin(), run.matrices.end(), matrixId) == run.matrices.end())
                    run.matrices.push_back(matrixId);
                run.draws.push_back({mesh, matrixId});
                continue;
            }
            if (cmd.slot != Transform && cmd.slot != State && cmd.slot != Texture && cmd.slot != Sampler &&
                cmd.slot != Material && cmd.slot != TextureStage && cmd.slot != Light && cmd.slot != EnableLight)
                return false;
            if (cmd.slot == State)
            {
                const auto state = std::get<0>(*reinterpret_cast<const SetRender*>(cmd.data));
                if (state == D3DRS_VERTEXBLEND || state == D3DRS_INDEXEDVERTEXBLENDENABLE || state == D3DRS_FILLMODE)
                    return false;
            }
            flush();
            ops_.push_back({static_cast<unsigned>(original_.size()), false});
            original_.push_back(cmd);
        }
        flush();
        if (groups_.empty())
            return false;
        lastWorld_ = current;
        lastTexture_ = material;

        // Each material group needs its transforms resident at the same time.
        // Evict the transform whose next reference is furthest away.
        std::vector<std::vector<unsigned>> uses(transforms_.size());
        for (unsigned g = 0; g < groups_.size(); ++g)
            for (auto id : groups_[g].matrices)
                uses[id].push_back(g);
        std::vector<unsigned> next(transforms_.size());
        std::array<unsigned, Slots> resident{};

        resident.fill(invalidIndex);
        auto& vertices = stagingVertices_;
        auto& indices = stagingIndices_;
        unsigned vertexCount = 0, indexCount = 0;
        for (const auto& group : groups_)
        {
            for (const auto& draw : group.draws)
            {
                const auto& source = sources[draw.mesh];
                const auto bytes = source.vertices.size() * sizeof(SlotVertex) +
                                   source.indices.size() * sizeof(std::uint32_t);
                if (bytes > kMaxPacketBytes - payloadBytes_)
                    return false;
                payloadBytes_ += static_cast<unsigned>(bytes);
                vertexCount += static_cast<unsigned>(source.vertices.size());
                indexCount += static_cast<unsigned>(source.indices.size());
            }
        }
        if (!vertexCount || !indexCount)
            return false;
#ifdef SAP_BENCHMARK
        const auto expanded = payloadBytes_;
#endif
        vertices.reserve(vertexCount);
        indices.reserve(indexCount);
        for (unsigned g = 0; g < groups_.size(); ++g)
        {
            auto& group = groups_[g];
            for (auto id : group.matrices)
                ++next[id];
            for (auto id : group.matrices)
            {
                if (std::find(resident.begin(), resident.end(), id) != resident.end())
                    continue;
                unsigned slot = invalidIndex, furthest = 0;
                for (unsigned j = 0; j < Slots; ++j)
                {
                    const auto candidate = resident[j];
                    if (candidate == invalidIndex)
                    {
                        slot = j;
                        break;
                    }
                    if (std::find(group.matrices.begin(), group.matrices.end(), candidate) != group.matrices.end())
                        continue;
                    const auto later =
                        next[candidate] < uses[candidate].size() ? uses[candidate][next[candidate]] : invalidIndex;
                    if (slot == invalidIndex || later > furthest)
                    {
                        slot = j;
                        furthest = later;
                    }
                }
                if (slot == invalidIndex)
                    return false;
                resident[slot] = id;
                group.binds.emplace_back(slot, id);
                matrixSlots_ |= 1u << slot;
            }

            group.start = unsigned(indices.size());
            group.minimum = unsigned(vertices.size());
            // Only a whole, consecutive equal-mesh group can use one
            // hardware draw. Store the mesh once. If instancing cannot
            // start, the same mesh can be submitted per transform.
            if (retain && group.draws.size() >= 2 && group.matrices.size() > 1 &&
                instanceSlots_.size() + group.draws.size() <= 1024 &&
                group.draws.size() * sizeof(DWORD) <= kMaxPacketBytes - payloadBytes_ &&
                std::all_of(group.draws.begin()+1, group.draws.end(), [&](const Item& item) {
                    return retained::SameMesh(sources[group.draws.front().mesh], sources[item.mesh]);
                }))
            {
                group.instanceStart = unsigned(instanceSlots_.size());
                group.instances = unsigned(group.draws.size());
                for (auto draw : group.draws)
                    instanceSlots_.push_back(DWORD(std::find(resident.begin(), resident.end(), draw.matrix) - resident.begin()));
                group.firstSlot = instanceSlots_[group.instanceStart];
                payloadBytes_ += group.instances * sizeof(DWORD);
            }
            for (const auto& draw : group.draws)
            {
                const auto slot = unsigned(std::find(resident.begin(), resident.end(), draw.matrix) - resident.begin());
                const auto& source = sources[draw.mesh];
                const auto base = unsigned(vertices.size());

                for (const auto& v : source.vertices)
                    vertices.push_back(
                        {v.x, v.y, v.z, slot, v.color, v.u, v.v});

                for (auto i : source.indices)
                    indices.push_back(base + i);
                if (group.instances)
                {
                    payloadBytes_ -= (group.instances - 1) * unsigned(source.vertices.size()*sizeof(SlotVertex) +
                                                                     source.indices.size()*sizeof(std::uint32_t));
                    break;
                }
            }
            group.triangles = (unsigned(indices.size()) - group.start) / 3;
            group.count = unsigned(vertices.size()) - group.minimum;
        }

        if (retain && retained::Pack16(indices, compact_))
        {
            narrow_ = true;
            payloadBytes_ -= unsigned(indices.size()) * 2;
            std::vector<std::uint32_t>().swap(indices);
        }
#ifdef SAP_BENCHMARK
        savedBytes_ = expanded - payloadBytes_;
#endif
        return true;
    }

    UploadStatus Upload(IDirect3DDevice9* device, unsigned budget)
    {
        if (Ready())
            return UploadStatus::Ready;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(180);
        const auto yield = [&] { return std::chrono::steady_clock::now() >= deadline; };
        if (stagingVertices_.empty() || (stagingIndices_.empty() && compact_.empty()))
            return UploadStatus::Failed;
        const auto vertexBytes = UINT(stagingVertices_.size() * sizeof(SlotVertex));
        const auto indexBytes = narrow_ ? UINT(compact_.size()*2) : UINT(stagingIndices_.size()*4);
        const void* indexData = narrow_ ? static_cast<const void*>(compact_.data()) : stagingIndices_.data();
        if (!vertices_)
        {
            D3DCAPS9 caps{};
            if (FAILED(device->GetDeviceCaps(&caps)) || caps.MaxVertexBlendMatrixIndex < Slots - 1 ||
                stagingVertices_.size() > caps.MaxVertexIndex ||
                FAILED(device->CreateVertexBuffer(vertexBytes, D3DUSAGE_WRITEONLY, FvfCode, D3DPOOL_MANAGED, &vertices_,
                                                  nullptr)))
                return UploadStatus::Failed;
            if (yield())
                return UploadStatus::Pending;
        }
        if (!indices_)
        {
            if (FAILED(device->CreateIndexBuffer(indexBytes, D3DUSAGE_WRITEONLY, narrow_ ? D3DFMT_INDEX16 : D3DFMT_INDEX32, D3DPOOL_MANAGED,
                                                 &indices_, nullptr)))
                return UploadStatus::Failed;
            if (yield())
                return UploadStatus::Pending;
        }
        const auto copy = [&](auto* target, const void* source, unsigned& complete, unsigned size) {
            const auto count = (std::min)(budget, size - complete);
            if (!count)
                return true;
            void* dest = nullptr;
            if (FAILED(target->Lock(complete, count, &dest, 0)))
                return false;
            std::memcpy(dest, static_cast<const std::byte*>(source) + complete, count);
            if (FAILED(target->Unlock()))
                return false;
            complete += count;
            budget -= count;
            return true;
        };
        if (!copy(vertices_, stagingVertices_.data(), verticesUploaded_, vertexBytes))
            return UploadStatus::Failed;
        if (yield())
            return UploadStatus::Pending;
        if (!copy(indices_, indexData, indicesUploaded_, indexBytes))
            return UploadStatus::Failed;
        if (verticesUploaded_ != vertexBytes || indicesUploaded_ != indexBytes)
            return UploadStatus::Pending;
        if (!instanceSlots_.empty())
        {
            if (budget < instanceSlots_.size()*sizeof(DWORD) || yield()) return UploadStatus::Pending;
            if (instances_.Upload(*device, instanceSlots_)) SAP_PACKET_STAGE("instances_uploaded");
            std::vector<DWORD>().swap(instanceSlots_);
        }
        std::vector<std::uint16_t>().swap(compact_);
        uploadComplete_ = true;
        std::vector<SlotVertex>().swap(stagingVertices_);
        std::vector<std::uint32_t>().swap(stagingIndices_);
        return UploadStatus::Ready;
    }

    HRESULT Play(IDirect3DDevice9* device, bool& started) const
    {
        SavedStreams saved;
        const auto save = [&] {
            for (unsigned i = 0; i < saved.streams.size(); ++i)
            {
                auto& s = saved.streams[i];
                if (FAILED(device->GetStreamSource(i, &s.buffer, &s.offset, &s.stride)))
                    return false;
            }
            for (unsigned i = 1; i < Slots; ++i)
                if ((matrixSlots_ & (1u << i)) &&
                    FAILED(device->GetTransform(D3DTS_WORLDMATRIX(i), &saved.transforms[i - 1])))
                    return false;

            {
                if (FAILED(device->GetPixelShader(&saved.pixelShader)) || saved.pixelShader)
                    return false;
                auto& t = saved.material;
                if (FAILED(device->GetTexture(0, &t.texture)))
                    return false;
                for (unsigned i = 1; i < samplerCount; ++i)
                    if (FAILED(device->GetSamplerState(0, static_cast<D3DSAMPLERSTATETYPE>(i), &t.sampler[i])))
                        return false;
            }
            return SUCCEEDED(device->GetIndices(&saved.indices)) &&
                   SUCCEEDED(device->GetVertexDeclaration(&saved.layout)) &&
                   SUCCEEDED(device->GetRenderState(D3DRS_VERTEXBLEND, &saved.blend)) &&
                   SUCCEEDED(device->GetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, &saved.indexed));
        };
        if (!save())
            return E_FAIL;
        UINT frequency{};
        for (UINT i=0; i<2; ++i)
            if (FAILED(device->GetStreamSourceFreq(i, &frequency)) || frequency != 1) return E_FAIL;
        started = true;
#ifdef SAP_BENCHMARK
        auto& totals = sap_profile::current.rigid;
        totals.savedBytes += savedBytes_;
        ++totals.plays;
        totals.compact += narrow_;
#endif
        HRESULT result = D3D_OK;
        const auto use = [&](HRESULT status) {
            if (FAILED(status))
                result = status;
        };
        use(device->SetStreamSource(0, vertices_, 0, sizeof(SlotVertex)));
        use(device->SetStreamSource(1, nullptr, 0, 0));
        use(device->SetIndices(indices_));
        use(device->SetFVF(FvfCode));
        use(device->SetRenderState(D3DRS_VERTEXBLEND, D3DVBF_0WEIGHTS));
        use(device->SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, TRUE));

        auto active = saved.material;
        const auto bind = [&](const TextureState& texture) {
            if (active.texture != texture.texture)
                use(device->SetTexture(0, texture.texture));
            for (unsigned i = 1; i < samplerCount; ++i)
                if (active.sampler[i] != texture.sampler[i])
                    use(device->SetSamplerState(0, static_cast<D3DSAMPLERSTATETYPE>(i), texture.sampler[i]));
            active = texture;
        };
        for (const auto& op : ops_)
        {
            if (!op.draw)
            {
                const auto& cmd = original_[op.index];
                use(cmd.run(device, cmd.data));
            }
            else
            {
                const auto& g = groups_[op.index];

                bind(g.material);
                for (const auto& [slot, id] : g.binds)
                    use(device->SetTransform(D3DTS_WORLDMATRIX(slot), &transforms_[id]));
#ifdef SAP_BENCHMARK
                totals.draws += unsigned(g.draws.size());
                ++totals.batches;
#endif
                if (g.instances && SUCCEEDED(result))
                {
                    const auto status = instances_.Draw(*device, g.instanceStart, g.instances, g.minimum,
                        g.count, g.start, g.triangles, FvfCode);
#ifdef SAP_BENCHMARK
                    ++totals.candidates;
                    totals.hardware += status == S_OK;
#endif
                    if (status != S_FALSE)
                    {
                        use(status);
                        if (FAILED(status)) break;
                        SAP_PACKET_STAGE("instances_played");
                        continue;
                    }
                    const auto transform = D3DTS_WORLDMATRIX(g.firstSlot);
                    for (auto draw : g.draws)
                    {
                        use(device->SetTransform(transform, &transforms_[draw.matrix]));
                        if (FAILED(result)) break;
                        use(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, g.minimum, g.count, g.start, g.triangles));
                        if (FAILED(result)) break;
                    }
                    use(device->SetTransform(transform, &transforms_[g.draws.front().matrix]));
                    if (FAILED(result)) break;
                    continue;
                }
                if (FAILED(result)) break;
                use(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, g.minimum, g.count, g.start, g.triangles));
            }
        }

        bind(lastTexture_);
        use(device->SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, saved.indexed));
        use(device->SetRenderState(D3DRS_VERTEXBLEND, saved.blend));
        use(device->SetVertexDeclaration(saved.layout));
        use(device->SetIndices(saved.indices));
        for (unsigned i = 0; i < saved.streams.size(); ++i)
        {
            const auto& s = saved.streams[i];
            use(device->SetStreamSource(i, s.buffer, s.offset, s.stride));
        }
        for (unsigned i = 1; i < Slots; ++i)
            if (matrixSlots_ & (1u << i))
                use(device->SetTransform(D3DTS_WORLDMATRIX(i), &saved.transforms[i - 1]));
        use(device->SetTransform(D3DTS_WORLD, &lastWorld_));
        for (const auto& cmd : finalBindings_)
            use(cmd.run(device, cmd.data));
        return result;
    }

  private:
};
