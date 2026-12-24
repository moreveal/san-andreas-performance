#include "stencil_d3d9.h"
#include "menu_mouse.h"
#include "features.h"
#include <cstdio>
#include "menu.h"
#include "performance_mode.h"
#include <d3d9.h>

namespace performance
{
volatile long enabled = 1;
bool InForeground() noexcept { return true; }
}

// Simulate a neighboring overlay changing its resources and render states
// on both sides of SAP, including a device reset with the menu open.
bool TestOverlay(IDirect3DDevice9& device, D3DPRESENT_PARAMETERS& params)
{
    D3DCAPS9 caps{};
    if (FAILED(device.GetDeviceCaps(&caps))) return false;
    const bool supported = (caps.StencilCaps & D3DSTENCILCAPS_TWOSIDED) != 0;
    unsigned activated = 0;
    sap_menu::open = true;
    for (unsigned i=0; i<24; ++i)
    {
        IDirect3DTexture9* texture{};
        IDirect3DVertexBuffer9* stream{};
        if (FAILED(device.CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr)) ||
            FAILED(device.CreateVertexBuffer(256, D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC,
                                              0, D3DPOOL_DEFAULT, &stream, nullptr))) return false;
        void* data{};
        D3DLOCKED_RECT pixels{};
        if (FAILED(stream->Lock(0, 256, &data, D3DLOCK_DISCARD))) return false;
        std::memset(data, i, 256);
        if (FAILED(stream->Unlock()) || FAILED(texture->LockRect(0, &pixels, nullptr, 0))) return false;
        std::memset(pixels.pBits, 255-i, 64);
        if (FAILED(texture->UnlockRect(0)) || FAILED(device.SetTexture(0, texture)) ||
            FAILED(device.SetStreamSource(0, stream, 0, 16))) return false;
        const DWORD cull = i%3==0 ? D3DCULL_NONE : i%3==1 ? D3DCULL_CW : D3DCULL_CCW;
        if (FAILED(device.SetRenderState(D3DRS_CULLMODE, cull)) ||
            FAILED(device.SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_INCR))) return false;
        {
            stencil::TwoSidedStencil state(device);
            const bool enabled = state.Enable();
            if (enabled != (supported && cull != D3DCULL_NONE)) return false;
            activated += enabled;
        }
        sap_menu::Draw(&device);
        DWORD actual{}, op{}, two{};
        IDirect3DBaseTexture9* bound{};
        IDirect3DVertexBuffer9* buffer{};
        UINT offset{}, stride{};
        if (FAILED(device.GetRenderState(D3DRS_CULLMODE, &actual)) || actual != cull ||
            FAILED(device.GetRenderState(D3DRS_STENCILZFAIL, &op)) || op != D3DSTENCILOP_INCR ||
            FAILED(device.GetRenderState(D3DRS_TWOSIDEDSTENCILMODE, &two)) || two ||
            FAILED(device.GetTexture(0, &bound)) || bound != texture ||
            FAILED(device.GetStreamSource(0, &buffer, &offset, &stride)) ||
            buffer != stream || offset || stride != 16) return false;
        bound->Release();
        buffer->Release();
        device.SetTexture(0, nullptr);
        device.SetStreamSource(0, nullptr, 0, 0);
        texture->Release();
        stream->Release();
        if (i%6==5 && FAILED(device.Reset(&params))) return false;
    }
    std::printf("Overlay cycles 24, two-sided stencil activations %u, resets 4\n", activated);
    return !supported || activated==16;
}

int main()
{
    auto* api = Direct3DCreate9(D3D_SDK_VERSION);
    if (!api)
        return 77;
    HWND window = CreateWindowW(L"STATIC", L"SAP", WS_POPUP, 0, 0, 800, 600, nullptr, nullptr, nullptr, nullptr);
    // Check independent axes, diagonal travel, clipping and scaled viewports.
    menu_mouse::Position point{400, 300};
    point.Advance(20, -35, 800, 600, 800, 600);
    if (point.x != 420 || point.y != 265) return 16;
    point.Advance(-70, 0, 800, 600, 400, 300);
    if (point.x != 280 || point.y != 265) return 17;
    point.Advance(0, 40, 800, 600, 400, 300);
    if (point.x != 280 || point.y != 345) return 18;
    point.Advance(5000, -5000, 800, 600, 800, 600);
    if (point.x != 799 || point.y != 0) return 19;
    if (!menu_mouse::Start()) return 20;
    menu_mouse::Stop();
    RAWINPUTDEVICE existing{1, 2, 0, window};
    if (!RegisterRawInputDevices(&existing, 1, sizeof(existing))) return 21;
    if (!menu_mouse::Start()) return 22;
    menu_mouse::Stop();
    RAWINPUTDEVICE devices[16]{};
    UINT count = 16;
    const auto registered = GetRegisteredRawInputDevices(devices, &count, sizeof(existing));
    bool preserved = false;
    if (registered != UINT(-1))
        for (UINT i = 0; i < registered; ++i)
            preserved |= devices[i].usUsagePage == 1 && devices[i].usUsage == 2 && devices[i].hwndTarget == window;
    if (!preserved) return 23;
    RAWINPUTDEVICE remove{1, 2, RIDEV_REMOVE, nullptr};
    if (!RegisterRawInputDevices(&remove, 1, sizeof(remove))) return 24;
    D3DPRESENT_PARAMETERS params{};
    params.Windowed = TRUE;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;
    params.hDeviceWindow = window;
    params.BackBufferWidth = 800;
    params.BackBufferHeight = 600;
    params.BackBufferFormat = D3DFMT_X8R8G8B8;
    IDirect3DDevice9* device{};
    if (!window || FAILED(api->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                            &params, &device)))
        return 77;
    if (!TestOverlay(*device, params)) return 29;
    if (!sap_menu::UseRussian(L"auto", 0x419) || sap_menu::UseRussian(L"auto", 0x407) ||
        sap_menu::UseRussian(L"EN", 0x419) || !sap_menu::UseRussian(L"RU", 0x409)) return 25;
    sap_menu::world = "asset_hooks";
    features::Set(features::Assets,features::Missing);
    for (unsigned i=1;i<=6;++i) features::Set(static_cast<features::Id>(i),features::Blocked);
    for (unsigned i=7;i<=27;++i) features::Set(static_cast<features::Id>(i),features::Installed);
    features::UsedOnce(features::Text);
#ifdef SAP_PROFILE
    sap_menu::logging = 1;
    sprintf_s(sap_menu::filename, "SAP-20261223-204755-50320.csv");
#endif
    for (int i = 0; i < 3; ++i)
    {
        const bool inside = i == 1;
        sap_menu::open = i != 2;
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0);
        if (inside && FAILED(device->BeginScene()))
            return 1;
        sap_menu::Draw(device);
        if (inside && FAILED(device->EndScene()))
            return 2;
        IDirect3DSurface9 *target{}, *copy{};
        if (FAILED(device->GetRenderTarget(0, &target)) ||
            FAILED(device->CreateOffscreenPlainSurface(800, 600, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr)) ||
            FAILED(device->GetRenderTargetData(target, copy)))
            return 3;
        D3DLOCKED_RECT bits{};
        if (FAILED(copy->LockRect(&bits, nullptr, D3DLOCK_READONLY)))
            return 4;
        unsigned lit = 0;
        for (int y = 20; y < 580; ++y)
        {
            auto* row = reinterpret_cast<DWORD*>(static_cast<BYTE*>(bits.pBits) + y * bits.Pitch);
            for (int x = 20; x < 780; ++x)
                lit += (row[x] & 0xFF) > 100;
        }
        copy->UnlockRect();
        copy->Release();
        target->Release();
        std::printf("pass %d: %u bright pixels\n", i, lit);
        if (sap_menu::open ? lit < 100 : lit != 0)
            return 5;
        if (FAILED(device->Reset(&params)))
            return 6;
    }
    sap_menu::open = true;
    const auto mouse = [&](float x, float y, bool down) {
        sap_menu::testX = x;
        sap_menu::testY = y;
        sap_menu::testDown = down;
        sap_menu::Draw(device);
    };
#ifndef SAP_PROFILE
    mouse(506,178,true);
    mouse(506,178,false);
    if (!sap_menu::testRussian) return 26;
    mouse(547,178,true);
    mouse(547,178,false);
    if (sap_menu::testRussian) return 27;
#else
    // Header language controls must not initiate dragging.
    mouse(487,116,true);
    mouse(487,116,false);
    if (!sap_menu::testRussian) return 26;
    mouse(528,116,true);
    mouse(528,116,false);
    if (sap_menu::testRussian) return 27;
#endif
    sap_menu::testClock = 1;
    sap_menu::GameFrameShown();
    for (int i=0; i<64; ++i)
    {
        const unsigned n = 20 + (i*17 % 5) - (i==32 || i==44 ? 6 : 0);
        const auto start = sap_menu::testClock;
        for (unsigned j=1; j<=n; ++j)
        {
            sap_menu::testClock = start + 125*j/n;
            sap_menu::GameFrameShown();
        }
        if (sap_menu::testRate != 8.f*n) return 14;
    }
#ifndef SAP_PROFILE
    if (GetEnvironmentVariableW(L"SAP_TEST_RU", nullptr, 0))
    {
        mouse(506,178,true);
        mouse(506,178,false);
    }
    mouse(300,178,true);
    mouse(250,128,true);
    mouse(250,128,false);
    mouse(200,362,true);
    if (!sap_menu::toggleRequested) return 7;
    sap_menu::toggleRequested = false;
    mouse(200,362,true);
    if (sap_menu::toggleRequested) return 8;
    mouse(200,362,false);
    mouse(545,128,true);
#else
    if (sap_menu::recording.load()) return 40;
    mouse(200, 425, true);
    mouse(200, 425, false);
    if (!sap_menu::recording.load()) return 41;
    mouse(200, 425, true);
    mouse(200, 425, false);
    if (sap_menu::recording.load()) return 42;
    features::Set(features::Visible);
    mouse(380,238,true);
    mouse(380,238,false);
    if (features::Allowed(features::Visible)) return 43;
    mouse(380,238,true);
    mouse(380,238,false);
    if (!features::Allowed(features::Visible)) return 44;
    for (bool ru : {true,false})
    {
        const float button = ru ? 487.f : 528.f;
        mouse(button,116,true);
        mouse(button,116,false);
        if (sap_menu::testRussian != ru) return 28;
        for (unsigned i : {1u,2u,3u,0u})
        {
            const float x = 367.f + 87.f*i;
            mouse(x,160,true);
            mouse(x,160,false);
            if (sap_menu::testPage != i) return 15;
            for (int row = 0; row < 8; ++row)
                mouse(380, 205.f+row*33.f, false);
        }
    }
    if (GetEnvironmentVariableW(L"SAP_TEST_RU", nullptr, 0))
    {
        mouse(487,116,true);
        mouse(487,116,false);
    }
    mouse(300,110,true);
    mouse(250,60,true);
    mouse(250,60,false);
    mouse(90,118,true);
    if (!sap_menu::toggleRequested) return 7;
    sap_menu::toggleRequested = false;
    mouse(90,118,true);
    if (sap_menu::toggleRequested) return 8;
    mouse(90,118,false);
    mouse(618,66,true);
#endif
    if (sap_menu::open) return 9;
    if (GetEnvironmentVariableW(L"SAP_TEST_PREVIEW", nullptr, 0))
    {
        params.BackBufferWidth = 2560;
        params.BackBufferHeight = 1440;
        if (FAILED(device->Reset(&params))) return 10;
        sap_menu::open = true;
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF202632, 1, 0);
        mouse(0, 0, false);
        IDirect3DSurface9 *target{}, *copy{};
        if (FAILED(device->GetRenderTarget(0, &target)) ||
            FAILED(device->CreateOffscreenPlainSurface(2560, 1440, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr)) ||
            FAILED(device->GetRenderTargetData(target, copy))) return 11;
        D3DLOCKED_RECT bits{};
        if (FAILED(copy->LockRect(&bits, nullptr, D3DLOCK_READONLY))) return 12;
        FILE* raw{};
        if (fopen_s(&raw, "preview.bgra", "wb")) return 13;
        for (int y = 310; y < 1130; ++y)
            fwrite(static_cast<BYTE*>(bits.pBits) + y * bits.Pitch + 720 * 4, 4, 1120, raw);
        fclose(raw);
        copy->UnlockRect();
        copy->Release();
        target->Release();
    }
    device->Release();
    api->Release();
    DestroyWindow(window);
    return 0;
}
