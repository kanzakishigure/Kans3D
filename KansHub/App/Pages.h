#pragma once
#include <imgui.h>
#include <map>
#include "Kans3D/Core/FileSystem/Picker.h"
#include "PageModel.h"
#include "UI/Fonts.h"
#include "UI/Style.h"

struct GLFWwindow;
namespace Kans::Hub
{
    namespace Setup
    {
        struct Maintenance;
    }
    class Pages : public PageModel
    {
    public:
        Pages(GLFWwindow* window, const fs::path& resources, const fs::path& home, const std::string& publicKey);
        ~Pages();
        Setup::Maintenance* Installer = nullptr;
#ifdef _WIN32
        bool CloseRequested = false, ConfirmQuit = false;
        bool Poll();
        void BeginInstaller(Setup::Maintenance& job);
        void StartInstaller();
        void PollInstaller();
        bool InstallerStatus();
        void ManageHub(bool remove);
#endif
        void                Draw(float scale, bool maximizeHover, bool maximizePressed);
        bool                Redraw     = false;
        float               Scale      = 1;
        bool                Compatible = true;
        decltype(&PickPath) ChoosePath = PickPath;
        PathPicker          Picker;

    private:
        GLFWwindow*           Window;
        std::function<void()> Command;
        bool                  ShowMenu = false;
        fs::path              Logo;
        ImFont *              Regular = nullptr, *Bold = nullptr, *Icons = nullptr;
        float                 Width = 0, Height = 0, Left = 0, Span = 0, Top = 0;
        float                 Origin = 0;
        struct Texture
        {
            unsigned           Id       = 0;
            int                Frame    = 0;
            float              Aspect   = 1;
            uint64_t           Revision = 0;
            fs::file_time_type Modified {};
            uintmax_t          Size = 0;
        };
        std::map<fs::path, Texture>          Textures;
        ImVec2                               At(float x, float y) const;
        std::map<ImGuiID, Style::Transition> Transitions;
        Style::State                         ItemState() const;
        Style::Paint                         Animate(Style::Paint paint, ImGuiID id = ImGui::GetItemID());
        bool                                 Hit(const char* id, float x, float y, float width, float height);
        float                                Measure(const std::string& value, float size, bool bold = false) const;
        void                                 Symbol(float x, float y, Icon icon, float size, ImU32 color);
        void Box(float x, float y, float w, float h, ImU32 color, float radius = Style::Radius, ImU32 border = 0);
        void Text(float              x,
                  float              y,
                  const std::string& value,
                  float              size       = Style::Body,
                  ImU32              color      = Ink,
                  bool               bold       = false,
                  float              width      = 0,
                  bool               alignRight = false);
        bool Button(const char*        id,
                    float              x,
                    float              y,
                    float              width,
                    const std::string& label,
                    Icon               icon        = Icon::None,
                    ImU32              color       = Quiet,
                    float              height      = Style::Control,
                    ImU32              ink         = Ink,
                    Icon               trailing    = Icon::None,
                    float              opacity     = 1,
                    bool               interactive = true);
        bool Input(const char* id, float x, float y, float width, std::string& value, const char* hint = "");
        bool Picture(const fs::path& file, float x, float y, float w, float h, float radius, bool topOnly = true);
        void Tip(const std::string& message);
        void                Header(bool maximizeHover, bool maximizePressed);
        void                ProjectsPage();
        bool                ProjectDialogOpen() const;
        bool                ProjectKeys() const;
        ImGuiID             PictureClick = 0;
        void                ProjectNavigation(const std::vector<const ProjectInfo*>& pinned,
                                              const std::vector<const ProjectInfo*>& recent);
        fs::path            MoveFocus;
        void                Card(const ProjectInfo& item, float x, float y, float width, float height);
        void ProjectMenu();
        void EngineChoices();
        void MenuHeading(const char* label, float width);
        bool MenuAction(const std::string& label,
                        Icon               icon,
                        float              width,
                        bool               enabled = true,
                        bool               match   = false,
                        bool               submenu = false);
        void Empty(float y, Icon icon, const std::string& title, const std::string& detail);
        void EnginesPage();
        void Downloads(float y);
        std::string         VersionField(float x, float y, float width, const Names& options);
        void                SetupPage();
        void                NewPage();
        void                SamplesPage();
        void                UpdatesPage();
        void                SettingsPage();
        void                BrowseProject(bool directory = false);
        void                Folder(std::string& field, std::function<void()> changed = {});
        std::optional<bool> Confirm(const char*        title,
                                    const std::string& explanation,
                                    const std::string& subject,
                                    const char*        action,
                                    bool               destructive = false);
        void                Notice();
        void                EndContent(float bottom, float padding = Style::ContentPad);

        void
        Choose(const std::string& initial, const char* title, PathPicker::Handler accept, const char* extension = "");
    };
} // namespace Kans::Hub
