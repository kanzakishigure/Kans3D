#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <memory>
#include "Kans3D/Renderer/Graph/RenderGraph.h"
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    struct RenderFrame;
    enum class RenderExtensionPoint
    {
        Immediate, // At each original immediate submission, before that submission's core draw.
        BeforeOpaque,
        AfterOpaque, // Before transparency and, on the TAA path, before the opaque HDR snapshot.
        AfterTransparent,
        BeforePostProcess,
        Overlay
    };
    struct RenderFeatureContext
    {
        RenderGraph&                 Graph;
        const RenderView&            View;
        const std::vector<GraphUse>& Target;
        // Optional for CPU-only features; always supplied by a scene pipeline.
        RenderFrame*         Frame     = nullptr;
        const ViewImmediate* Immediate = nullptr;
    };
    class RenderFeature
    {
    public:
        virtual ~RenderFeature() = default;
        // Runs once before draw-list preparation. May contribute draws to shared core batches.
        virtual void Prepare(RenderView& view, RenderFrame& frame) {}
        virtual bool RunsAt(RenderExtensionPoint point) const                                   = 0;
        virtual void AddPasses(RenderExtensionPoint point, const RenderFeatureContext& context) = 0;
    };
    // Owned by one viewport/view configuration. Registration order determines order at each point.
    // Registration/toggling is between frames; disabled features receive no callbacks.
    class RenderFeatureSet
    {
    public:
        KANS_API void        Register(std::string name, std::unique_ptr<RenderFeature> feature, bool enabled = true);
        KANS_API void        SetEnabled(const std::string& name, bool enabled);
        KANS_API bool        IsEnabled(const std::string& name) const;
        KANS_API bool        RunsAt(RenderExtensionPoint point) const;
        static KANS_API void ReportPipelineFailure(const std::string& message);
        KANS_API void        Prepare(RenderView& view, RenderFrame& frame);
        KANS_API void        Inject(RenderExtensionPoint point, const RenderFeatureContext& context);

    private:
        struct Entry
        {
            std::string                    Name;
            std::unique_ptr<RenderFeature> Feature;
            bool                           Enabled;
            bool                           FailedFrame = false;
        };
        friend class PluginHost;
        std::vector<std::shared_ptr<void>> m_Libraries;
        std::vector<Entry> m_Entries;
    };
} // namespace Kans
