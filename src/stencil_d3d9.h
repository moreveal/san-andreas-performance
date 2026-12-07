#pragma once

#include <d3d9.h>

#include <array>

namespace stencil
{
constexpr bool AlphaTestAcceptsOpaque(DWORD function, DWORD reference) noexcept
{
    // Leave a quantization step at the top of the range for interpolated alpha.
    return function == D3DCMP_ALWAYS || (function == D3DCMP_GREATEREQUAL && reference < 255) ||
           (function == D3DCMP_GREATER && reference < 254);
}

class VolumeRasterState
{
  public:
    explicit VolumeRasterState(IDirect3DDevice9& device) noexcept : device_(device) {}
    ~VolumeRasterState()
    {
        if (restoreColor_)
            device_.SetRenderState(D3DRS_COLORWRITEENABLE, colorMask_);
        if (restoreAlpha_)
            device_.SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    }

    VolumeRasterState(const VolumeRasterState&) = delete;
    VolumeRasterState& operator=(const VolumeRasterState&) = delete;

    // The native Im3D node supplies untextured, opaque diffuse alpha on stage 0.
    void EnableForOpaqueVolumes() noexcept
    {
        if (!(fixedFunction_ = HasFixedFunctionInputs()))
            return;

        DWORD function{}, reference{};
        if (Reads(D3DRS_ALPHATESTENABLE, TRUE) &&
            SUCCEEDED(device_.GetRenderState(D3DRS_ALPHAFUNC, &function)) &&
            SUCCEEDED(device_.GetRenderState(D3DRS_ALPHAREF, &reference)) &&
            AlphaTestAcceptsOpaque(function, reference))
            restoreAlpha_ = SUCCEEDED(device_.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE));

        if (Reads(D3DRS_ALPHABLENDENABLE, TRUE) && Reads(D3DRS_SRCBLEND, D3DBLEND_ZERO) &&
            Reads(D3DRS_DESTBLEND, D3DBLEND_ONE) && Reads(D3DRS_BLENDOP, D3DBLENDOP_ADD) &&
            Reads(D3DRS_SEPARATEALPHABLENDENABLE, FALSE) && Reads(D3DRS_SRGBWRITEENABLE, FALSE) &&
            HasStandardColorTarget() &&
            SUCCEEDED(device_.GetRenderState(D3DRS_COLORWRITEENABLE, &colorMask_)) && colorMask_ != 0)
            restoreColor_ = SUCCEEDED(device_.SetRenderState(D3DRS_COLORWRITEENABLE, 0));
    }

    bool PositionOnly() const noexcept
    {
        return fixedFunction_ && (restoreAlpha_ || Reads(D3DRS_ALPHATESTENABLE, FALSE)) &&
               (restoreColor_ || Reads(D3DRS_COLORWRITEENABLE, 0));
    }

  private:
    bool Reads(D3DRENDERSTATETYPE state, DWORD expected) const noexcept
    {
        DWORD value{};
        return SUCCEEDED(device_.GetRenderState(state, &value)) && value == expected;
    }

    bool HasFixedFunctionInputs() const noexcept
    {
        IDirect3DPixelShader9* pixelShader{};
        const HRESULT pixelResult = device_.GetPixelShader(&pixelShader);
        if (pixelShader)
        {
            pixelShader->Release();
            return false;
        }
        if (FAILED(pixelResult))
            return false;

        IDirect3DVertexShader9* vertexShader{};
        const HRESULT vertexResult = device_.GetVertexShader(&vertexShader);
        if (vertexShader)
        {
            vertexShader->Release();
            return false;
        }
        if (FAILED(vertexResult))
            return false;

        DWORD stage0Result{}, stage1Color{};
        return SUCCEEDED(device_.GetTextureStageState(0, D3DTSS_RESULTARG, &stage0Result)) &&
               stage0Result == D3DTA_CURRENT &&
               SUCCEEDED(device_.GetTextureStageState(1, D3DTSS_COLOROP, &stage1Color)) &&
               stage1Color == D3DTOP_DISABLE;
    }

    bool HasStandardColorTarget() const noexcept
    {
        IDirect3DSurface9* target{};
        if (FAILED(device_.GetRenderTarget(0, &target)) || !target)
            return false;
        D3DSURFACE_DESC description{};
        const HRESULT result = target->GetDesc(&description);
        target->Release();
        return SUCCEEDED(result) &&
               (description.Format == D3DFMT_X8R8G8B8 || description.Format == D3DFMT_A8R8G8B8);
    }

    IDirect3DDevice9& device_;
    DWORD colorMask_{};
    bool restoreAlpha_{};
    bool fixedFunction_{};
    bool restoreColor_{};
};

class TwoSidedStencil
{
  public:
    explicit TwoSidedStencil(IDirect3DDevice9& device) noexcept : device_(device) {}
    ~TwoSidedStencil()
    {
        while (changed_ != 0)
        {
            --changed_;
            device_.SetRenderState(states_[changed_], previous_[changed_]);
        }
    }

    TwoSidedStencil(const TwoSidedStencil&) = delete;
    TwoSidedStencil& operator=(const TwoSidedStencil&) = delete;

    bool Enable() noexcept
    {
        D3DCAPS9 caps;
        if (FAILED(device_.GetDeviceCaps(&caps)) || !(caps.StencilCaps & D3DSTENCILCAPS_TWOSIDED))
            return false;

        for (unsigned i = 0; i < states_.size(); ++i)
            if (FAILED(device_.GetRenderState(states_[i], &previous_[i])))
                return false;

        const auto cull = previous_[0];
        if ((cull != D3DCULL_CW && cull != D3DCULL_CCW) || previous_[1] != D3DSTENCILOP_INCR ||
            previous_.back() != FALSE)
            return false;

        // Keep the increment on the faces that survive stock culling.
        constexpr DWORD increment = D3DSTENCILOP_INCR;
        constexpr DWORD decrement = D3DSTENCILOP_DECR;
        const std::array<DWORD, states_.size()> desired{D3DCULL_NONE,
                                                        cull == D3DCULL_CCW ? increment : decrement,
                                                        cull == D3DCULL_CW ? increment : decrement,
                                                        D3DSTENCILOP_KEEP,
                                                        D3DSTENCILOP_KEEP,
                                                        D3DCMP_ALWAYS,
                                                        TRUE};
        for (; changed_ < states_.size(); ++changed_)
            if (FAILED(device_.SetRenderState(states_[changed_], desired[changed_])))
                return false;
        return true;
    }

  private:
    static constexpr std::array states_{D3DRS_CULLMODE,           D3DRS_STENCILZFAIL,    D3DRS_CCW_STENCILZFAIL,
                                        D3DRS_CCW_STENCILFAIL,    D3DRS_CCW_STENCILPASS, D3DRS_CCW_STENCILFUNC,
                                        D3DRS_TWOSIDEDSTENCILMODE};

    IDirect3DDevice9& device_;
    std::array<DWORD, states_.size()> previous_{};
    unsigned changed_ = 0;
};
} // namespace stencil
