#pragma once
#include <new>
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/RHI/DeviceLost.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"

namespace Kans
{
    inline AssetError GpuBuildError(const std::exception& error)
    {
        if (dynamic_cast<const RenderHardware::DeviceLost*>(&error) || dynamic_cast<const MissingShader*>(&error))
            throw;
        const bool retry = dynamic_cast<const RenderHardware::AllocationFailure*>(&error) ||
                           dynamic_cast<const std::bad_alloc*>(&error);
        return {retry ? AssetErrorCode::ResourceUnavailable : AssetErrorCode::InvalidData, error.what()};
    }

    template<typename Build>
    auto TryGpuBuild(Build build) -> decltype(build())
    {
        try
        {
            return build();
        }
        catch (const std::exception& error)
        {
            return GpuBuildError(error);
        }
    }
}
