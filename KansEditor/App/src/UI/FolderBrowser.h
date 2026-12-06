#pragma once
#include <imgui.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kans
{
    // Browser over the whole file system for choosing a folder, a project (a .kproj file or the folder holding
    // it), or a file with a given extension: a modal popup, or a prompt that blocks only the window it is in.
    class FolderBrowser
    {
    public:
        enum class Mode
        {
            Folder,
            Project,
            File
        };

        // `extension` (with its dot) is the kind of file Mode::File chooses.
        void Open(Mode mode, const std::filesystem::path& start, const char* title, std::string extension = {});
        // Call every frame from the window the browser belongs to; returns the choice once. As a modal popup over
        // the whole editor.
        std::optional<std::filesystem::path> Draw();
        // The same as a prompt inside the current window (Widgets::BeginWindowPrompt): [areaMin, areaMax] is
        // dimmed and blocked, the rest of the editor stays usable. Call last in the window.
        std::optional<std::filesystem::path> DrawInWindow(ImVec2 areaMin, ImVec2 areaMax);
        bool                                 IsOpen() const { return m_Open; }
        const std::string&                   GetTitle() const { return m_Title; }

    private:
        struct Entry
        {
            std::string           Name;
            std::filesystem::path Path;
            bool                  Project = false; // A .kproj, or a folder holding one; in File mode a file.
        };
        void Navigate(const std::filesystem::path& directory);
        // The browser's contents; `keys`: Enter and Esc are the browser's. Sets `close` on Cancel or Esc.
        std::optional<std::filesystem::path> DrawContents(bool keys, bool& close);

        Mode                  m_Mode = Mode::Folder;
        std::string           m_Title;
        bool                  m_OpenRequested = false;
        bool                  m_Open          = false;
        std::filesystem::path m_Directory, m_Selected;
        std::vector<Entry>    m_Entries;
        std::string           m_PathText, m_Error, m_Extension;
    };
} // namespace Kans
