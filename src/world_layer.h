#pragma once
#include <windows.h>

namespace world_layer
{
bool Install(HMODULE module) noexcept;
void ServiceFrame() noexcept;
}
