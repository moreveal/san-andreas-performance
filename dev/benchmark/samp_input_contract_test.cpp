#include "samp_input_contract.h"

#include <cstring>

using namespace sap_benchmark::samp_r3;

namespace
{
struct Pool
{
    volatile unsigned calls{};
    __declspec(noinline) BOOL Create(unsigned short id, int model, Vector position, Vector rotation, float distance)
    {
        ++calls;
        return id == 17 && model == 1321 && position.x == 1 && position.y == 2 && position.z == 3 &&
               rotation.x == 4 && rotation.y == 5 && rotation.z == 6 && distance == 150;
    }
};

unsigned received{};

BOOL Capture(const CreateHook& hook, void* pool, unsigned short id, int model,
             Vector position, Vector rotation, float distance)
{
    if (id == 17 && model == 1321 && position.x == 1 && position.y == 2 && position.z == 3 &&
        rotation.x == 4 && rotation.y == 5 && rotation.z == 6 && distance == 150)
        ++received;
    return hook.get_trampoline()(pool, id, model, position, rotation, distance);
}
}

int main()
{
    auto member = &Pool::Create;
    std::uintptr_t address{};
    static_assert(sizeof(member) == sizeof(address));
    std::memcpy(&address, &member, sizeof(address));
    CreateHook hook(address, &Capture, false);
    if (!hook.install())
        return 1;
    Pool pool;
    using Native = BOOL(__thiscall*)(Pool*, unsigned short, int, Vector, Vector, float);
    auto create = reinterpret_cast<Native>(address);
    if (!create(&pool, 17, 1321, {1, 2, 3}, {4, 5, 6}, 150))
        return 2;
    if (!hook.remove() || pool.calls != 1 || received != 1)
        return 3;
    return 0;
}
