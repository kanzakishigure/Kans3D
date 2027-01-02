#pragma once
#include <string>
#include "KansEditorCore/Workspace/EditorPreferences.h"

namespace Kans
{
    // Edit > Editor Preferences: per-user editor settings, a page per area (General, Play, Viewports), laid out
    // like Project Settings. Edits apply at once and are written to the user's preferences file (not
    // the project) once the interaction ends.
    class EditorPreferencesPanel
    {
    public:
        enum class Page
        {
            Play,
            Viewports,
            General
        };

        // The store must outlive its use here; null unbinds.
        void SetStore(EditorPreferencesStore* store) { m_Store = store; }
        void ShowPage(Page page) { m_Page = page; }
        Page GetPage() const { return m_Page; }
        void Draw();

    private:
        void DrawGeneral(EditorPreferences& preferences);
        void DrawPlay(EditorPreferences& preferences);
        void DrawViewports(EditorPreferences& preferences);

        EditorPreferencesStore* m_Store = nullptr;
        Page                    m_Page  = Page::Play;
        std::string             m_Status;
    };
} // namespace Kans
