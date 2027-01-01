#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include "RayTracingScene.h"

namespace Kans
{
    using RayStageVisitor = std::function<void(ShaderProductStage, const std::string&, const std::string&)>;
    struct RaySources
    {
        RayTracingScene::TraceKind Kind;
        bool                       Textures, Reorder;
        uint32_t Flags = 0;
        struct Module
        {
            ShaderProductStage Stage;
            std::string        Source, Key;
        };
        std::vector<Module> Modules;
        RayStageVisitor     Append()
        {
            return [this](ShaderProductStage stage, const std::string& source, const std::string& key) {
                Modules.push_back({stage, source, key});
            };
        }
    };
    inline uint32_t RaySelection(const RaySources& row)
    {
        return uint32_t(row.Kind) | (uint32_t(row.Textures) << 3) | (uint32_t(row.Reorder) << 4) | (row.Flags << 5);
    }
    using RayVisitor = std::function<void(const RaySources&)>;
    uint32_t    RayPayloadSize(RayTracingScene::TraceKind kind);
    void        VisitRayHits(const std::shared_ptr<const ShaderData>& material, const RayVisitor& visit);
    KANS_API void VisitRayPrograms(const RayVisitor& visit);
    std::string ShadowMaskSource();
    std::string ReflectionShader(bool cubeArrays);
    std::string PathShader(bool medium, bool subsurface, bool materials);
    std::string ProbeShader(bool reuse, bool sky);
} // namespace Kans
