#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <future>
#include <memory>
#include <set>
#include <vector>
#include "Kans3D/VFX/VfxCompiler.h"
#include "KansEditorCore/Panels/VfxPreview.h"
#include "KansEditorCore/Viewport/ViewportClient.h"

namespace Kans
{
    // Thumbnails of particle systems and emitters: the effect of its preview, a moment after it started. One is made at
    // a time over several frames, and nothing waits for a compile, a load or the device.
    class VfxThumbnailRenderer
    {
    public:
        // The compile of an effect; an invalid future while its asset still loads.
        using Compile = std::function<std::future<Vfx::CompileResult>()>;

        // The manager must outlive this.
        explicit VfxThumbnailRenderer(AssetManager* assets) : m_Assets(assets) {}

        // RGBA8 pixels, top row first; empty until they are ready (ask again) and for an effect that shows nothing.
        KANS_EDITOR_API std::vector<uint8_t> Render(AssetID id, uint32_t size, const Compile& compile);
        // Assets changed: what failed before may work now.
        void Retry()
        {
            m_Failed.clear();
            m_Job.reset(); // Never cache an in-flight picture under a newly published version.
        }
        bool HasFailed(AssetID id) const { return m_Failed.count(id) != 0; }

        // The moment of the effect a thumbnail shows, in seconds.
        static double MomentOf(const Vfx::CompiledSystem& product);
        // Whether an image holds more than its background (the colour of its first pixel).
        static bool ShowsSomething(const std::vector<uint8_t>& pixels);

    private:
        struct Job
        {
            AssetID                              ID;
            uint32_t                             Size = 0;
            std::future<Vfx::CompileResult>      Compiling;
            std::unique_ptr<VfxPreview::Session> Session;
            EditorCamera                         Camera;
            int                                  Frames = 0; // Rendered so far.
        };
        std::vector<uint8_t> Fail();

        AssetManager*                   m_Assets = nullptr;
        std::unique_ptr<ViewportClient> m_Client;
        std::unique_ptr<Job>            m_Job;
        int                             m_AskedForOthers = 0; // Since the job was asked for last.
        std::set<AssetID>               m_Failed;
    };
} // namespace Kans
