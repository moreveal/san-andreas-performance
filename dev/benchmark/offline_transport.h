#pragma once

namespace sap_benchmark
{
// Explicit opt-in for a staged local replay. This is a trusted application
// transport guard, not an operating-system sandbox.
bool PrepareOfflineTransport() noexcept;
bool OfflineTransportIntact() noexcept;
bool OfflineEndpointsAbsent() noexcept;
unsigned BlockedNetworkCalls() noexcept;
}
