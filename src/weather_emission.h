#pragma once

namespace weather
{
class EmissionClock
{
  public:
    bool Advance(float gameTimeStep) noexcept
    {
        // GTA's timestep is in units of 1/50 second. Keep the native
        // once-per-frame update when the frame is at least 1/30 second.
        if (!(gameTimeStep >= 0.0f) || gameTimeStep >= 50.0f / 30.0f)
        {
            Reset();
            return true;
        }
        phase_ += static_cast<double>(gameTimeStep) * (30.0 / 50.0);
        if (phase_ < 1.0)
            return false;
        phase_ -= 1.0;
        return true;
    }

    void Reset() noexcept
    {
        phase_ = 0.0;
    }

  private:
    double phase_ = 0.0;
};
} // namespace weather
