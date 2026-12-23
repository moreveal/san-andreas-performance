#pragma once

#include <windows.h>
#include <kthook/kthook.hpp>

namespace sap_benchmark::samp_r3
{
struct Vector
{
    float x{}, y{}, z{};
};
static_assert(sizeof(Vector) == 12);
using CreateHook = kthook::kthook_simple<BOOL(__thiscall*)(void*, unsigned short, int, Vector, Vector, float)>;
using DeleteHook = kthook::kthook_simple<BOOL(__thiscall*)(void*, unsigned short)>;
}
