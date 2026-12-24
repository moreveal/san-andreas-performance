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
    std::array<DWORD, samplerCount> sampler{};
    std::array<DWORD, softRenderCount> render{};
};
