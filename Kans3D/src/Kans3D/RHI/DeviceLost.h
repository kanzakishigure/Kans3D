#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdio>
#include <stdexcept>
#include <string>
#include "RHI.h"

namespace Kans::RenderHardware
{
    class KANS_TYPE_API AllocationFailure final : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    class KANS_TYPE_API DeviceLost final : public std::runtime_error
    {
    public:
        explicit DeviceLost(const std::string& detail) :
            std::runtime_error("Graphics device lost. Restart the application or MCP session and retry. " + detail)
        {}
    };

    // During teardown the device may already have reported loss to the caller.
    // A second failure must not terminate the process while unwinding the first.
    inline void WaitForShutdown(Device& device) noexcept
    {
        try
        {
            device.WaitIdle();
        }
        catch (const std::exception& error)
        {
            std::fprintf(stderr, "%s\n", error.what());
        }
        catch (...)
        {
            std::fputs("Graphics shutdown failed while waiting for the device.\n", stderr);
        }
    }
} // namespace Kans::RenderHardware
