#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
namespace Kans
{
    // Draws tagged passes of the pipeline's prepared, visible material draw list.
    class KANS_TYPE_API MaterialPassFeature final : public RenderFeature
    {
    public:
        explicit KANS_API MaterialPassFeature(std::string          tag,
                                              RenderExtensionPoint point = RenderExtensionPoint::AfterTransparent);
        bool RunsAt(RenderExtensionPoint point) const override { return point == m_Point; }
        void AddPasses(RenderExtensionPoint point, const RenderFeatureContext& context) override;

    private:
        std::string          m_Tag;
        RenderExtensionPoint m_Point;
    };
} // namespace Kans
