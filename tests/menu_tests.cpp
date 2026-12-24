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
    mouse(0,0,false);
    const auto panelMouse = [&](float x, float y, bool down) {
        mouse(sap_menu::testLeft+x*sap_menu::testScale,sap_menu::testTop+y*sap_menu::testScale,down);
    };
    const auto click = [&](float x, float y) {
        panelMouse(x,y,true);
        panelMouse(x,y,false);
    };
    click(321,20);
    if (!sap_menu::testRussian) return 26;
    click(359,20);
    if (sap_menu::testRussian) return 27;
    sap_menu::testClock = 1;
    sap_menu::GameFrameShown();
    for (int i=0; i<900; ++i)
    {
        sap_menu::testClock += i%160<120 ? 5 : 10;
        sap_menu::GameFrameShown();
        if (i%160==119 && sap_menu::testRate!=200) return 14;
        if (i%160==120 && sap_menu::testRate>=200) return 16;
        if (i%160==159 && sap_menu::testRate!=100) return 17;
    }
#ifdef SAP_PROFILE
    if (sap_menu::recording.load()) return 40;
    click(60,166);
    if (!sap_menu::recording.load()) return 41;
    click(60,166);
    if (sap_menu::recording.load()) return 42;
    click(370,166);
    wchar_t directory[MAX_PATH]{}, temp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, directory) || !GetTempFileNameW(directory, L"SAP", 0, temp)) return 45;
    sap_menu::TestLaunch(temp);
    click(395,514);
    if (sap_menu::recording.load()) return 46;
    sap_menu::TestLaunch(temp);
    if (!sap_menu::recording.exchange(false)) return 47;
    sap_menu::TestLaunch(temp);
    if (sap_menu::recording.load()) return 48;
    sap_menu::TestLaunch(L"");
    DeleteFileW(temp);
    features::Set(features::Visible);
    click(120,270);
    if (features::Allowed(features::Visible)) return 43;
    click(120,270);
    if (!features::Allowed(features::Visible)) return 44;
    for (bool ru : {true,false})
    {
        click(ru?321.f:359.f,20);
        if (sap_menu::testRussian != ru) return 28;
        for (unsigned i : {1u,2u,3u,0u})
        {
            click(66.f+100*i,210);
            if (sap_menu::testPage != i) return 15;
            for (int row = 0; row < 8; ++row)
                panelMouse(120,244.f+row*27.f,false);
        }
    }
#endif
    if (GetEnvironmentVariableW(L"SAP_TEST_RU", nullptr, 0)) click(321,20);
    const auto left = sap_menu::testLeft;
    panelMouse(100,20,true);
    panelMouse(70,20,true);
    panelMouse(100,20,false);
    if (sap_menu::testLeft>=left) return 18;
    panelMouse(110,126,true);
    if (!sap_menu::toggleRequested) return 7;
    sap_menu::toggleRequested = false;
    panelMouse(110,126,true);
    if (sap_menu::toggleRequested) return 8;
    panelMouse(110,126,false);
    panelMouse(409,20,true);
    if (sap_menu::open) return 9;
    if (GetEnvironmentVariableW(L"SAP_TEST_PREVIEW", nullptr, 0))
    {
        params.BackBufferWidth = 2560;
        params.BackBufferHeight = 1440;
        if (FAILED(device->Reset(&params))) return 10;
        sap_menu::open = true;
        // Render a known pair so preview captures exercise the percentage layout.
        auto& comparison = sap_menu::probe;
        comparison.Advance(0, 0, {});
        for (unsigned i = 1; i <= 21; ++i)
            comparison.Advance(comparison.Native() ? 6.25 : 5., i*5, {});
        if (!comparison.result.valid || comparison.result.percent != 25) return 49;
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
