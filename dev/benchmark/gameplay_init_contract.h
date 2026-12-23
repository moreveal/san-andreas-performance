#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Only the documented gameplay settings of the native R3 initialization
// handler. No server address, identity, network state, or opaque payload.
struct SapBenchGameplayInitialization
{
    std::uint32_t playerId{}, zoneNames{}, useCJWalk{}, allowWeapons{}, limitGlobalChatRadius{};
    float globalChatRadius{};
    std::uint32_t stuntBonus{};
    float nametagDrawDist{};
    std::uint32_t disableEnterExits{}, nametagLOS{}, tirePopping{};
    std::int32_t classesAvailable{};
    std::uint32_t showPlayerTags{};
    std::int32_t playerMarkersMode{};
    std::uint32_t worldTime{}, worldWeather{};
    float gravity{};
    std::uint32_t lanMode{};
    std::int32_t deathMoneyDrop{};
    std::uint32_t instagib{};
    std::int32_t normalOnfootSendrate{}, normalIncarSendrate{}, normalFiringSendrate{}, sendMultiplier{}, lagCompMode{};
    std::uint32_t vehicleFriendlyFire{};
    std::uint8_t vehicleModels[212]{};
};
static_assert(sizeof(SapBenchGameplayInitialization) == 316);

namespace sap_benchmark
{
class GameplayFieldReader
{
public:
    GameplayFieldReader(const std::uint8_t* data, unsigned bits) noexcept : data_(data), bits_(bits) {}

    bool Boolean(std::uint32_t& result) noexcept
    {
        if (offset_ == bits_)
            return false;
        result = NextBit();
        return true;
    }

    template <class T>
    bool Scalar(T& result) noexcept
    {
        if (sizeof(T) * 8 > bits_ - offset_)
            return false;
        std::uint8_t bytes[sizeof(T)]{};
        for (auto& byte : bytes)
            for (unsigned bit = 0; bit < 8; ++bit)
                byte = static_cast<std::uint8_t>((byte << 1) | NextBit());
        std::memcpy(&result, bytes, sizeof(T));
        return true;
    }

    template <class T>
    bool Widen(std::uint32_t& result) noexcept
    {
        T value{};
        if (!Scalar(value))
            return false;
        result = value;
        return true;
    }

    bool Skip(unsigned bits) noexcept
    {
        if (bits > bits_ - offset_)
            return false;
        offset_ += bits;
        return true;
    }

    unsigned Remaining() const noexcept { return bits_ - offset_; }

private:
    unsigned NextBit() noexcept
    {
        const auto offset = offset_++;
        return (data_[offset / 8] >> (7 - offset % 8)) & 1u;
    }

    const std::uint8_t* data_;
    unsigned bits_, offset_{};
};

// Decode only the verified R3 game-initialization schema. The original handler
// receives the untouched arguments. The hostname is skipped, never retained.
inline bool ReadGameplayInitialization(const std::uint8_t* data, unsigned bits,
                                       SapBenchGameplayInitialization& fields) noexcept
{
    if (!data || !bits || bits > 8192)
        return false;
    GameplayFieldReader r(data, bits);
    std::uint8_t hostnameLength{};
    if (!(r.Boolean(fields.zoneNames) && r.Boolean(fields.useCJWalk) && r.Boolean(fields.allowWeapons) &&
          r.Boolean(fields.limitGlobalChatRadius) && r.Scalar(fields.globalChatRadius) &&
          r.Boolean(fields.stuntBonus) && r.Scalar(fields.nametagDrawDist) &&
          r.Boolean(fields.disableEnterExits) && r.Boolean(fields.nametagLOS) && r.Boolean(fields.tirePopping) &&
          r.Scalar(fields.classesAvailable) && r.Widen<std::uint16_t>(fields.playerId) &&
          r.Boolean(fields.showPlayerTags) && r.Scalar(fields.playerMarkersMode) &&
          r.Widen<std::uint8_t>(fields.worldTime) && r.Widen<std::uint8_t>(fields.worldWeather) &&
          r.Scalar(fields.gravity) && r.Boolean(fields.lanMode) && r.Scalar(fields.deathMoneyDrop) &&
          r.Boolean(fields.instagib) && r.Scalar(fields.normalOnfootSendrate) && r.Scalar(fields.normalIncarSendrate) &&
          r.Scalar(fields.normalFiringSendrate) && r.Scalar(fields.sendMultiplier) && r.Scalar(fields.lagCompMode) &&
          r.Scalar(hostnameLength) && r.Skip(static_cast<unsigned>(hostnameLength) * 8)))
        return false;
    for (auto& model : fields.vehicleModels)
        if (!r.Scalar(model))
            return false;
    if (!r.Scalar(fields.vehicleFriendlyFire) || r.Remaining() > 7 || fields.playerId >= 1004 ||
        !std::isfinite(fields.globalChatRadius) || !std::isfinite(fields.nametagDrawDist) || !std::isfinite(fields.gravity))
        return false;
    fields.vehicleFriendlyFire = fields.vehicleFriendlyFire != 0;
    return true;
}
}
