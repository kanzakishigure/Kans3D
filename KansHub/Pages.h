#pragma once
#include <imgui.h>
#include <map>
#include "PageModel.h"

struct GLFWwindow;
namespace Kans::Hub
{
    constexpr ImU32 Ink = IM_COL32(231, 231, 234, 255), Muted = IM_COL32(179, 180, 190, 255),
                    Accent = IM_COL32(119, 184, 255, 255), Blue = IM_COL32(47, 123, 221, 255),
                    Surface = IM_COL32(39, 39, 43, 255), Line = IM_COL32(60, 60, 66, 255),
                    Quiet = IM_COL32(54, 54, 58, 255), Danger = IM_COL32(255, 153, 134, 255),
                    Selected = IM_COL32(35, 57, 85, 255), Dark = IM_COL32(20, 20, 23, 255);
    class Pages : public PageModel
    {
    public:
        Pages(GLFWwindow* window, const fs::path& resources, const fs::path& home, const std::string& publicKey);
        ~Pages();
        void  Draw(float scale, bool maximizeHover);
        bool  Redraw     = false;
        float Scale      = 1;
        bool  Compatible = true;

    private:
        GLFWwindow*           Window;
        std::function<void()> Command;
        bool                  ShowMenu = false;
        fs::path              Logo;
        ImFont *              Regular = nullptr, *Bold = nullptr;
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
        std::map<fs::path, Texture> Textures;
        ImVec2                      At(float x, float y) const;
        void Box(float x, float y, float w, float h, ImU32 color, float radius = 4, ImU32 border = 0);
        void Text(float              x,
                  float              y,
                  const std::string& value,
                  float              size       = 15,
                  ImU32              color      = Ink,
                  bool               bold       = false,
                  float              width      = 0,
                  bool               alignRight = false);
        bool Button(const char*        id,
                    float              x,
                    float              y,
                    float              width,
                    const std::string& label,
                    ImU32              color  = Quiet,
                    float              height = 34,
                    ImU32              ink    = Ink);
        bool Input(const char* id, float x, float y, float width, std::string& value, const char* hint = "");
        bool Picture(const fs::path& file, float x, float y, float w, float h, float radius);
        void Tip(const std::string& message);
        void Header(bool maximizeHover);
        void ProjectsPage();
        void Card(const ProjectInfo& item, float x, float y, float width, float height);
        void ProjectMenu();
        void EnginesPage();
        void Downloads(float y);
        void SetupPage();
        void NewPage();
        void SamplesPage();
        void UpdatesPage();
        void SettingsPage();
        void BrowseProject(bool directory = false);
        void Folder(std::string& field);
        void Notice();
        void EndContent(float bottom);
    };
} // namespace Kans::Hub
