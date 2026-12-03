#pragma once
#include "RHI.h"

namespace Kans::RenderHardware
{
    // Keeps graph work ordered with regular submissions, deferring native submission inside a frame.
    void QueueGraphCommands(Device& device, const Handle<CommandList>& commands, const char* passName = nullptr);
}
