#pragma once
#include <d3d9.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace retained
{
// Only combine an entire consecutive material group. Geometry equality
// includes prelighting, UVs and index order. Pointer equality isn't enough.
template<class Mesh>
bool SameMesh(const Mesh& a, const Mesh& b) noexcept
{
    return !a.vertices.empty() && a.vertices.size() == b.vertices.size() && a.indices == b.indices &&
           !std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(a.vertices[0]));
}

inline bool Pack16(const std::vector<std::uint32_t>& source, std::vector<std::uint16_t>& result)
{
    for (auto index : source)
        if (index > 65535) return false;
    result.resize(source.size());
    for (size_t i=0; i<source.size(); ++i) result[i] = static_cast<std::uint16_t>(source[i]);
    return true;
}

// The existing verified DXVK path consumes the same fixed-function
// blend indices as the palette. Move only that attribute to stream 1.
// No custom vertex shader, copied lighting or baked view/projection.
class Instances
{
    IDirect3DVertexDeclaration9* layout_{};
    IDirect3DVertexBuffer9* stream_{};
    UINT count_{};

  public:
    Instances() = default;
    Instances(const Instances&) = delete;
    Instances& operator=(const Instances&) = delete;
    ~Instances() { Reset(); }

    void Reset() noexcept
    {
        if (stream_) stream_->Release();
        if (layout_) layout_->Release();
        stream_ = nullptr;
        layout_ = nullptr;
        count_ = 0;
    }

    bool Upload(IDirect3DDevice9& d, const std::vector<DWORD>& slots) noexcept
    {
        Reset();
        D3DCAPS9 caps{};
        if (slots.size() < 2 || slots.size() > 1024 || FAILED(d.GetDeviceCaps(&caps)) ||
            caps.VertexShaderVersion < D3DVS_VERSION(3,0) || caps.MaxStreams < 2 ||
            caps.MaxStreamStride < 28 || !(caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) ||
            !(caps.DeclTypes & D3DDTCAPS_UBYTE4) || d.GetSoftwareVertexProcessing()) return false;
        for (auto slot : slots)
            if (slot > 7 || slot > caps.MaxVertexBlendMatrixIndex) return false;
        static const D3DVERTEXELEMENT9 elements[]{
            {0,0,D3DDECLTYPE_FLOAT3,0,D3DDECLUSAGE_POSITION,0},
            {0,16,D3DDECLTYPE_D3DCOLOR,0,D3DDECLUSAGE_COLOR,0},
            {0,20,D3DDECLTYPE_FLOAT2,0,D3DDECLUSAGE_TEXCOORD,0},
            {1,0,D3DDECLTYPE_UBYTE4,0,D3DDECLUSAGE_BLENDINDICES,0}, D3DDECL_END()
        };
        const UINT bytes = static_cast<UINT>(slots.size()*sizeof(DWORD));
        void* mapped{};
        if (FAILED(d.CreateVertexDeclaration(elements, &layout_)) ||
            FAILED(d.CreateVertexBuffer(bytes, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &stream_, nullptr)) ||
            FAILED(stream_->Lock(0, bytes, &mapped, 0)))
        {
            Reset();
            return false;
        }
        std::memcpy(mapped, slots.data(), bytes);
        if (FAILED(stream_->Unlock())) { Reset(); return false; }
        count_ = static_cast<UINT>(slots.size());
        return true;
    }

    // Only called inside a palette scope with null stream 1, unit
    // frequencies and a known FVF. S_FALSE permits immediate fallback.
    HRESULT Draw(IDirect3DDevice9& d, UINT first, UINT count, UINT minimum, UINT vertices,
                 UINT start, UINT triangles, DWORD fvf) const noexcept
    {
        if (count < 2 || count > count_ || first > count_ - count) return S_FALSE;
        HRESULT result = S_FALSE;
        if (SUCCEEDED(d.SetVertexDeclaration(layout_)) &&
            SUCCEEDED(d.SetStreamSource(1, stream_, first*sizeof(DWORD), sizeof(DWORD))) &&
            SUCCEEDED(d.SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count)) &&
            SUCCEEDED(d.SetStreamSourceFreq(1, UINT(D3DSTREAMSOURCE_INSTANCEDATA) | 1u)))
        {
            const auto draw = d.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, minimum, vertices, start, triangles);
            result = FAILED(draw) ? draw : S_OK;
        }
        const auto restore = [&](HRESULT hr) { if (FAILED(hr)) result = hr; };
        restore(d.SetStreamSourceFreq(0,1));
        restore(d.SetStreamSourceFreq(1,1));
        restore(d.SetStreamSource(1,nullptr,0,0));
        restore(d.SetFVF(fvf));
        return result;
    }
};
}
