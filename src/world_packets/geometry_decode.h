#pragma once

#include "buffer_mirror.h"
#include <d3d9.h>
#include <limits>

namespace world_buffer
{
struct Stream
{
    const void* buffer = nullptr;
    unsigned offset = 0;
    unsigned stride = 0;
};

struct Layout
{
    enum : unsigned
    {
        Position,
        Color,
        UV,
        Count
    };
    struct Element
    {
        unsigned stream, offset, bytes;
    };
    std::array<Element, Count> attributes{};

    bool Read(const D3DVERTEXELEMENT9* elements, unsigned count) noexcept
    {
        *this = {};
        if (!elements || count != Count + 1 || elements[count - 1].Stream != 0xff ||
            elements[count - 1].Type != D3DDECLTYPE_UNUSED)
            return false;
        for (unsigned i = 0; i < Count; ++i)
        {
            const auto& element = elements[i];
            if (element.Stream >= 2 || element.Method != D3DDECLMETHOD_DEFAULT || element.UsageIndex)
                return false;

            unsigned field = Count, bytes = 0;
            if (element.Type == D3DDECLTYPE_FLOAT3 && element.Usage == D3DDECLUSAGE_POSITION)
            {
                field = Position;
                bytes = 3 * sizeof(float);
            }
            else if (element.Type == D3DDECLTYPE_D3DCOLOR && element.Usage == D3DDECLUSAGE_COLOR)
            {
                field = Color;
                bytes = sizeof(DWORD);
            }
            else if (element.Type == D3DDECLTYPE_FLOAT2 && element.Usage == D3DDECLUSAGE_TEXCOORD)
            {
                field = UV;
                bytes = 2 * sizeof(float);
            }
            if (field == Count || attributes[field].bytes)
                return false;
            attributes[field] = {element.Stream, element.Offset, bytes};
        }
        return true;
    }
};

struct Draw
{
    int base;
    unsigned minimum, vertices, indexStart, triangles;
    bool strip = false;

    unsigned SourceIndices() const noexcept { return strip ? triangles + 2 : triangles * 3; }
};

struct Vertex
{
    float x, y, z;
    DWORD color;
    float u, v;
};
static_assert(sizeof(Vertex) == 24);

// Expand backwards in the output buffer. Odd triangles keep their first
// vertex and reverse the last two, including across degenerate connectors.
inline void ExpandTriangleStrip(std::vector<std::uint16_t>& indices, unsigned triangles) noexcept
{
    for (auto i = triangles; i-- > 0;)
    {
        const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
        indices[3 * i] = a;
        indices[3 * i + 1] = (i & 1) ? c : b;
        indices[3 * i + 2] = (i & 1) ? b : c;
    }
}

class Mesh
{
  public:
    bool Capture(Mirror& mirror, const std::array<Stream, 2>& streams, const Layout& layout, const void* indices,
                 D3DFORMAT indexFormat, const Draw& draw) noexcept
    {
        *this = {};
        const auto base = static_cast<std::int64_t>(draw.base) + draw.minimum;
        if (base < 0 || !draw.vertices || draw.vertices > 65536 || !draw.triangles || draw.triangles > 524288 ||
            !indices)
            return false;

        unsigned indexBytes = 0;
        if (indexFormat == D3DFMT_INDEX16)
            indexBytes = sizeof(std::uint16_t);
        else if (indexFormat == D3DFMT_INDEX32)
            indexBytes = sizeof(std::uint32_t);
        else
            return false;

        const auto start = static_cast<std::uint64_t>(draw.indexStart) * indexBytes;
        if (start > (std::numeric_limits<unsigned>::max)())
            return false;
        indices_ = mirror.Capture(indices, static_cast<unsigned>(start), draw.SourceIndices() * indexBytes);
        if (!indices_)
            return false;

        std::array<unsigned, 2> ends{};
        for (const auto& element : layout.attributes)
        {
            if (element.stream >= streams.size() || !element.bytes || !streams[element.stream].buffer ||
                element.offset + element.bytes > streams[element.stream].stride)
                return false;
            auto& end = ends[element.stream];
            end = (std::max)(end, element.offset + element.bytes);
        }

        for (unsigned i = 0; i < streams.size(); ++i)
        {
            if (!ends[i])
                continue;
            const auto& stream = streams[i];
            const auto offset = static_cast<std::uint64_t>(base) * stream.stride + stream.offset;
            const auto size = static_cast<std::uint64_t>(draw.vertices - 1) * stream.stride + ends[i];
            if (offset > (std::numeric_limits<unsigned>::max)() || size > (std::numeric_limits<unsigned>::max)())
                return false;
            vertices_[i] = mirror.Capture(stream.buffer, static_cast<unsigned>(offset), static_cast<unsigned>(size));
            if (!vertices_[i])
                return false;
            strides_[i] = stream.stride;
            starts_[i] = static_cast<unsigned>(offset);
        }
        draw_ = draw;
        layout_ = layout;
        indexBytes_ = indexBytes;
        return true;
    }

    std::array<Mirror::Stamp, 3> Dependencies() const noexcept
    {
        return {indices_.Identity(), vertices_[0].Identity(), vertices_[1].Identity()};
    }

    // Scoped to the owning mirror. Its lifetime counter never recycles on Reset.
    using Key = std::array<std::uint64_t, 24>;
    Key Identity() const noexcept
    {
        Key key{};
        unsigned i = 0;
        for (auto rev : Dependencies())
        {
            key[i++] = rev.lifetime;
            key[i++] = rev.revision;
        }
        for (auto e : layout_.attributes)
        {
            key[i++] = e.stream;
            key[i++] = e.offset;
            key[i++] = e.bytes;
        }
        for (auto start : starts_) key[i++] = start;
        for (auto stride : strides_) key[i++] = stride;
        key[i++] = draw_.minimum;
        key[i++] = draw_.vertices;
        key[i++] = draw_.indexStart;
        key[i++] = draw_.triangles;
        key[i] = indexBytes_ * 2 + unsigned(draw_.strip);
        return key;
    }

    bool Decode(std::vector<Vertex>& vertices, std::vector<std::uint16_t>& indices) const
    {
        if (!indexBytes_)
            return false;
        indices.resize(draw_.triangles * 3);
        for (unsigned i = 0; i < draw_.SourceIndices(); ++i)
        {
            std::uint32_t index = 0;
            if (!indices_.Copy(i * indexBytes_, &index, indexBytes_) || index < draw_.minimum ||
                index - draw_.minimum >= draw_.vertices ||
                (draw_.strip && index == (indexBytes_ == 2 ? 0xFFFFu : 0xFFFFFFFFu)))
                return false;
            indices[i] = static_cast<std::uint16_t>(index - draw_.minimum);
        }
        if (draw_.strip)
            ExpandTriangleStrip(indices, draw_.triangles);
        vertices.resize(draw_.vertices);
        for (unsigned i = 0; i < draw_.vertices; ++i)
        {
            auto& vertex = vertices[i];
            if (!ReadVertex(Layout::Position, i, &vertex.x) || !ReadVertex(Layout::Color, i, &vertex.color) ||
                !ReadVertex(Layout::UV, i, &vertex.u))
                return false;
        }
        return true;
    }

  private:
    bool ReadVertex(unsigned field, unsigned index, void* output) const noexcept
    {
        const auto& attr = layout_.attributes[field];
        return vertices_[attr.stream].Copy(index * strides_[attr.stream] + attr.offset, output, attr.bytes);
    }

    std::array<Mirror::Slice, 2> vertices_;
    Mirror::Slice indices_;
    std::array<unsigned, 2> strides_{}, starts_{};
    Draw draw_{};
    Layout layout_{};
    unsigned indexBytes_ = 0;
};

// Worker-local cache of decoded geometry. No textures, device objects or
// mirror pages are retained. The complete key, never its hash, permits reuse.
class StaticMeshes
{
    struct Entry
    {
        Mesh::Key key{};
        std::vector<Vertex> vertices;
        std::vector<std::uint16_t> indices;
    };
    std::array<Entry, 128> entries_{};

  public:
    bool Decode(const Mesh& mesh, std::vector<Vertex>& vertices, std::vector<std::uint16_t>& indices, bool& reused)
    {
        const auto key = mesh.Identity();
        unsigned hash = 0;
        for (auto part : key)
            hash = (hash ^ static_cast<unsigned>(part)) * 16777619u;
        auto& entry = entries_[hash >> 25];
        reused = !entry.vertices.empty() && entry.key == key;
        if (reused)
        {
            vertices = entry.vertices;
            indices = entry.indices;
            return true;
        }
        if (!mesh.Decode(vertices, indices)) return false;
        // Bound stored payload to 4 MiB. Build before replacing the old
        // entry so allocation failure cannot publish a mismatched key.
        if (vertices.size()*sizeof(Vertex) + indices.size()*sizeof(std::uint16_t) <= 32768)
            entry = Entry{key, vertices, indices};
        return true;
    }
};
} // namespace world_buffer
