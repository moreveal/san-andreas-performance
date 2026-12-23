#include "snapshot.h"

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <vector>

namespace sap_benchmark
{
namespace
{
struct SnapshotRequest
{
    wchar_t path[MAX_PATH]{};
    unsigned gameFrame{};
    bool pending{};
};

SnapshotRequest LoadRequest() noexcept
{
    SnapshotRequest request;
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_SNAPSHOT_OUTPUT", request.path, MAX_PATH);
    wchar_t number[32]{};
    const auto digits = GetEnvironmentVariableW(L"SAP_BENCHMARK_SNAPSHOT_FRAME", number,
                                               static_cast<DWORD>(std::size(number)));
    if (!length || length >= MAX_PATH - 5 || !digits || digits >= std::size(number))
        return request;
    wchar_t* end{};
    request.gameFrame = std::wcstoul(number, &end, 10);
    request.pending = *end == 0;
    return request;
}

SnapshotRequest& Request() noexcept
{
    static auto request = LoadRequest();
    return request;
}

HRESULT SaveBitmap(const D3DSURFACE_DESC& desc, const D3DLOCKED_RECT& locked, const wchar_t* path) noexcept
{
    if (!desc.Width || !desc.Height || desc.Width > 16384 || desc.Height > 16384 ||
        locked.Pitch < static_cast<int>(desc.Width * 4))
        return E_INVALIDARG;
    const auto size = desc.Width * desc.Height * 4;
    BITMAPFILEHEADER fileHeader{};
    BITMAPINFOHEADER infoHeader{};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfOffBits = sizeof(fileHeader) + sizeof(infoHeader);
    fileHeader.bfSize = fileHeader.bfOffBits + size;
    infoHeader.biSize = sizeof(infoHeader);
    infoHeader.biWidth = static_cast<LONG>(desc.Width);
    infoHeader.biHeight = -static_cast<LONG>(desc.Height);
    infoHeader.biPlanes = 1;
    infoHeader.biBitCount = 32;
    infoHeader.biSizeImage = size;
    std::vector<std::uint32_t> row;
    try { row.resize(desc.Width); }
    catch (...) { return E_OUTOFMEMORY; }
    wchar_t temporary[MAX_PATH]{};
    if (swprintf_s(temporary, L"%ls.tmp", path) < 0)
        return E_INVALIDARG;
    FILE* file{};
    if (_wfopen_s(&file, temporary, L"wbx"))
        return E_FAIL;
    bool written = std::fwrite(&fileHeader, sizeof(fileHeader), 1, file) == 1 &&
                   std::fwrite(&infoHeader, sizeof(infoHeader), 1, file) == 1;
    for (unsigned y = 0; written && y < desc.Height; ++y)
    {
        const auto* pixels = reinterpret_cast<const std::uint32_t*>(
            static_cast<const unsigned char*>(locked.pBits) + y * locked.Pitch);
        for (unsigned x = 0; x < desc.Width; ++x)
            row[x] = pixels[x] | 0xFF000000u;
        written = std::fwrite(row.data(), sizeof(row[0]), row.size(), file) == row.size();
    }
    if (std::fclose(file) != 0 || !written)
        return E_FAIL;
    return MoveFileExW(temporary, path, MOVEFILE_WRITE_THROUGH) ? D3D_OK : HRESULT_FROM_WIN32(GetLastError());
}
}

HRESULT WriteBackBuffer(IDirect3DDevice9& device, const wchar_t* path) noexcept
{
    IDirect3DSurface9* source{};
    IDirect3DSurface9* resolved{};
    IDirect3DSurface9* copy{};
    D3DSURFACE_DESC desc{};
    auto result = device.GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &source);
    if (SUCCEEDED(result))
        result = source->GetDesc(&desc);
    if (SUCCEEDED(result) && (desc.MultiSampleType != D3DMULTISAMPLE_NONE ||
        (desc.Format != D3DFMT_X8R8G8B8 && desc.Format != D3DFMT_A8R8G8B8)))
    {
        result = device.CreateRenderTarget(desc.Width, desc.Height, D3DFMT_X8R8G8B8,
                                           D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, nullptr);
        if (SUCCEEDED(result))
            result = device.StretchRect(source, nullptr, resolved, nullptr, D3DTEXF_NONE);
        if (SUCCEEDED(result))
            result = resolved->GetDesc(&desc);
    }
    if (SUCCEEDED(result))
        result = device.CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM,
                                                    &copy, nullptr);
    if (SUCCEEDED(result))
        result = device.GetRenderTargetData(resolved ? resolved : source, copy);
    if (SUCCEEDED(result))
    {
        D3DLOCKED_RECT locked{};
        result = copy->LockRect(&locked, nullptr, D3DLOCK_READONLY);
        if (SUCCEEDED(result))
        {
            result = SaveBitmap(desc, locked, path);
            copy->UnlockRect();
        }
    }
    if (copy)
        copy->Release();
    if (resolved)
        resolved->Release();
    if (source)
        source->Release();
    return result;
}

bool WantsSnapshot(unsigned gameFrame) noexcept
{
    const auto& request = Request();
    return request.pending && request.gameFrame == gameFrame;
}

void CaptureSnapshot(IDirect3DDevice9* device) noexcept
{
    auto& request = Request();
    request.pending = false;
    const auto result = device ? WriteBackBuffer(*device, request.path) : E_POINTER;
    wchar_t report[MAX_PATH]{};
    if (swprintf_s(report, L"%ls.json", request.path) < 0)
        return;
    FILE* file{};
    if (!_wfopen_s(&file, report, L"wx"))
    {
        std::fprintf(file, "{\"kind\":\"validation_snapshot\",\"game_frame\":%u,\"success\":%s,"
                           "\"hresult\":\"0x%08lX\",\"replay_validated\":false}\n", request.gameFrame,
                     SUCCEEDED(result) ? "true" : "false", static_cast<unsigned long>(result));
        std::fclose(file);
    }
}
}
