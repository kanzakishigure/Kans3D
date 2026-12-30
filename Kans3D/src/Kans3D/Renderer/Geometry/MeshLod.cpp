#include "kspch.h"
#include "MeshLod.h"
#include <cstring>
#include <tuple>
#include "Kans3D/Renderer/RenderFrame.h"

namespace Kans
{
    float ProjectedMeshScreenSize(const Bounds& bounds, const glm::mat4& viewProjection, float scale)
    {
        if (!bounds.IsValid())
            return std::numeric_limits<float>::infinity();
        const auto  center = (bounds.Min + bounds.Max) * .5f;
        const float radius = glm::length(bounds.Max - center);
        const float w      = (viewProjection * glm::vec4(center, 1)).w;
        return w > 0.f ? radius * scale / w : std::numeric_limits<float>::infinity();
    }

    uint8_t SelectMeshLod(const GpuMesh& mesh, float size, uint8_t previous, uint32_t section)
    {
        constexpr float hysteresis = .08f;
        uint8_t         level      = 0;
        for (const auto& lod : mesh.Lods)
        {
            const auto  screen = lod.SectionScreenSizes.empty() ? lod.ScreenSize : lod.SectionScreenSizes[section];
            const float edge   = screen * (level < previous ? 1.f + hysteresis : 1.f - hysteresis);
            if (size >= edge)
                break;
            ++level;
        }
        return level;
    }

    struct MeshLodHistory
    {
        using Key = std::tuple<uint64_t, MeshKey, uint32_t, std::array<uint32_t, 16>>;
        struct Entry
        {
            uint64_t Frame = 0;
            uint8_t  Level = 0;
        };

        uint64_t             World = 0;
        std::map<Key, Entry> Instances;
    };

    void RenderFrame::PrepareMeshLods()
    {
        const char* setting = std::getenv("KANS_RENDER_LOD");
        MeshLodsEnabled     = !setting || std::string_view(setting) != "0";
        auto& target        = (DisplayFrame ? DisplayFrame->Output : Output);
        auto& history       = target.m_MeshLodHistory;
        if (!MeshLodsEnabled)
        {
            history.reset();
            return;
        }
        const auto& camera     = View.Scene.sceneCamera;
        const auto  projection = camera.camera.GetProjectionMatrix();
        LodViewProjection      = projection * camera.viewMatrix;
        LodProjectionScale     = std::abs(projection[1][1]);
        LodScreenBias          = std::exp2(-View.MeshLodBias);
        if (history && history->World != World.GetIdentity())
            history.reset();
        if (history && target.GetFrameNumber() % 32 == 0)
        {
            for (auto it = history->Instances.begin(); it != history->Instances.end();)
                it = it->second.Frame + 32 < target.GetFrameNumber() ? history->Instances.erase(it) : std::next(it);
        }
    }

    bool RenderFrame::DetailCulled(float threshold, const Bounds& worldBounds) const
    {
        return MeshLodsEnabled && threshold > 0.f &&
               ProjectedMeshScreenSize(worldBounds, LodViewProjection, LodProjectionScale) < threshold;
    }

    uint8_t RenderFrame::MeshLodFor(const GpuMesh&   mesh,
                                    const MeshKey&   key,
                                    UUID             entity,
                                    UUID             root,
                                    const glm::mat4& transform,
                                    const Bounds&    animatedBounds,
                                    uint32_t         section)
    {
        if (!MeshLodsEnabled || mesh.Lods.empty())
            return 0;
        auto& target  = (DisplayFrame ? DisplayFrame->Output : Output);
        auto& history = target.m_MeshLodHistory;
        if (!history)
        {
            history        = std::make_shared<MeshLodHistory>();
            history->World = World.GetIdentity();
        }
        std::array<uint32_t, 16> matrix {};
        const auto               identity = entity == UUID(0) ? 0 : World.TemporalIdentity(entity, root);
        if (!identity)
            std::memcpy(matrix.data(), &transform[0][0], sizeof(matrix));
        auto&      entry = history->Instances[{identity, key, mesh.BakedLodBounds.empty() ? 0u : section, matrix}];
        const auto frame = target.GetFrameNumber();
        if (entry.Frame != frame)
        {
            const auto bounds = !mesh.BakedLodBounds.empty() ? mesh.BakedLodBounds[section] :
                                animatedBounds.IsValid()     ? animatedBounds :
                                                               mesh.LocalBounds.Transformed(transform);
            const auto size   = ProjectedMeshScreenSize(bounds, LodViewProjection, LodProjectionScale);
            entry.Level       = SelectMeshLod(mesh, size * LodScreenBias, entry.Level, section);
            entry.Frame       = frame;
        }
        return entry.Level;
    }

    uint8_t RenderFrame::ShadowLodFor(const GpuMesh& mesh, const RenderWorld::DrawProxy& proxy)
    {
        if (!MeshLodsEnabled || mesh.Lods.empty())
            return 0;
        const auto cameraLevel = MeshLodFor(mesh,
                                            proxy.Mesh,
                                            proxy.EntityID,
                                            proxy.InstanceRoot,
                                            proxy.Transform,
                                            proxy.SkinPose ? proxy.WorldBounds : Bounds {},
                                            proxy.Section);
        auto       limit       = int(mesh.Lods.size());
        while (limit && !mesh.Lods[limit - 1].SectionScreenSizes.empty() &&
               mesh.Lods[limit - 1].SectionScreenSizes[proxy.Section] == 0.f)
            --limit;
        return uint8_t(std::clamp(int(cameraLevel) + View.ShadowLodBias, 0, limit));
    }

    std::shared_ptr<const RenderFrame::MaterialBatchList>
    RenderFrame::SelectMaterialBatchLods(const RenderView& view, std::shared_ptr<const MaterialBatchList> base) const
    {
        if (!HasSelectedLods || &view != &View)
            return base;
        const auto level = [&](size_t order) {
            const auto& item = view.MaterialOrder[order];
            return item.Text || item.UI || item.AlwaysOnTop ? uint8_t(0) : view.Draws[item.DrawIndex].Lod;
        };
        const auto& groups = base->Ordered.Groups;
        if (std::none_of(groups.begin(), groups.end(), [&](const auto& batch) {
                return std::any_of(batch.Rest.begin(), batch.Rest.end(), [&](size_t index) {
                    return level(index) != level(batch.First);
                });
            }))
            return base;
        auto selected = std::make_shared<MaterialBatchList>();
        auto depth = base->Depth.begin(), seed = base->Seed.begin();
        for (size_t i = 0; i < groups.size(); ++i)
        {
            const bool hasDepth = depth != base->Depth.end() && *depth == i;
            const bool hasSeed  = seed != base->Seed.end() && *seed == i;
            VisitLodBatches(groups[i], level, [&](const auto& batch) {
                const size_t index = selected->Ordered.Groups.size();
                selected->Ordered.Groups.push_back(batch);
                if (hasDepth)
                    selected->Depth.push_back(index);
                if (hasSeed)
                    selected->Seed.push_back(index);
            });
            if (hasDepth)
                ++depth;
            if (hasSeed)
                ++seed;
        }
        return selected;
    }
} // namespace Kans
