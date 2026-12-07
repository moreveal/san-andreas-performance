#pragma once

#include <d3d9.h>

#include <array>

namespace stencil
{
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
