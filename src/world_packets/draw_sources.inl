struct GeometryBindings
{
    std::array<world_buffer::Stream, 2> streams{};
    IDirect3DIndexBuffer9* indices = nullptr;
    IDirect3DVertexDeclaration9* declaration = nullptr;

    bool operator==(const GeometryBindings& other) const noexcept
    {
        if (indices != other.indices || declaration != other.declaration)
            return false;
        for (unsigned i = 0; i < streams.size(); ++i)
        {
            const auto& a = streams[i];
            const auto& b = other.streams[i];
            if (a.buffer != b.buffer || a.offset != b.offset || a.stride != b.stride)
                return false;
        }
        return true;
    }

    bool Read(IDirect3DDevice9* device) noexcept
    {
        bool valid = true;
        for (unsigned i = 0; i < streams.size(); ++i)
        {
            IDirect3DVertexBuffer9* buffer = nullptr;
            auto& stream = streams[i];
            valid &= SUCCEEDED(device->GetStreamSource(i, &buffer, &stream.offset, &stream.stride));
            stream.buffer = buffer;
            if (buffer)
                buffer->Release();
        }
        valid &= SUCCEEDED(device->GetIndices(&indices));
        if (indices)
            indices->Release();
        valid &= SUCCEEDED(device->GetVertexDeclaration(&declaration));
        if (declaration)
            declaration->Release();
        return valid;
    }
};

bool Structural(unsigned slot) noexcept
{
    return slot == Stream || slot == IndexBuffer || slot == Declaration;
}

struct MirroredSources
{
    std::vector<world_buffer::Mesh> meshes;
    std::vector<world_buffer::Mirror::Stamp> dependencies;

    // Read the D3D descriptors and pin their buffer revisions while the
    // render thread still owns all command bindings. The worker only reads
    // the resulting metadata and the CPU mirrors.
    bool Freeze(GeometryBindings current, const std::vector<Command>& commands)
    {
        GeometryBindings recorded;
        for (const auto& command : commands)
        {
            if (!ApplyBinding(current, command))
            {
                SAP_PACKET_STAGE("freeze_binding");
                return false;
            }
            if (command.slot != Indexed)
                continue;
            const auto& draw = *reinterpret_cast<const IndexedTuple*>(command.data);
            if ((std::get<0>(draw) != D3DPT_TRIANGLELIST && std::get<0>(draw) != D3DPT_TRIANGLESTRIP) ||
                !current.indices || !current.declaration)
            {
                SAP_PACKET_STAGE("freeze_draw");
                return false;
            }
            if (recorded == current)
                continue;

            auto* layout = Find(layouts_, current.declaration);
            if (!layout)
            {
                std::array<D3DVERTEXELEMENT9, 65> elements{};
                UINT count = static_cast<UINT>(elements.size());
                world_buffer::Layout copy;
                if (FAILED(current.declaration->GetDeclaration(elements.data(), &count)) ||
                    !copy.Read(elements.data(), count))
                {
                    SAP_PACKET_STAGE("freeze_layout");
#ifdef SAP_BENCHMARK
                    static const bool logged = [&] {
                        for (unsigned j = 0; j < count && j < elements.size(); ++j)
                        {
                            const auto& e = elements[j];
                            char msg[100];
                            sprintf_s(msg,"layout_stream_%u_offset_%u_type_%u_usage_%u_index_%u",
                                      e.Stream,e.Offset,e.Type,e.Usage,e.UsageIndex);
                            sap_benchmark::BootMarker(msg);
                        }
                        return true;
                    }();
                    (void)logged;
#endif
                    return false;
                }
                layout = &layouts_.emplace_back(current.declaration, copy).second;
            }
            if (!Find(formats_, current.indices))
            {
                D3DINDEXBUFFER_DESC desc{};
                if (FAILED(current.indices->GetDesc(&desc)) || !Remember(current.indices))
                {
                    SAP_PACKET_STAGE("freeze_index");
                    return false;
                }
                formats_.emplace_back(current.indices, desc.Format);
            }
            for (const auto& attribute : layout->attributes)
                if (!Remember(current.streams[attribute.stream].buffer))
                {
                    SAP_PACKET_STAGE("freeze_vertex");
#ifdef SAP_BENCHMARK
                    static const bool noted = [&] {
                        const auto* raw = current.streams[attribute.stream].buffer;
                        auto* vb = static_cast<IDirect3DVertexBuffer9*>(const_cast<void*>(raw));
                        D3DVERTEXBUFFER_DESC desc{};
                        if (vb && SUCCEEDED(vb->GetDesc(&desc)))
                        {
                            char msg[120];
                            sprintf_s(msg,"missing_stream_%u_size_%u_usage_%u_fvf_%u_pool_%u",
                                      attribute.stream,desc.Size,desc.Usage,desc.FVF,static_cast<unsigned>(desc.Pool));
                            sap_benchmark::BootMarker(msg);
                        }
                        return true;
                    }();
                    (void)noted;
#endif
                    return false;
                }
            recorded = current;
        }
        if (formats_.empty())
            SAP_PACKET_STAGE("freeze_no_draws");
        return !formats_.empty();
    }

    bool Capture(GeometryBindings current, std::vector<Command>& commands)
    {
        struct View
        {
            GeometryBindings bindings;
            IndexedTuple draw;
        };
        std::vector<View> unique;
        unsigned verticesLeft = kMaxSourceVertices;
        unsigned indicesLeft = kMaxSourceIndices;
        auto& mirror = world_layer::assets::SourceBuffers();
        for (auto& command : commands)
        {
            if (!ApplyBinding(current, command))
                return false;
            if (command.slot != Indexed)
                continue;
            const auto& draw = *reinterpret_cast<const IndexedTuple*>(command.data);
            const auto found = std::find_if(unique.begin(), unique.end(), [&](const auto& saved) {
                return saved.draw == draw && saved.bindings == current;
            });
            command.source = static_cast<unsigned>(found - unique.begin());
            if (found != unique.end())
                continue;
            const auto vertices = std::get<3>(draw);
            const auto triangles = std::get<5>(draw);
            if (vertices > verticesLeft || triangles > indicesLeft / 3)
                return false;
            verticesLeft -= vertices;
            indicesLeft -= triangles * 3;
            const auto* format = Find(formats_, current.indices);
            const auto* layout = Find(layouts_, current.declaration);
            auto& mesh = meshes.emplace_back();
            if (!format || !layout ||
                !mesh.Capture(
                    mirror, current.streams, *layout, current.indices, *format,
                    {std::get<1>(draw), std::get<2>(draw), std::get<3>(draw), std::get<4>(draw), std::get<5>(draw),
                     std::get<0>(draw) == D3DPT_TRIANGLESTRIP}))
                return false;
            unique.push_back({current, draw});
        }
        return !meshes.empty() && mirror.Current(dependencies);
    }

  private:
    static bool ApplyBinding(GeometryBindings& current, const Command& command) noexcept
    {
        if (command.slot == Stream)
        {
            using Payload = Binding<UINT, IDirect3DVertexBuffer9*, UINT, UINT>;
            const auto [slot, buffer, offset, stride] = reinterpret_cast<const Payload*>(command.data)->input;
            if (slot >= current.streams.size())
                return !buffer;
            current.streams[slot] = {buffer, offset, stride};
        }
        else if (command.slot == IndexBuffer)
        {
            using Payload = Binding<IDirect3DIndexBuffer9*>;
            current.indices = std::get<0>(reinterpret_cast<const Payload*>(command.data)->input);
        }
        else if (command.slot == Declaration)
        {
            using Payload = Binding<IDirect3DVertexDeclaration9*>;
            current.declaration = std::get<0>(reinterpret_cast<const Payload*>(command.data)->input);
        }
        return true;
    }

    template <class Key, class Value>
    static Value* Find(std::vector<std::pair<Key, Value>>& entries, Key key) noexcept
    {
        const auto entry = std::find_if(entries.begin(), entries.end(),
                                        [key](const auto& candidate) { return candidate.first == key; });
        return entry == entries.end() ? nullptr : &entry->second;
    }

    bool Remember(const void* buffer)
    {
        if (std::any_of(dependencies.begin(), dependencies.end(),
                        [buffer](auto stamp) { return stamp.buffer == buffer; }))
            return true;
        const auto stamp = world_layer::assets::SourceBuffers().Identity(buffer);
        if (!stamp.buffer)
            return false;
        dependencies.push_back(stamp);
        return true;
    }

    std::vector<std::pair<IDirect3DIndexBuffer9*, D3DFORMAT>> formats_;
    std::vector<std::pair<IDirect3DVertexDeclaration9*, world_buffer::Layout>> layouts_;
};
