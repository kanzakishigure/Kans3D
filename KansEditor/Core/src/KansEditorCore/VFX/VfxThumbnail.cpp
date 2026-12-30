#include "KansEditorCore/VFX/VfxThumbnail.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include "Kans3D/Core/Log/Log.h"

namespace Kans
{
    namespace
    {
        constexpr int GivenUpAfter = 32;  // Calls for other effects until an unfinished one that nobody asks for ends.
        constexpr int MostFrames   = 600; // Renders to wait for the textures and pipelines of an effect.
    } // namespace

    double VfxThumbnailRenderer::MomentOf(const Vfx::CompiledSystem& product)
    {
        const auto lifetime = VfxPreview::SystemLifetime(product);
        return lifetime ? std::min(1.5, *lifetime * 0.4) : 1.5;
    }

    bool VfxThumbnailRenderer::ShowsSomething(const std::vector<uint8_t>& pixels)
    {
        for (size_t i = 4; i + 3 < pixels.size(); i += 4)
            for (size_t c = 0; c < 3; ++c)
                if (std::abs(int(pixels[i + c]) - int(pixels[c])) > 8)
                    return true;
        return false;
    }

    std::vector<uint8_t> VfxThumbnailRenderer::Fail()
    {
        m_Failed.insert(m_Job->ID);
        m_Job.reset();
        return {};
    }

    std::vector<uint8_t> VfxThumbnailRenderer::Render(AssetID id, uint32_t size, const Compile& compile)
    {
        if (!m_Assets || !size || HasFailed(id))
            return {};
        if (m_Job && (m_Job->ID != id || m_Job->Size != size))
        {
            // One at a time; one that is no longer shown makes room.
            if (++m_AskedForOthers < GivenUpAfter)
                return {};
            if (m_Job->Compiling.valid() &&
                m_Job->Compiling.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {};
            m_Job.reset();
        }
        m_AskedForOthers = 0;
        if (!m_Job)
        {
            auto compiling = compile();
            if (!compiling.valid())
                return {};
            m_Job            = std::make_unique<Job>();
            m_Job->ID        = id;
            m_Job->Size      = size;
            m_Job->Compiling = std::move(compiling);
        }
        auto& job = *m_Job;
        if (job.Compiling.valid())
        {
            if (job.Compiling.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {};
            auto result = job.Compiling.get();
            if (!result)
            {
                CORE_INFO("No thumbnail of VFX asset {}: {}", id.ToString(), Vfx::FormatDiagnostics(result.Errors));
                return Fail();
            }
            const double moment = MomentOf(result.Product);
            job.Session         = std::make_unique<VfxPreview::Session>();
            job.Session->SetFloor(false);
            job.Session->SetSphere(false);
            if (!job.Session->SetProduct(std::move(result.Product)))
            {
                CORE_INFO("No thumbnail of VFX asset {}: {}", id.ToString(), job.Session->OutdatedReason());
                return Fail();
            }
            job.Session->GetScene()->PatchEnvironmentSettings([](auto& environment) { environment.ShowSkybox = false; });
            job.Session->Pause();
            job.Session->Seek(moment);
            const Bounds bounds = job.Session->FocusBounds();
            job.Camera.SetViewportSize(size, size);
            job.Camera.Focus(bounds.Center(), std::max(0.5f, bounds.Radius()));
            job.Session->Camera = job.Camera.GetPosition();
            if (!m_Client)
            {
                m_Client                        = std::make_unique<ViewportClient>();
                m_Client->UseProjectSpotShadows = false;
                m_Client->SetAssetManager(m_Assets);
                m_Client->SetGrid([] {
                    GridSettings none;
                    none.Enabled = false;
                    return none;
                }());
            }
            m_Client->SetScene(job.Session->GetScene());
            m_Client->Resize({size, size});
        }
        if (m_Client->HasPendingSnapshot())
        {
            auto shot = m_Client->PollSnapshot();
            if (!shot)
                return {};
            if (shot->Width != size || shot->Height != size || !ShowsSomething(shot->Pixels))
                return Fail();
            m_Job.reset();
            return std::move(shot->Pixels);
        }
        m_Client->RenderEditor(job.Camera, "VFX thumbnail");
        if (++job.Frames > MostFrames)
            return Fail();
        // The first frames settle the exposure and the simulation on the device.
        if (job.Frames >= 4 && !m_Client->IsWaitingForAssets() && !m_Client->RequestSnapshot())
            return Fail();
        return {};
    }
} // namespace Kans
