#include "samp_inputs.h"
#include "samp_input_contract.h"
#include "world_packets/device_route.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <vector>

namespace sap_benchmark
{
namespace
{
// R3 CObjectPool call contracts verified against the target installation.
// The published SAMP-API describes these two method signatures.
using namespace samp_r3;

enum class Kind : unsigned { Frame = 1, Create, Delete };
enum class Stop : unsigned { Complete, UnsupportedClient, HookFailed, Capacity, ThreadChanged, PoolChanged };
constexpr unsigned limit = 500000;

#pragma pack(push, 1)
struct InputEvent
{
    long long tick{};
    unsigned kind{}, gameFrame{}, depth{};
    float timeStep{};
    unsigned objectId{};
    int model{};
    Vector position{}, rotation{};
    float drawDistance{};
    int nativeResult{-1}; // Validation reference, never an input to replay.
};
struct InputHeader
{
    char magic[8] = {'S','A','P','I','N','P','U','T'};
    unsigned version = 1;
    unsigned eventSize = sizeof(InputEvent);
    unsigned count{};
    unsigned stop{};
    unsigned emptyPoolVerified{};
    long long frequency{};
};
#pragma pack(pop)
static_assert(sizeof(InputEvent) == 64);
static_assert(sizeof(InputHeader) == 36);

long long Counter() noexcept
{
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    return tick.QuadPart;
}

bool Matches(HMODULE module, unsigned rva, unsigned size, unsigned long long expected,
             std::initializer_list<unsigned> relocations = {}) noexcept
{
    const auto* address = reinterpret_cast<const unsigned char*>(module) + rva;
    std::array<unsigned char, 0x20D> bytes{};
    if (size > bytes.size() || world_packets::device_route::Region(address, size, true) != module)
        return false;
    std::memcpy(bytes.data(), address, size);
    // The verified R3 image has base relocations in Create/Delete. Recover
    // their original values, preserving validation of every other byte.
    const auto delta = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(module)) - 0x10000000u;
    for (const auto offset : relocations)
    {
        if (offset > size - sizeof(unsigned))
            return false;
        unsigned value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        value -= delta;
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }
    unsigned long long hash = 14695981039346656037ull;
    for (unsigned i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash == expected;
}

class Recorder
{
public:
    void Frame(unsigned gameFrame, float timeStep) noexcept;
    unsigned BeginObject(void* pool, InputEvent& event) noexcept;
    void EndObject(unsigned index, BOOL result) noexcept;

private:
    void Initialize() noexcept;
    void Finish(Stop reason) noexcept;
    void Append(const InputEvent& event) noexcept;
    bool CheckPool(void* pool) noexcept;

    wchar_t output_[MAX_PATH]{};
    std::vector<InputEvent> events_;
    DWORD owner_{};
    unsigned gameFrame_{}, depth_{};
    float timeStep_{};
    unsigned seconds_{600};
    long long frequency_{}, origin_{};
    void* pool_{};
    bool attempted_{}, emptyPoolVerified_{};
    std::atomic<bool> done_{};
    std::atomic<bool> wrongThread_{};
};

Recorder recorder;

BOOL CreateObject(const CreateHook& hook, void* pool, unsigned short id, int model,
                  Vector position, Vector rotation, float distance) noexcept
{
    InputEvent event;
    event.kind = static_cast<unsigned>(Kind::Create);
    event.objectId = id;
    event.model = model;
    event.position = position;
    event.rotation = rotation;
    event.drawDistance = distance;
    const auto index = recorder.BeginObject(pool, event);
    const auto result = hook.get_trampoline()(pool, id, model, position, rotation, distance);
    recorder.EndObject(index, result);
    return result;
}

BOOL DeleteObject(const DeleteHook& hook, void* pool, unsigned short id) noexcept
{
    InputEvent event;
    event.kind = static_cast<unsigned>(Kind::Delete);
    event.objectId = id;
    const auto index = recorder.BeginObject(pool, event);
    const auto result = hook.get_trampoline()(pool, id);
    recorder.EndObject(index, result);
    return result;
}

void Recorder::Initialize() noexcept
{
    const auto length = GetEnvironmentVariableW(L"SAP_BENCHMARK_SAMP_INPUTS", output_,
                                                static_cast<DWORD>(std::size(output_)));
    if (!length || length >= std::size(output_) - 5)
    {
        done_ = true;
        return;
    }
    const auto client = GetModuleHandleW(L"samp.dll");
    if (!client)
        return;
    attempted_ = true;
    owner_ = GetCurrentThreadId();
    LARGE_INTEGER value{};
    if (!QueryPerformanceFrequency(&value) || value.QuadPart <= 0)
    {
        done_ = true;
        return;
    }
    frequency_ = value.QuadPart;
    wchar_t duration[16]{};
    const auto durationLength = GetEnvironmentVariableW(L"SAP_BENCHMARK_SECONDS", duration,
                                                        static_cast<DWORD>(std::size(duration)));
    if (durationLength && durationLength < std::size(duration))
    {
        wchar_t* end{};
        const auto seconds = std::wcstoul(duration, &end, 10);
        if (!*end && seconds >= 1 && seconds <= 600)
            seconds_ = seconds;
    }
    constexpr unsigned createRva = 0x12580, deleteRva = 0x12500;
    if (!Matches(client, 0x12880, 0x20D, 0x6F1ED3A98FC6AB20ull) ||
        !Matches(client, createRva, 0x100, 0x8BD1C9598C50564Dull, {0x34, 0x48, 0x54, 0x64, 0x78, 0xC4}) ||
        !Matches(client, deleteRva, 0x80, 0x4447D3F196CF0532ull, {0x27}))
    {
        Finish(Stop::UnsupportedClient);
        return;
    }
    try
    {
        events_.reserve(limit);
        const auto base = reinterpret_cast<std::uintptr_t>(client);
        auto create = std::make_unique<CreateHook>(base + createRva, &CreateObject, false);
        auto remove = std::make_unique<DeleteHook>(base + deleteRva, &DeleteObject, false);
        if (!create->install() || !remove->install())
        {
            Finish(Stop::HookFailed);
            return;
        }
        create.release();
        remove.release();
    }
    catch (...)
    {
        Finish(Stop::HookFailed);
        return;
    }
    origin_ = Counter();
}

bool Recorder::CheckPool(void* pool) noexcept
{
    if (pool_)
        return pool_ == pool;
    pool_ = pool;
    // At the first call, verify that recording started before object creation.
    // R3 stores the occupied flags immediately after the largest ID.
    std::array<int, 1000> occupied{};
    SIZE_T size{};
    if (pool && ReadProcessMemory(GetCurrentProcess(), static_cast<unsigned char*>(pool) + sizeof(int),
                                  occupied.data(), sizeof(occupied), &size) && size == sizeof(occupied))
    {
        emptyPoolVerified_ = true;
        for (const auto flag : occupied)
            emptyPoolVerified_ &= flag == 0;
    }
    return pool != nullptr;
}

unsigned Recorder::BeginObject(void* pool, InputEvent& event) noexcept
{
    if (done_.load(std::memory_order_relaxed))
        return limit;
    if (GetCurrentThreadId() != owner_)
    {
        wrongThread_.store(true, std::memory_order_relaxed);
        return limit;
    }
    if (!CheckPool(pool))
    {
        Finish(Stop::PoolChanged);
        return limit;
    }
    event.tick = Counter() - origin_;
    event.gameFrame = gameFrame_;
    event.depth = depth_;
    event.timeStep = timeStep_;
    // Store the input before calling the native client method.
    const auto index = static_cast<unsigned>(events_.size());
    Append(event);
    if (done_.load(std::memory_order_relaxed))
        return limit;
    ++depth_;
    return index;
}

void Recorder::EndObject(unsigned index, BOOL result) noexcept
{
    if (index < events_.size())
    {
        --depth_;
        if (!done_.load(std::memory_order_relaxed))
            events_[index].nativeResult = result != FALSE;
    }
}

void Recorder::Append(const InputEvent& event) noexcept
{
    if (events_.size() == limit)
    {
        Finish(Stop::Capacity);
        return;
    }
    events_.push_back(event);
}

void Recorder::Frame(unsigned gameFrame, float timeStep) noexcept
{
    if (done_.load(std::memory_order_relaxed))
        return;
    if (!attempted_)
        Initialize();
    if (!attempted_ || done_.load(std::memory_order_relaxed))
        return;
    if (wrongThread_.load(std::memory_order_relaxed))
    {
        Finish(Stop::ThreadChanged);
        return;
    }
    gameFrame_ = gameFrame;
    timeStep_ = timeStep;
    InputEvent event;
    event.kind = static_cast<unsigned>(Kind::Frame);
    event.tick = Counter() - origin_;
    event.gameFrame = gameFrame;
    event.timeStep = timeStep;
    Append(event);
    if (!done_.load(std::memory_order_relaxed) && event.tick >= frequency_ * seconds_)
        Finish(Stop::Complete);
}

void Recorder::Finish(Stop reason) noexcept
{
    done_.store(true, std::memory_order_relaxed);
    InputHeader header;
    header.count = static_cast<unsigned>(events_.size());
    header.stop = static_cast<unsigned>(reason);
    header.emptyPoolVerified = emptyPoolVerified_;
    header.frequency = frequency_;
    wchar_t temporary[MAX_PATH]{};
    if (swprintf_s(temporary, L"%ls.tmp", output_) < 0)
        return;
    FILE* file{};
    if (_wfopen_s(&file, temporary, L"wbx"))
        return;
    const bool written = std::fwrite(&header, sizeof(header), 1, file) == 1 &&
        std::fwrite(events_.data(), sizeof(InputEvent), events_.size(), file) == events_.size();
    if (std::fclose(file) == 0 && written)
        MoveFileExW(temporary, output_, MOVEFILE_WRITE_THROUGH);
}
}

void CaptureGameInputs(unsigned gameFrame, float timeStep) noexcept
{
    recorder.Frame(gameFrame, timeStep);
}
}
