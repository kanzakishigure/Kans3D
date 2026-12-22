#pragma once
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "RHI.h"

namespace Kans::RenderHardware
{
    // Compiles a single GLSL stage with the runtime shader cache. Sources declare
    // #extension GL_EXT_ray_tracing : require after their #version directive.
    ShaderData CompileRayTracingShader(ShaderProductStage stage, const std::string& source, const std::string& name);

    // Layout and inline data must be unchanged. Linked executables can assign
    // different opaque handles even to groups from the same library.
    Handle<ShaderBindingTable> RelinkShaderTable(const Handle<ShaderBindingTable>& previous,
                                                const Handle<RayTracingPipeline>& pipeline,
                                                const ShaderBindingTableDesc& records);

    namespace Detail
    {
        // Handles are immutable and retained by the pipeline. Expired cache entries are never reused.
        inline std::string RayPipelineKey(const RayTracingPipelineDesc& d)
        {
            std::string key;
            auto add = [&](auto value) { key.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
            auto list = [&](const auto& items) {
                add(items.size());
                for (const auto& item : items)
                    add(item.get());
            };
            add(d.Library);
            add(d.MaxRecursionDepth);
            add(d.PayloadBytes);
            add(d.AttributeBytes);
            add(d.PushConstantBytes);
            add(d.RayGeneration.get());
            list(d.GroupLayouts);
            list(d.Miss);
            list(d.Callable);
            list(d.Libraries);
            add(d.HitGroups.size());
            for (auto& hit : d.HitGroups)
            {
                add(hit.ClosestHit.get());
                add(hit.AnyHit.get());
                add(hit.Intersection.get());
            }
            return key;
        }
    }

    inline std::array<ShaderTableRegion, 4>
    ShaderTableLayout(const RayTracingCapabilities& caps, const ShaderBindingTableDesc& desc, uint64_t address = 0)
    {
        auto align = [](uint64_t value, uint64_t alignment) {
            if (!alignment || (alignment & (alignment - 1)) || value > UINT64_MAX - (alignment - 1))
                throw std::invalid_argument("Invalid shader table alignment");
            return (value + alignment - 1) & ~(alignment - 1);
        };
        uint64_t cursor = address;
        auto     region = [&](const ShaderRecord* records, size_t count) -> ShaderTableRegion {
            if (!count)
                return {};
            uint64_t bytes = 0;
            for (size_t i = 0; i < count; ++i)
                if (records[i].Data.size() > bytes)
                    bytes = records[i].Data.size();
            auto stride = align(caps.ShaderGroupHandleSize + bytes, caps.ShaderGroupHandleAlignment);
            cursor      = align(cursor, caps.ShaderGroupBaseAlignment);
            if (!caps.ShaderGroupHandleSize || stride > caps.MaxShaderGroupStride ||
                count > (UINT64_MAX - cursor) / stride)
                throw std::invalid_argument("Invalid shader record size");
            ShaderTableRegion result {cursor - address, stride, count * stride};
            cursor += result.Size;
            return result;
        };
        return {region(&desc.RayGeneration, 1),
                region(desc.Miss.data(), desc.Miss.size()),
                region(desc.Hit.data(), desc.Hit.size()),
                region(desc.Callable.data(), desc.Callable.size())};
    }
} // namespace Kans::RenderHardware
