#include "gameplay_init_contract.h"

#include <array>
#include <limits>
#include <vector>

namespace
{
struct Writer
{
    std::vector<std::uint8_t> data;
    unsigned bits{};

    void Bit(bool value)
    {
        if (!(bits % 8))
            data.push_back(0);
        if (value)
            data.back() |= static_cast<std::uint8_t>(0x80u >> (bits % 8));
        ++bits;
    }

    template <class T>
    void Scalar(T value)
    {
        std::array<std::uint8_t, sizeof(T)> bytes{};
        std::memcpy(bytes.data(), &value, sizeof(value));
        for (auto byte : bytes)
            for (unsigned bit = 0; bit < 8; ++bit)
                Bit((byte & (0x80u >> bit)) != 0);
    }
};

Writer Fixture(float gravity)
{
    Writer w;
    w.Bit(true); w.Bit(false); w.Bit(true); w.Bit(false);
    w.Scalar(120.5f);
    w.Bit(true); w.Scalar(85.25f);
    w.Bit(false); w.Bit(true); w.Bit(false);
    w.Scalar<std::int32_t>(4); w.Scalar<std::uint16_t>(73);
    w.Bit(true); w.Scalar<std::int32_t>(2);
    w.Scalar<std::uint8_t>(19); w.Scalar<std::uint8_t>(12);
    w.Scalar(gravity); w.Bit(false); w.Scalar<std::int32_t>(-50); w.Bit(true);
    for (const auto value : {25, 30, 40, 2, 1})
        w.Scalar<std::int32_t>(value);
    // The local parser must skip this field without retaining it.
    w.Scalar<std::uint8_t>(3);
    w.Scalar<std::uint8_t>('a'); w.Scalar<std::uint8_t>('b'); w.Scalar<std::uint8_t>('c');
    for (unsigned i = 0; i < 212; ++i)
        w.Scalar<std::uint8_t>(static_cast<std::uint8_t>(i));
    w.Scalar<std::uint32_t>(1);
    return w;
}
}

int main()
{
    auto valid = Fixture(0.008f);
    SapBenchGameplayInitialization value{};
    if (!sap_benchmark::ReadGameplayInitialization(valid.data.data(), valid.bits, value) ||
        value.playerId != 73 || value.zoneNames != 1 || value.useCJWalk || value.allowWeapons != 1 ||
        value.globalChatRadius != 120.5f || value.nametagDrawDist != 85.25f || value.classesAvailable != 4 ||
        value.worldTime != 19 || value.worldWeather != 12 || value.gravity != 0.008f || value.deathMoneyDrop != -50 ||
        value.normalFiringSendrate != 40 || value.sendMultiplier != 2 || value.lagCompMode != 1 ||
        value.vehicleModels[0] != 0 || value.vehicleModels[211] != 211 || value.vehicleFriendlyFire != 1)
        return 1;
    if (sap_benchmark::ReadGameplayInitialization(valid.data.data(), valid.bits - 1, value))
        return 2;
    const auto invalid = Fixture(std::numeric_limits<float>::quiet_NaN());
    if (sap_benchmark::ReadGameplayInitialization(invalid.data.data(), invalid.bits, value))
        return 3;
    valid.Scalar<std::uint8_t>(0);
    if (sap_benchmark::ReadGameplayInitialization(valid.data.data(), valid.bits, value))
        return 4;
    return 0;
}
