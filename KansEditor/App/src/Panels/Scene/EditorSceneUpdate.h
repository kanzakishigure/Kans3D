#pragma once
#include <optional>
#include "UI/Docking/MajorTabs.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"
#include "KansEditorCore/Physics/SecondaryMotionEditing.h"
#include "KansEditorCore/Video/VideoEditing.h"

namespace Kans
{
    // Play advances during the layer update. Edit previews wait for MajorTabs::Update,
    // which applies the tab switch at the start of the UI frame.
    class EditorSceneUpdate
    {
    public:
        void Update(ScenePlaySession& play, Scene& scene, TimeStep ts)
        {
            m_PreviewStep.reset();
            if (play.IsActive() && play.ActiveScene() == &scene)
                play.Update(scene, ts);
            else
            {
                scene.PumpLoad(std::chrono::steady_clock::now() + std::chrono::milliseconds(2));
                m_PreviewStep = ts;
            }
        }

        void Preview(const MajorTabs& tabs, Scene& scene, VideoPreviewSession& video, const glm::vec3& camera)
        {
            // GPU particles queue a dispatch per tick until the viewport renders. Drop
            // hidden time without resetting the pose, constraints or particle instances.
            if (!m_PreviewStep || !tabs.SceneVisible())
                return;
            const float seconds = m_PreviewStep->GetSeconds();
            video.Update(seconds);
            scene.BeginTransformConstraintFrame();
            scene.UpdateModelPoses();
            SecondaryMotionEditing::StepPreview(scene, seconds);
            scene.UpdateTransformConstraints(seconds);
            scene.UpdateVfxPreview(seconds, camera);
        }

    private:
        std::optional<TimeStep> m_PreviewStep;
    };
} // namespace Kans
