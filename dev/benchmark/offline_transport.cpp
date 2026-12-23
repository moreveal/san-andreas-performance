#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include "offline_transport.h"
#include "world_packets/device_route.h"

#include <kthook/kthook.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <tuple>
#include <vector>

namespace sap_benchmark
{
namespace
{
struct InstalledSite
{
    const void* address{};
    std::array<unsigned char, 5> bytes{};
};
std::array<InstalledSite, 6> sites{};
unsigned installedCount{};
std::atomic<unsigned> blocked{};
bool guarded{};

template<class Table, class Query>
bool NoOwnedConnection(Query query) noexcept
{
    DWORD size{};
    if (query(nullptr, &size) != ERROR_INSUFFICIENT_BUFFER || size < sizeof(DWORD))
        return false;
    try
    {
        std::vector<unsigned char> buffer(size);
        for (unsigned attempt = 0; attempt < 2; ++attempt)
        {
            const auto code = query(buffer.data(), &size);
            if (code == NO_ERROR)
            {
                const auto* table = reinterpret_cast<const Table*>(buffer.data());
                const auto owner = GetCurrentProcessId();
                for (DWORD i = 0; i < table->dwNumEntries; ++i)
                    if (table->table[i].dwOwningPid == owner &&
                        (table->table[i].dwState == MIB_TCP_STATE_ESTAB ||
                         table->table[i].dwState == MIB_TCP_STATE_SYN_SENT ||
                         table->table[i].dwState == MIB_TCP_STATE_SYN_RCVD))
                        return false;
                return true;
            }
            if (code != ERROR_INSUFFICIENT_BUFFER)
                return false;
            buffer.resize(size);
        }
    }
    catch (...) {}
    return false;
}

bool ReplayFixture() noexcept
{
    wchar_t game[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, game, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return false;
    auto* leaf = std::wcsrchr(game, static_cast<wchar_t>(92));
    if (!leaf || _wcsicmp(leaf + 1, L"gta_sa.exe"))
        return false;
    ++leaf;
    if (wcscpy_s(leaf, static_cast<std::size_t>(game + MAX_PATH - leaf), L".sapbench-fixture.json"))
        return false;
    FILE* file{};
    if (_wfopen_s(&file, game, L"rb"))
        return false;
    char marker[4096]{};
    const auto count = std::fread(marker, 1, sizeof(marker) - 1, file);
    std::fclose(file);
    return count && std::strstr(marker, "\"kind\": \"session_replay_fixture\"") != nullptr;
}

bool ReplayCommand() noexcept
{
    // The launcher builds the quoted executable and one of these two exact
    // argument lists. The normal-client route has a fixed dummy loopback
    // endpoint; the transport below denies even that connection. A captured
    // hostname, arbitrary endpoint or user credentials can never enter here.
    const auto* command = GetCommandLineW();
    if (!command || command[0] != L'"')
        return false;
    const auto* end = std::wcschr(command + 1, L'"');
    if (!end)
        return false;
    wchar_t local[4]{};
    const auto size = GetEnvironmentVariableW(L"SAP_BENCHMARK_LOCAL_WORLD", local, 4);
    if (!size)
        return std::wcscmp(end + 1, L" -loadsamp -d") == 0;
    return size == 1 && local[0] == L'1' &&
           std::wcscmp(end + 1, L" -loadsamp -c -h 127.0.0.1 -p 1 -n SAPBenchLocal") == 0;
}

template<class Function, class Result>
auto Deny(HMODULE module, const char* name, Result result)
{
    using Hook = kthook::kthook_simple<Function>;
    const auto address = reinterpret_cast<std::uintptr_t>(GetProcAddress(module, name));
    if (!address || world_packets::device_route::Region(reinterpret_cast<void*>(address), 5, true) != module)
        return std::unique_ptr<Hook>{};
    const auto* code = reinterpret_cast<const unsigned char*>(address);
    // Leave any existing foreign detour untouched. A failed guard makes
    // this development replay ineligible rather than opening a connection.
    if (code[0] == 0xE9)
    {
        std::int32_t displacement{};
        std::memcpy(&displacement, code + 1, sizeof(displacement));
        if (world_packets::device_route::Region(reinterpret_cast<void*>(address + 5 + displacement), 1, true) != module)
            return std::unique_ptr<Hook>{};
    }
    return std::make_unique<Hook>(address, [result](const auto&, auto&&...) -> Result {
        blocked.fetch_add(1, std::memory_order_relaxed);
        WSASetLastError(WSAENETDOWN);
        return result;
    }, false);
}

template<class Tuple>
bool Arm(Tuple& hooks)
{
    return std::apply([](auto&... hook) { return ((hook && hook->install()) && ...); }, hooks);
}

template<class Tuple>
void Keep(Tuple& hooks, const std::array<const char*, 6>& names, HMODULE module)
{
    for (const auto* name : names)
    {
        auto& site = sites[installedCount++];
        site.address = reinterpret_cast<const void*>(GetProcAddress(module, name));
        std::memcpy(site.bytes.data(), site.address, site.bytes.size());
    }
    std::apply([](auto&... hook) { (hook.release(), ...); }, hooks);
}
}

bool PrepareOfflineTransport() noexcept
{
    wchar_t requested[4]{};
    if (!GetEnvironmentVariableW(L"SAP_BENCHMARK_TRUSTED_OFFLINE", requested, static_cast<DWORD>(std::size(requested))))
        return true;
    if (std::wcscmp(requested, L"1") || !ReplayFixture() || !ReplayCommand() || !OfflineEndpointsAbsent())
        return false;
    const auto module = GetModuleHandleW(L"ws2_32.dll");
    if (!module)
        return false;
    // Let local client/transport objects initialize normally. Creating or
    // binding a socket is not a server connection; all standard outbound
    // connect and send operations in this development process are denied.
    constexpr std::array<const char*, 6> names{
        "connect", "WSAConnect", "send", "sendto", "WSASend", "WSASendTo"
    };
    try
    {
        auto hooks = std::make_tuple(
            Deny<decltype(&::connect)>(module, names[0], static_cast<int>(SOCKET_ERROR)),
            Deny<decltype(&::WSAConnect)>(module, names[1], static_cast<int>(SOCKET_ERROR)),
            Deny<decltype(&::send)>(module, names[2], static_cast<int>(SOCKET_ERROR)),
            Deny<decltype(&::sendto)>(module, names[3], static_cast<int>(SOCKET_ERROR)),
            Deny<decltype(&::WSASend)>(module, names[4], static_cast<int>(SOCKET_ERROR)),
            Deny<decltype(&::WSASendTo)>(module, names[5], static_cast<int>(SOCKET_ERROR)));
        if (!Arm(hooks))
            return false;
        Keep(hooks, names, module);
        guarded = true;
        return true;
    }
    catch (...) { return false; }
}

bool OfflineTransportIntact() noexcept
{
    if (!guarded || installedCount != sites.size())
        return false;
    for (const auto& site : sites)
        if (!site.address || std::memcmp(site.address, site.bytes.data(), site.bytes.size()))
            return false;
    return true;
}

bool OfflineEndpointsAbsent() noexcept
{
    return NoOwnedConnection<MIB_TCPTABLE_OWNER_PID>([](void* data, DWORD* size) {
        return GetExtendedTcpTable(data, size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    }) && NoOwnedConnection<MIB_TCP6TABLE_OWNER_PID>([](void* data, DWORD* size) {
        return GetExtendedTcpTable(data, size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
    });
}

unsigned BlockedNetworkCalls() noexcept { return blocked.load(std::memory_order_relaxed); }
}
