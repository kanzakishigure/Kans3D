#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>
#include "Kans3D/Renderer/Shading/Pipeline/FrameUniforms.h"

namespace Kans
{
    struct InstanceDrawKey
    {
        const void* Mesh     = nullptr;
        const void* Material = nullptr;
        uint32_t    Section  = 0;
        uint32_t    State    = 0;
        const void* Snapshot = nullptr;

        bool operator==(const InstanceDrawKey& other) const
        {
            return Mesh == other.Mesh && Material == other.Material && Section == other.Section &&
                   State == other.State && Snapshot == other.Snapshot;
        }
    };

    // First-appearance order for opaque batches, original order within each batch.
    // Ordered draws can join only the immediately preceding batch.
    class MeshInstanceBatches
    {
    public:
        struct Batch
        {
            size_t              First;
            std::vector<size_t> Rest;
            uint32_t            Count() const { return uint32_t(Rest.size()) + 1; }
        };

        template<class CanJoin>
        size_t Add(size_t draw, InstanceDrawKey key, bool ordered, CanJoin canJoin)
        {
            if (!key.Mesh || ordered)
            {
                m_Opaque.clear();
                if (key.Mesh && key == m_Previous)
                    Groups.back().Rest.push_back(draw);
                else
                    Groups.push_back({draw, {}});
                m_Previous = key;
                return Groups.size() - 1;
            }
            m_Previous                = {};
            const auto [it, inserted] = m_Opaque.try_emplace(key, Groups.size());
            if (inserted || !canJoin(it->second))
            {
                it->second = Groups.size();
                Groups.push_back({draw, {}});
            }
            else
                Groups[it->second].Rest.push_back(draw);
            return it->second;
        }

        void Add(size_t draw, InstanceDrawKey key = {}, bool ordered = false)
        {
            Add(draw, key, ordered, [](size_t) { return true; });
        }

        void Clear()
        {
            Groups.clear();
            m_Opaque.clear();
            m_Previous = {};
        }

        std::vector<Batch> Groups;

    private:
        struct Hash
        {
            size_t operator()(const InstanceDrawKey& key) const
            {
                return std::hash<const void*>()(key.Mesh) ^ (std::hash<const void*>()(key.Material) << 1) ^
                       (size_t(key.Section) << 2) ^ (size_t(key.State) << 4) ^ std::hash<const void*>()(key.Snapshot);
            }
        };
        std::unordered_map<InstanceDrawKey, size_t, Hash> m_Opaque;
        InstanceDrawKey                                   m_Previous;
    };

    template<class Level, class Visit>
    void VisitLodBatches(const MeshInstanceBatches::Batch& batch, Level level, Visit visit)
    {
        const auto firstLevel = level(batch.First);
        const auto split      = std::find_if(
            batch.Rest.begin(), batch.Rest.end(), [&](size_t index) { return level(index) != firstLevel; });
        if (split == batch.Rest.end())
        {
            visit(batch);
            return;
        }
        MeshInstanceBatches::Batch run {batch.First, {batch.Rest.begin(), split}};
        visit(run);
        auto at = split;
        while (at != batch.Rest.end())
        {
            run.First          = *at++;
            const auto current = level(run.First);
            const auto end = std::find_if(at, batch.Rest.end(), [&](size_t index) { return level(index) != current; });
            run.Rest.assign(at, end);
            visit(run);
            at = end;
        }
    }

    constexpr uint32_t MaterialVariant(bool culled, bool bindless, bool surface, uint8_t features)
    {
        return uint32_t(culled) | uint32_t(bindless) << 1 | uint32_t(surface) << 2 | uint32_t(features) << 3;
    }

    constexpr uint64_t MaterialSortKey(uint32_t variant, uint32_t pipeline, uint32_t material, uint32_t mesh)
    {
        return uint64_t((std::min)(variant, 0xffu)) << 56 | uint64_t((std::min)(pipeline, 0xffffu)) << 40 |
               uint64_t((std::min)(material, 0xfffffu)) << 20 | (std::min)(mesh, 0xfffffu);
    }

    struct InstanceMatrices
    {
        glm::mat4 Transform, NormalMatrix;
    };

    // The unchanged published KansObject block still supplies common material state.
    // Patched vertex stages consume the two matrices at locations 8 through 15.
    void                                           AddInstanceMatrixInput(RenderHardware::PipelineDesc&);
    RenderHardware::Handle<RenderHardware::Shader> MakeInstancedMaterialProgram(RenderHardware::Device&,
                                                                                const RenderHardware::Shader&);

    template<class GetMatrices>
    UniformRange UploadInstanceMatrices(FrameUniforms&                    uniforms,
                                        RenderHardware::Device&           device,
                                        const MeshInstanceBatches::Batch& batch,
                                        std::vector<InstanceMatrices>&    matrices,
                                        GetMatrices                       getMatrices)
    {
        matrices.clear();
        matrices.reserve(batch.Count());
        const auto append = [&](size_t index) { matrices.push_back(getMatrices(index)); };
        append(batch.First);
        for (const auto index : batch.Rest)
            append(index);
        const auto bytes = matrices.size() * sizeof(InstanceMatrices);
        auto       range = uniforms.Allocate(device, bytes);
        range.Buffer->Write(range.Offset, matrices.data(), bytes);
        return range;
    }
} // namespace Kans
