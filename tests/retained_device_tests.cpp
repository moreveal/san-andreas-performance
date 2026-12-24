#include "world_packets/instancing.h"
#include "world_packets/device_route.h"
#include <array>
#include <cstdio>
#include <cstdlib>

#define REQUIRE(x) do { if (!(x)) { std::printf("failed line %d\n", __LINE__); std::exit(1); } } while (0)
#define OK(x) REQUIRE(SUCCEEDED(x))

struct Vertex { float x,y,z; DWORD slot,color; float u,v; };
constexpr DWORD fvf = D3DFVF_XYZB1 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_DIFFUSE | D3DFVF_TEX1;
constexpr unsigned side = 128;
using Image = std::array<DWORD,side*side>;

enum class Route { Native, Palette, Instanced };

Image Render(IDirect3DDevice9& d, Route route, bool lit)
{
    const Vertex vertices[]{
        {-.2f,-.3f,.5f,0,0xfffc8556,0,0}, {0,.3f,.5f,0,0xfffc8556,0,0}, {.2f,-.3f,.5f,0,0xfffc8556,0,0},
        {-.2f,-.3f,.5f,1,0xfffc8556,0,0}, {0,.3f,.5f,1,0xfffc8556,0,0}, {.2f,-.3f,.5f,1,0xfffc8556,0,0}};
    const WORD indices[]{0,1,2,3,4,5};
    IDirect3DVertexBuffer9* vb{};
    IDirect3DIndexBuffer9* ib{};
    OK(d.CreateVertexBuffer(sizeof(vertices),D3DUSAGE_WRITEONLY,fvf,D3DPOOL_MANAGED,&vb,nullptr));
    OK(d.CreateIndexBuffer(sizeof(indices),D3DUSAGE_WRITEONLY,D3DFMT_INDEX16,D3DPOOL_MANAGED,&ib,nullptr));
    void* data{};
    OK(vb->Lock(0,0,&data,0));
    std::memcpy(data,vertices,sizeof(vertices));
    OK(vb->Unlock());
    OK(ib->Lock(0,0,&data,0));
    std::memcpy(data,indices,sizeof(indices));
    OK(ib->Unlock());
    retained::Instances batch;
    REQUIRE(!batch.Upload(d,{0,8}));
    REQUIRE(batch.Upload(d,{1,0,1}));
    OK(d.SetStreamSource(0,vb,0,sizeof(Vertex)));
    OK(d.SetIndices(ib));
    OK(d.SetFVF(fvf));
    OK(d.SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    OK(d.SetRenderState(D3DRS_LIGHTING,lit));
    OK(d.SetRenderState(D3DRS_AMBIENT,0xffeeeeee));
    OK(d.SetRenderState(D3DRS_AMBIENTMATERIALSOURCE,D3DMCS_COLOR1));
    OK(d.SetRenderState(D3DRS_FOGENABLE,lit));
    OK(d.SetRenderState(D3DRS_FOGTABLEMODE,D3DFOG_LINEAR));
    OK(d.SetRenderState(D3DRS_VERTEXBLEND,D3DVBF_0WEIGHTS));
    OK(d.SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE,TRUE));
    D3DMATRIX m{};
    m._11=m._22=m._33=m._44=1;
    m._41=-.5f;
    OK(d.SetTransform(D3DTS_WORLD,&m));
    m._41=.5f;
    OK(d.SetTransform(D3DTS_WORLDMATRIX(1),&m));
    OK(d.Clear(0,nullptr,D3DCLEAR_TARGET,0xff000000,1,0));
    OK(d.BeginScene());
    if (route == Route::Native)
    {
        static const D3DVERTEXELEMENT9 elements[]{
            {0,0,D3DDECLTYPE_FLOAT3,0,D3DDECLUSAGE_POSITION,0},
            {0,16,D3DDECLTYPE_D3DCOLOR,0,D3DDECLUSAGE_COLOR,0},
            {0,20,D3DDECLTYPE_FLOAT2,0,D3DDECLUSAGE_TEXCOORD,0}, D3DDECL_END()
        };
        IDirect3DVertexDeclaration9* layout{};
        OK(d.CreateVertexDeclaration(elements,&layout));
        OK(d.SetVertexDeclaration(layout));
        OK(d.SetRenderState(D3DRS_VERTEXBLEND,D3DVBF_DISABLE));
        OK(d.SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE,FALSE));
        OK(d.DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,3,0,1));
        OK(d.SetTransform(D3DTS_WORLD,&m));
        OK(d.DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,3,0,1));
        OK(d.SetFVF(fvf));
        layout->Release();
    }
    else if (route == Route::Instanced)
    {
        REQUIRE(batch.Draw(d,2,2,0,3,0,1,fvf)==S_FALSE);
        REQUIRE(batch.Draw(d,1,2,0,3,0,1,fvf)==S_OK);
    }
    else OK(d.DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,0,6,0,2));
    OK(d.EndScene());
    UINT freq{},offset{},stride{};
    DWORD format{};
    IDirect3DVertexBuffer9* other{};
    OK(d.GetStreamSourceFreq(0,&freq)); REQUIRE(freq==1);
    OK(d.GetStreamSourceFreq(1,&freq)); REQUIRE(freq==1);
    OK(d.GetStreamSource(1,&other,&offset,&stride)); REQUIRE(!other);
    OK(d.GetFVF(&format)); REQUIRE(format==fvf);
    IDirect3DSurface9 *target{},*copy{};
    OK(d.GetRenderTarget(0,&target));
    OK(d.CreateOffscreenPlainSurface(side,side,D3DFMT_X8R8G8B8,D3DPOOL_SYSTEMMEM,&copy,nullptr));
    OK(d.GetRenderTargetData(target,copy));
    D3DLOCKED_RECT pixels{};
    OK(copy->LockRect(&pixels,nullptr,D3DLOCK_READONLY));
    Image out{};
    for (unsigned y=0;y<side;++y)
        std::memcpy(out.data()+y*side,static_cast<BYTE*>(pixels.pBits)+y*pixels.Pitch,side*4);
    OK(copy->UnlockRect());
    copy->Release();
    target->Release();
    OK(d.SetStreamSource(0,nullptr,0,0));
    OK(d.SetIndices(nullptr));
    ib->Release();
    vb->Release();
    return out;
}

int main()
{
    auto* api=Direct3DCreate9(D3D_SDK_VERSION);
    if(!api) return 77;
    HWND window=CreateWindowW(L"STATIC",L"SAP",WS_POPUP,0,0,side,side,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    D3DPRESENT_PARAMETERS params{};
    params.Windowed=TRUE;
    params.SwapEffect=D3DSWAPEFFECT_DISCARD;
    params.hDeviceWindow=window;
    params.BackBufferWidth=params.BackBufferHeight=side;
    params.BackBufferFormat=D3DFMT_X8R8G8B8;
    IDirect3DDevice9* device{};
    if(!window || FAILED(api->CreateDevice(0,D3DDEVTYPE_HAL,window,D3DCREATE_HARDWARE_VERTEXPROCESSING,
                                            &params,&device)))
    {
        if (window) DestroyWindow(window);
        api->Release();
        return 77;
    }
    world_packets::device_route::Regions regions;
    D3DCAPS9 caps{};
    REQUIRE(world_packets::device_route::SupportsReplayDevice(device, regions, caps));
    auto** slots = world_packets::device_route::Methods(device);
    void* copied[world_packets::device_route::kDeviceMethods]{};
    for (unsigned i = 0; i < world_packets::device_route::kDeviceMethods; ++i)
        copied[i] = slots[i];
    struct ObservedSlot { unsigned index; };
    const ObservedSlot commands[]{{37}, {82}};
    std::array<void*, world_packets::device_route::kDeviceMethods> original{};
    for (auto command : commands)
        original[command.index] = copied[command.index];
    REQUIRE(world_packets::device_route::OriginalDispatch(copied, commands, original));
    auto** page = static_cast<void**>(VirtualAlloc(nullptr, sizeof(copied), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    REQUIRE(page);
    for (auto command : commands)
        page[command.index] = original[command.index];
    DWORD protection{};
    REQUIRE(VirtualProtect(page, sizeof(copied), PAGE_READONLY, &protection));
    REQUIRE(!world_packets::device_route::OriginalDispatch(page, commands, original));
    REQUIRE(VirtualFree(page, 0, MEM_RELEASE));
    copied[37] = reinterpret_cast<void*>(&Render);
    REQUIRE(!world_packets::device_route::OriginalDispatch(copied, commands, original));
    REQUIRE(copied[37] == reinterpret_cast<void*>(&Render));
    copied[6] = nullptr; // GetDirect3D is not a replay dependency.
    copied[7] = reinterpret_cast<void*>(&Render); // Check code location only, never invoke this slot.
    REQUIRE(world_packets::device_route::ReplayGettersValid(copied, regions));
    copied[58] = nullptr;
    REQUIRE(!world_packets::device_route::ReplayGettersValid(copied, regions));
    for (bool lit : {false,true})
    {
        const auto control=Render(*device,Route::Native,lit);
        const auto palette=Render(*device,Route::Palette,lit);
        const auto actual=Render(*device,Route::Instanced,lit);
        REQUIRE((control[64*side+32]&0xffffff) && (control[64*side+96]&0xffffff));
        REQUIRE(control==palette);
        REQUIRE(control==actual);
        OK(device->Reset(&params));
    }
    device->Release();
    api->Release();
    DestroyWindow(window);
    std::puts("D3D9 two instances: identical pixels, restored streams, two resets");
}
