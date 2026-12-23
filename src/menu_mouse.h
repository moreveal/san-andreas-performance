#pragma once

namespace menu_mouse
{
struct Position
{
    float x{}, y{};
    void Advance(float dx, float dy, float width, float height, float clientWidth, float clientHeight) noexcept;
};

bool Start() noexcept;
void Stop() noexcept;
Position Read(float width, float height, bool& drawCursor) noexcept;
} // namespace menu_mouse
