#pragma once

#include "buffer_mirror.h"

namespace world_layer::assets
{
world_buffer::Mirror& SourceBuffers();
void StopBufferCapture() noexcept;
extern thread_local bool excludePacketOutput;
inline thread_local bool presenting = false;
extern thread_local void (*beforeResourceWrite)() noexcept;
} // namespace world_layer::assets
