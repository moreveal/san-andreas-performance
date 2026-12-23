#include "checkpoints.h"
#include "world_packets/device_route.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace sap_benchmark
{
namespace
{
// Existing game clock fields from native_tape.cpp and render-list counts
// shared by ServiceFrame, profile.cpp and world_layer.cpp.
constexpr std::uintptr_t kFrameCounter = 0xB7CB4C;
constexpr std::uintptr_t kTimeStep = 0xB7CB5C;
constexpr std::uintptr_t kGameMilliseconds = kFrameCounter + 56;
constexpr std::uintptr_t kVisibleCount = 0xB76844;
constexpr std::uintptr_t kLodCount = 0xB76840;
constexpr unsigned kMaxRecords = 1000000;

#pragma pack(push, 1)
struct Checkpoint
{
    std::uint32_t gameFrame, gameMilliseconds, nearby, lods;
    float timeStep;
};

struct Header
{
    char magic[8] = {'S', 'A', 'P', 'C', 'H', 'K', 'P', '1'};
    std::uint32_t version = 1;
    std::uint32_t recordSize = sizeof(Checkpoint);
    std::uint32_t count = 0;
    std::uint32_t completion = 1; // 0 is a published complete capture.
};
#pragma pack(pop)

static_assert(sizeof(Checkpoint) == 20);
static_assert(sizeof(Header) == 24);

FILE* file{};
Header header;
wchar_t destination[MAX_PATH]{}, partial[MAX_PATH]{};
std::array<char, 128 * 1024> buffer{};
DWORD owner{};
bool attempted{}, closed{}, published{};

bool AbsolutePath(const wchar_t* path) noexcept
{
    return ((path[0] >= L'A' && path[0] <= L'Z') ||
            (path[0] >= L'a' && path[0] <= L'z')) &&
           path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

bool GameRegion(std::uintptr_t address, std::size_t bytes) noexcept
{
    return world_packets::device_route::Region(reinterpret_cast<const void*>(address), bytes) ==
           GetModuleHandleW(nullptr);
}

bool Initialize() noexcept
{
    attempted = true;
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_CHECKPOINTS", destination, MAX_PATH);
    if (!length || length >= MAX_PATH - 5 || !AbsolutePath(destination) ||
        GetFileAttributesW(destination) != INVALID_FILE_ATTRIBUTES ||
        swprintf_s(partial, L"%ls.part", destination) < 0)
        return false;

    if (!GameRegion(kFrameCounter, sizeof(std::uint32_t)) ||
        !GameRegion(kTimeStep, sizeof(float)) ||
        !GameRegion(kGameMilliseconds, sizeof(std::uint32_t)) ||
        !GameRegion(kLodCount, 2 * sizeof(int)))
        return false;

    if (_wfopen_s(&file, partial, L"wbx"))
        return false;
    owner = GetCurrentThreadId();
    if (std::setvbuf(file, buffer.data(), _IOFBF, buffer.size()) ||
        std::fwrite(&header, sizeof(header), 1, file) != 1)
    {
        std::fclose(file);
        file = nullptr;
        return false;
    }
    return true;
}

template <class T>
T Read(std::uintptr_t address) noexcept
{
    return *reinterpret_cast<const T*>(address);
}

void Abort() noexcept
{
    closed = true;
    if (file)
    {
        std::fclose(file);
        file = nullptr;
    }
}
} // namespace

void CaptureCheckpoint() noexcept
{
    if (!attempted && !Initialize())
        return;
    if (!file || closed || owner != GetCurrentThreadId())
        return;

    const auto nearby = Read<int>(kVisibleCount);
    const auto lods = Read<int>(kLodCount);
    const auto step = Read<float>(kTimeStep);
    if (header.count == kMaxRecords || nearby < 0 || nearby > 65535 ||
        lods < 0 || lods > 65535 || !std::isfinite(step))
    {
        Abort();
        return;
    }

    const Checkpoint checkpoint{Read<std::uint32_t>(kFrameCounter),
                                Read<std::uint32_t>(kGameMilliseconds),
                                static_cast<std::uint32_t>(nearby),
                                static_cast<std::uint32_t>(lods), step};
    if (std::fwrite(&checkpoint, sizeof(checkpoint), 1, file) != 1)
        Abort();
    else
        ++header.count;
}

bool FinishCheckpoints() noexcept
{
    if (closed)
        return published;
    if (!file || owner != GetCurrentThreadId())
        return false;
    if (!header.count)
    {
        Abort();
        return false;
    }
    closed = true;
    header.completion = 0;
    const bool saved = std::fseek(file, 0, SEEK_SET) == 0 &&
                       std::fwrite(&header, sizeof(header), 1, file) == 1;
    const bool closedFile = std::fclose(file) == 0;
    file = nullptr;
    published = saved && closedFile && MoveFileExW(partial, destination, MOVEFILE_WRITE_THROUGH);
    return published;
}
}
