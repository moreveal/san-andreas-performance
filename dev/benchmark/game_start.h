#pragma once

namespace sap_benchmark
{
// Private native standalone fixture only. Must be called after its user
// directory has been redirected. False means an explicit request failed.
bool PrepareNativeAutoStart() noexcept;
}
