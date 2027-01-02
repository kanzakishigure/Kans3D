#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include "Kans3D/Script/ScriptBuild.h"
#include "KansEditorCore/Workspace/EditorProgress.h"

namespace Kans
{
    class ScriptBuildProgress
    {
    public:
        // Begin/Poll/Finish: editor thread. One build at a time per adapter.
        KANS_EDITOR_API void Begin(EditorProgress& progress);
        KANS_EDITOR_API void Poll(EditorProgress& progress);
        KANS_EDITOR_API void Finish(EditorProgress& progress, const ScriptBuild::Result& result);
        // Build thread only. A bounded hand-off; no worker accesses the registry.
        KANS_EDITOR_API void OutputLine(std::string_view line);

    private:
        std::atomic<ScriptBuild::Step>  m_Step {ScriptBuild::Step::Restoring};
        std::optional<EditorProgressID> m_Task;
    };
} // namespace Kans
