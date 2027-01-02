#include "ContentBrowserPanel.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "Kans3D/Asset/Importer/Texture/TextureImporter.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "../../Debug/CaptureControls.h"
#include "FileDropTargets.h"
#include "KansEditorCore/Audio/AudioEditing.h"
#include "KansEditorCore/Audio/AudioSpatialEditing.h"
#include "KansEditorCore/Assets/EditorResources.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Docking/PanelFocus.h"
#include "Panels/Sprite/SpritePicturePlan.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Windows/EditorMenus.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/Widgets.h"

namespace Kans
{
    namespace fs = std::filesystem;
    using Browser::Entry;

    namespace
    {
        constexpr ImU32 ImportedColor     = IM_COL32(90, 200, 120, 255);
        constexpr ImU32 NotImportedColor  = IM_COL32(150, 150, 150, 255);
        constexpr ImVec4 WarningColor {0.95f, 0.75f, 0.30f, 1.0f};
        constexpr ImVec4 DangerColor {0.80f, 0.25f, 0.22f, 1.0f};

        fs::path Normal(const fs::path& path)
        {
            std::error_code error;
            auto            result = fs::weakly_canonical(path, error);
            return error ? path.lexically_normal() : result;
        }

        // Listings and source paths already start at absolute project or mount roots.
        std::string Key(const fs::path& path) { return path.lexically_normal().generic_u8string(); }

        std::string FormatSize(uint64_t bytes)
        {
            const char* units[] = {"B", "KB", "MB", "GB", "TB"};
            double      size    = double(bytes);
            int         unit    = 0;
            while (size >= 1024.0 && unit < 4)
                size /= 1024.0, ++unit;
            char text[32];
            std::snprintf(text, sizeof(text), unit ? "%.1f %s" : "%.0f %s", size, units[unit]);
            return text;
        }

        std::string FormatTime(fs::file_time_type time)
        {
            if (time == fs::file_time_type {})
                return "";
            const auto system = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                time - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            const std::time_t value = std::chrono::system_clock::to_time_t(system);
            std::tm           local {};
#ifdef _WIN32
            localtime_s(&local, &value);
#else
            localtime_r(&value, &local);
#endif
            char text[32];
            std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
            return text;
        }

        const char* ProductTypeName(AssetType type)
        {
            switch (type)
            {
                case AssetType::Texture:
                    return "Texture";
                case AssetType::Material:
                    return "Material";
                case AssetType::StaticMesh:
                case AssetType::Mesh:
                    return "Mesh";
                case AssetType::Model:
                    return "Model";
                case AssetType::Shader:
                    return "Shader";
                case AssetType::Scene:
                    return "Scene";
                default:
                    return "Asset";
            }
        }

        // `text` shortened with "..." to fit `width` pixels.
        bool IsTextFile(const std::string& extension)
        {
            static const char* const texts[] = {".txt",  ".md",   ".json", ".yaml", ".yml", ".xml", ".ini",
                                                ".csv",  ".glsl", ".vert", ".frag", ".comp", ".shaderprog",
                                                ".material", ".mtl", ".kans", ".lua", ".cs", ".h", ".cpp"};
            return std::find(std::begin(texts), std::end(texts), extension) != std::end(texts);
        }

        // Opens the system file manager at `path` (its folder for files).
        void Reveal(const fs::path& path)
        {
            std::error_code error;
            const auto      folder = fs::is_directory(path, error) ? path : path.parent_path();
            if (const auto launchError = EditorProcess::OpenInFileManager(folder))
                CLIENT_WARN_TAG("Content Browser", "{}", *launchError);
        }

        const ImporterRegistry& Importers()
        {
            static const ImporterRegistry registry = [] {
                auto created = CreateDefaultImporterRegistry();
                return std::holds_alternative<ImporterRegistry>(created) ? std::get<ImporterRegistry>(created) :
                                                                           ImporterRegistry {};
            }();
            return registry;
        }

        // Transparent icon button.
        bool IconButton(const char* icon, const char* tooltip, bool active = false, bool enabled = true)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::Colors().Selection : ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Colors().Hover);
            ImGui::BeginDisabled(!enabled);
            const bool clicked = ImGui::Button(icon, {ImGui::GetFrameHeight(), 0.0f});
            ImGui::EndDisabled();
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", tooltip);
            return clicked;
        }

        std::string Label(const char* icon, const char* text) { return std::string(icon) + "  " + text; }

        // Spaces at least `width` wide, leaving room in a label for an image.
        std::string IconSpace(float width)
        {
            std::string space = " ";
            while (ImGui::CalcTextSize(space.c_str()).x < width && space.size() < 64)
                space += ' ';
            return space;
        }

        // Files whose thumbnail is a rendered picture of their asset.
        bool IsRendered(const std::filesystem::path& file)
        {
            const auto extension = file.extension();
            return extension == ".prefab" || extension == ".material" || extension == ".vfxsystem" || extension == ".vfxemitter";
        }

        ImVec4 KindColor(Browser::AssetKind kind)
        {
            const auto& p = EditorTheme::Colors();
            switch (kind)
            {
                case Browser::AssetKind::Prefab:
                case Browser::AssetKind::Model:
                    return p.TypeModel;
                case Browser::AssetKind::Texture:
                    return p.TypeImage;
                case Browser::AssetKind::Material:
                    return p.TypeMaterial;
                case Browser::AssetKind::Shader:
                    return p.TypeShader;
                case Browser::AssetKind::Scene:
                    return p.TypeScene;
                case Browser::AssetKind::VolumeProfile:
                case Browser::AssetKind::AudioAttenuation:
                case Browser::AssetKind::AudioEvent:
                case Browser::AssetKind::AudioHRTF:
                case Browser::AssetKind::MusicSet:
                case Browser::AssetKind::Audio:
                    return p.TypeAudio;
                case Browser::AssetKind::Font:
                    return p.TypeFont;
                case Browser::AssetKind::StringTable:
                case Browser::AssetKind::UIStyle:
                case Browser::AssetKind::UI:
                    return p.TypeUI;
                case Browser::AssetKind::Timeline:
                case Browser::AssetKind::Video:
                    return p.TypeTimeline;
                case Browser::AssetKind::Action:
                case Browser::AssetKind::VFX:
                    return p.TypeAction;
                case Browser::AssetKind::RetargetProfile:
                case Browser::AssetKind::AnimationClip:
                case Browser::AssetKind::Expression:
                    return p.TypeExpression;
                case Browser::AssetKind::PhysicsMaterial:
                case Browser::AssetKind::Cloth:
                case Browser::AssetKind::Ragdoll:
                    return p.TypePhysics;
                default:
                    return p.TextDim;
            }
        }

        // A selected type beside the Filters button: a rounded chip in the type's colour with
        // its dot, name and an x that removes it (returns true when the x is clicked).
        float KindChipWidth(const char* name)
        {
            using EditorTheme::Px;
            return Px(10.0f) + Px(8.0f) + Px(6.0f) + ImGui::CalcTextSize(name).x + Px(6.0f) +
                   ImGui::CalcTextSize(ICON_FA_XMARK).x + Px(9.0f);
        }

        bool KindChip(const char* name, ImVec4 color)
        {
            using EditorTheme::Px;
            const float  dot   = Px(8.0f);
            const ImVec2 text  = ImGui::CalcTextSize(name);
            const ImVec2 cross = ImGui::CalcTextSize(ICON_FA_XMARK);
            const ImVec2 size {KindChipWidth(name), ImGui::GetFrameHeight()};
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool   clicked = ImGui::InvisibleButton(name, size);
            const bool   hovered = ImGui::IsItemHovered();
            if (hovered)
                ImGui::SetTooltip("Remove the %s filter", name);
            auto*        draw = ImGui::GetWindowDrawList();
            const ImVec4 fill {color.x, color.y, color.z, hovered ? 0.32f : 0.22f};
            draw->AddRectFilled(at, {at.x + size.x, at.y + size.y}, ImGui::GetColorU32(fill), size.y * 0.5f);
            draw->AddCircleFilled({at.x + Px(10.0f) + dot * 0.5f, at.y + size.y * 0.5f}, dot * 0.5f, ImGui::GetColorU32(color));
            const float textX = at.x + Px(10.0f) + dot + Px(6.0f);
            draw->AddText({textX, at.y + (size.y - text.y) * 0.5f}, ImGui::GetColorU32(EditorTheme::Colors().Text), name);
            draw->AddText({textX + text.x + Px(6.0f), at.y + (size.y - cross.y) * 0.5f},
                          ImGui::GetColorU32(hovered ? EditorTheme::Colors().Text : EditorTheme::Colors().TextDim),
                          ICON_FA_XMARK);
            return clicked;
        }

        // "+N": the chips that do not fit; opens the Filters dropdown.
        std::string OverflowLabel(int hidden) { return "+" + std::to_string(hidden); }
        float       OverflowChipWidth(int hidden)
        {
            return EditorTheme::Px(20.0f) + ImGui::CalcTextSize(OverflowLabel(hidden).c_str()).x;
        }

        bool OverflowChip(int hidden)
        {
            const std::string label = OverflowLabel(hidden);
            const ImVec2      size {OverflowChipWidth(hidden), ImGui::GetFrameHeight()};
            const ImVec2      at      = ImGui::GetCursorScreenPos();
            const bool        clicked = ImGui::InvisibleButton("##MoreTypes", size);
            const bool        hovered = ImGui::IsItemHovered();
            if (hovered)
                ImGui::SetTooltip("%d more selected %s", hidden, hidden == 1 ? "type" : "types");
            auto*        draw = ImGui::GetWindowDrawList();
            const ImVec2 text = ImGui::CalcTextSize(label.c_str());
            draw->AddRectFilled(at, {at.x + size.x, at.y + size.y},
                                ImGui::GetColorU32(hovered ? EditorTheme::Colors().Hover : EditorTheme::Colors().Raised),
                                size.y * 0.5f);
            draw->AddText({at.x + (size.x - text.x) * 0.5f, at.y + (size.y - text.y) * 0.5f},
                          ImGui::GetColorU32(EditorTheme::Colors().Text), label.c_str());
            return clicked;
        }

        // A row of the Filters dropdown: checkbox, type colour dot and name. The whole row
        // toggles and the dropdown stays open.
        bool KindCheckRow(const char* name, ImVec4 color, bool checked, float width)
        {
            using EditorTheme::Px;
            const float  height = ImGui::GetFrameHeight();
            const ImVec2 at     = ImGui::GetCursorScreenPos();
            const bool   clicked =
                ImGui::Selectable("##type", false, ImGuiSelectableFlags_NoAutoClosePopups, {width, height});
            auto*        draw = ImGui::GetWindowDrawList();
            const float  box  = ImGui::GetFontSize();
            const ImVec2 boxMin {at.x + Px(4.0f), at.y + (height - box) * 0.5f};
            const ImVec2 boxMax {boxMin.x + box, boxMin.y + box};
            draw->AddRectFilled(boxMin, boxMax,
                                ImGui::GetColorU32(checked ? ImGui::GetStyleColorVec4(ImGuiCol_CheckMark) :
                                                             ImGui::GetStyleColorVec4(ImGuiCol_FrameBg)),
                                ImGui::GetStyle().FrameRounding);
            if (checked)
            {
                const float pad = std::max(1.0f, box / 6.0f);
                ImGui::RenderCheckMark(draw, {boxMin.x + pad, boxMin.y + pad}, ImGui::GetColorU32(EditorTheme::Colors().Panel),
                                       box - pad * 2.0f);
            }
            const float dot = Px(8.0f);
            draw->AddCircleFilled({boxMax.x + Px(10.0f) + dot * 0.5f, at.y + height * 0.5f}, dot * 0.5f,
                                  ImGui::GetColorU32(color));
            const ImVec2 text = ImGui::CalcTextSize(name);
            draw->AddText({boxMax.x + Px(10.0f) + dot + Px(6.0f), at.y + (height - text.y) * 0.5f},
                          ImGui::GetColorU32(EditorTheme::Colors().Text), name);
            return clicked;
        }
    } // namespace

    // ====================================================================== setup

    ContentBrowserPanel::ContentBrowserPanel()
    {
        m_Operations.SkippedLink = [this](const fs::path& path) {
            if (m_ReportError)
                m_ReportError("Skipped link while copying: " + path.u8string());
        };
        m_Root    = Normal(KansFileSystem::GetAssetFolder());
        m_Current = m_Root;
    }

    void ContentBrowserPanel::SyncMounts()
    {
        // RefreshSources can change mounts without rebinding the panel.
        if (!m_Service || m_ServiceMounts == m_Service->GetContentMounts())
            return;
        m_ServiceMounts = m_Service->GetContentMounts();
        m_Mounts.clear();
        for (const auto& [prefix, directory] : m_ServiceMounts)
            m_Mounts.emplace(prefix, Normal(directory));
        Refresh();
    }

    void ContentBrowserPanel::Bind(EditorAssetImportService* service)
    {
        if (!m_MoveItems.empty() || !m_ExtensionItem.empty())
            CORE_WARN("The project changed. The pending move or rename was cancelled.");
        m_MoveItems.clear();
        m_RelatedFiles.clear();
        m_ExtensionItem.clear();
        m_Service = service;
        m_ServiceMounts.clear();
        m_Mounts.clear();
        SyncMounts();
        m_Operations.SetService(service);
        if (service)
        {
            m_Root = m_Operations.AssetRoot(); // Already weakly canonical.
            const auto saved = m_SavedDirectory.empty() ? m_Root : Normal(m_Root / fs::u8path(m_SavedDirectory));
            std::error_code error;
            m_Current = Browser::IsWithin(saved, m_Root) && fs::is_directory(saved, error) ? saved : m_Root;
        }
        else
        {
            m_Root.clear();
            m_Current.clear();
        }
        m_Back.clear();
        m_Forward.clear();
        m_Selection.Clear();
        m_FolderSelection.Clear();
        m_RevealCurrent = true;
        m_Registry.reset();
        Refresh();
    }

    void ContentBrowserPanel::Refresh()
    {
        m_Cache.Invalidate();
        m_SourcesDirty = true;
    }

    void ContentBrowserPanel::RefreshAll()
    {
        Refresh();
        if (m_Service)
        {
            auto result = m_Service->RefreshSources();
            if (const auto* failure = std::get_if<AssetError>(&result))
                Report(*failure);
        }
        // After the rescan, so the products refresh from the sources as they are now.
        if (m_RefreshProducts)
            m_RefreshProducts();
    }

    void ContentBrowserPanel::InstallSettingsHandler()
    {
        m_Settings.Install(
            "KansContentBrowser",
            [this](const char* key, const char* value) {
                const std::string name(key);
                if (name == "View")
                    m_View = std::atoi(value) == 1 ? View::List : View::Grid;
                else if (name == "CurrentOnly")
                    m_CurrentOnly = std::atoi(value) != 0;
                else if (name == "IconSize")
                    m_IconSize = std::clamp(float(std::atof(value)), 48.0f, 192.0f);
                else if (name == "Sort")
                    m_SortKey = Browser::SortKey(std::clamp(std::atoi(value), 0, 3));
                else if (name == "Ascending")
                    m_Ascending = std::atoi(value) != 0;
                else if (name == "Preview")
                    m_ShowPreview = std::atoi(value) != 0;
                else if (name == "Directory")
                {
                    // imgui.ini is read on the first frame, after Bind() chose the root.
                    m_SavedDirectory = value;
                    std::error_code error;
                    if (m_Root.empty())
                        return;
                    const auto      saved = Normal(m_Root / fs::u8path(m_SavedDirectory));
                    if (*value && Browser::IsWithin(saved, m_Root) && fs::is_directory(saved, error))
                    {
                        m_Current       = saved;
                        m_RevealCurrent = true;
                    }
                }
                else if (name == "Favorite" && *value)
                    m_Favorites.push_back(value);
            },
            [this](ImGuiTextBuffer& buffer) {
                buffer.appendf("View=%d\nIconSize=%.0f\nSort=%d\nAscending=%d\nPreview=%d\n",
                               m_View == View::List ? 1 : 0,
                               m_IconSize,
                               int(m_SortKey),
                               m_Ascending ? 1 : 0,
                               m_ShowPreview ? 1 : 0);
                const auto relative = m_Current.lexically_relative(m_Root).generic_u8string();
                buffer.appendf("CurrentOnly=%d\n", int(m_CurrentOnly));
                buffer.appendf("Directory=%s\n", relative == "." ? "" : relative.c_str());
                for (const auto& favorite : m_Favorites)
                    buffer.appendf("Favorite=%s\n", favorite.c_str());
            });
    }

    void ContentBrowserPanel::UninstallSettingsHandler() { m_Settings.Detach(); }

    // ====================================================================== data

    fs::path ContentBrowserPanel::NavigationRoot(const fs::path& file) const
    {
        if (Browser::IsWithin(file, m_Root))
            return m_Root;
        if (m_Service)
            for (const auto& [prefix, directory] : m_Mounts)
                if (Browser::IsWithin(file, directory))
                    return directory;
        return {};
    }

    void ContentBrowserPanel::Navigate(const fs::path& directory, bool record)
    {
        const auto target = Normal(directory);
        if (target == m_Current || NavigationRoot(target).empty())
            return;
        CommitRename();
        if (record)
        {
            m_Back.push_back(m_Current);
            m_Forward.clear();
        }
        m_Current = target;
        m_Selection.Clear();
        m_FolderSelection.Clear();
        m_RevealCurrent = true;
    }

    void ContentBrowserPanel::GoBack()
    {
        if (m_Back.empty())
            return;
        m_Forward.push_back(m_Current);
        const auto target = m_Back.back();
        m_Back.pop_back();
        Navigate(target, false);
    }

    void ContentBrowserPanel::GoForward()
    {
        if (m_Forward.empty())
            return;
        m_Back.push_back(m_Current);
        const auto target = m_Forward.back();
        m_Forward.pop_back();
        Navigate(target, false);
    }

    ContentBrowserPanel::StartupSources ContentBrowserPanel::PrepareSources(
        Project& project, const AssetRegistry& registry, const std::vector<SourceAssetMetadata>& sources,
        const std::vector<EditorAssetChoice>& choices)
    {
        StartupSources ready;
        std::unordered_map<SourceAssetID, size_t> counts;
        registry.ForEachProduct(EditorAssetTarget, [&](const auto& record) {
            if (!record.IsMeshAlias())
                ++counts[record.Metadata.assetID.GetSourceID()];
        });
        for (const auto& source : sources)
            if (source.Exists)
                ready.Files.emplace(Key(project.ResolveSourcePath(source.Path)),
                                    SourceStatus {source, counts[source.sourceAssetID]});
        for (const auto& choice : choices)
        {
            ready.Names.emplace(choice.ID, choice.Name);
            if (choice.Type == AssetType::Sprite)
                ready.Sprites.emplace(choice.ID, choice.SourcePath);
        }
        return ready;
    }

    void ContentBrowserPanel::ApplySources(StartupSources sources, Ref<const AssetRegistry> registry)
    {
        m_Sources           = std::move(sources.Files);
        m_ProductNames      = std::move(sources.Names);
        m_SpriteFiles       = std::move(sources.Sprites);
        m_Registry          = std::move(registry);
        m_SourcesGeneration = m_Cache.Generation();
        m_SourcesTime       = ImGui::GetTime();
        m_SourcesDirty      = false;
    }

    void ContentBrowserPanel::UpdateSources(bool force)
    {
        KANS_PROFILE_SCOPE("Content browser source refresh");
        if (!m_Service)
            return;
        auto       registry        = m_Service->GetRuntimeAssetRegistry();
        const bool registryChanged = registry != m_Registry;
        const bool listingChanged  = m_Cache.Generation() != m_SourcesGeneration;
        const double now           = ImGui::GetTime();
        if (!force && !m_SourcesDirty && !registryChanged && !listingChanged && now - m_SourcesTime < 2.0)
            return;
        m_SourcesDirty      = false;
        m_SourcesGeneration = m_Cache.Generation();
        m_SourcesTime       = now;
        m_Registry          = registry;

        m_Sources.clear();
        auto sources = m_Service->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (source.Exists)
                {
                    // Use the same canonical root as directory listings, even when the service
                    // was bound through an alias. Plugin assets have their own physical roots.
                    const auto path = source.Path.ToString().rfind("Plugins/", 0) == 0 ?
                                          m_Service->ResolveSourcePath(source.Path) :
                                          m_Root / source.Path.GetPath();
                    m_Sources[Key(path)] = {source, 0};
                }
        if (m_Registry && !m_Sources.empty())
        {
            std::unordered_map<SourceAssetID, size_t> products;
            m_Registry->ForEachProduct(EditorAssetTarget, [&](const auto& record) {
                if (!record.IsMeshAlias())
                    ++products[record.Metadata.assetID.GetSourceID()];
            });
            for (auto& [path, status] : m_Sources)
                if (const auto found = products.find(status.Source.sourceAssetID); found != products.end())
                    status.Products = found->second;
        }
    }

    const ContentBrowserPanel::SourceStatus* ContentBrowserPanel::StatusOf(const fs::path& file) const
    {
        const auto found = m_Sources.find(Key(file));
        return found == m_Sources.end() ? nullptr : &found->second;
    }

    bool ContentBrowserPanel::CanImport(const fs::path& file) const { return Importers().Supports(file); }

    void ContentBrowserPanel::RebuildVisible()
    {
        const bool searching = m_Filter.IsActive();
        std::vector<fs::path> roots {m_Current};
        if (searching && !m_CurrentOnly)
        {
            roots.front() = m_Root;
            if (m_Service)
                for (const auto& [prefix, directory] : m_Mounts)
                    roots.push_back(directory);
        }

        // Poll even collapsed branches, at the cache's cadence. A changed generation
        // invalidates the directory set too (a subtree may have appeared or gone).
        const auto now = std::chrono::steady_clock::now();
        if (now >= m_NextCheck && roots == m_SearchRoots && m_ListedGeneration == m_Cache.Generation())
        {
            for (const auto& directory : m_SearchDirectories)
                m_Cache.List(directory);
            m_NextCheck = now + std::chrono::milliseconds(500);
        }
        const bool changed = roots != m_SearchRoots || searching != m_ListedFilter.IsActive() ||
                             m_ListedGeneration != m_Cache.Generation();
        const bool sort = m_ListedSort != m_SortKey || m_ListedAscending != m_Ascending;
        if (!changed && !sort && m_Filter.Text == m_ListedFilter.Text && m_Filter.Narrowed == m_ListedFilter.Narrowed &&
            std::equal(std::begin(m_Filter.Kinds), std::end(m_Filter.Kinds), std::begin(m_ListedFilter.Kinds)))
            return;

        ++m_Rebuilds;
        // A result selection in the current folder wins on clear. Otherwise
        // restore what was selected before filtering, dropping deleted items.
        if (searching && !m_ListedFilter.IsActive())
            m_FolderSelection = m_Selection;
        if (changed)
        {
            m_SearchRoots = roots;
            m_SearchDirectories.clear();
            m_Library.clear();
            std::set<fs::path> visited;
            while (!roots.empty())
            {
                const auto directory = roots.back();
                roots.pop_back();
                if (!visited.insert(Normal(directory)).second)
                    continue;
                m_SearchDirectories.push_back(directory);
                for (const auto& entry : m_Cache.List(directory))
                    if (searching && entry.Directory)
                        roots.push_back(entry.Path);
                    else
                        m_Library.push_back(entry);
            }
            m_ListedGeneration = m_Cache.Generation();
            m_NextCheck = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        }
        if (changed || sort)
            Browser::SortEntries(m_Library, m_SortKey, m_Ascending);
        m_Visible.clear();
        if (m_Draft)
            m_Visible.push_back({m_Renaming, m_Renaming.filename().u8string(), m_Draft->Extension, false,
                                 Browser::KindOf(m_Renaming, false)});
        for (const auto& entry : m_Library)
            if (m_Filter.Matches(entry))
                m_Visible.push_back(entry);

        // Retain builds a set. Feed it only selected paths, not the whole library per keystroke.
        if (!m_Selection.Empty())
        {
            std::vector<fs::path> retained;
            for (const auto& entry : m_Visible)
                if (m_Selection.Contains(entry.Path))
                    retained.push_back(entry.Path);
            m_Selection.Retain(retained);
        }
        if (!searching && m_ListedFilter.IsActive() && m_Selection.Empty())
        {
            m_Selection = m_FolderSelection;
            m_Selection.Retain(VisiblePaths());
        }
        m_ListedFilter = m_Filter;
        m_ListedSort = m_SortKey;
        m_ListedAscending = m_Ascending;
    }

    std::string ContentBrowserPanel::FolderLabel(const fs::path& file) const
    {
        const auto root = NavigationRoot(file);
        std::string label = root.filename().u8string();
        if (m_Service)
            for (const auto& [prefix, directory] : m_Mounts)
                if (directory == root)
                    label = prefix;
        const auto relative = file.parent_path().lexically_relative(root);
        return relative == "." ? label : label + "/" + relative.generic_u8string();
    }

    std::vector<fs::path> ContentBrowserPanel::VisiblePaths() const
    {
        std::vector<fs::path> paths;
        paths.reserve(m_Visible.size());
        for (const auto& entry : m_Visible)
            paths.push_back(entry.Path);
        return paths;
    }

    std::vector<fs::path> ContentBrowserPanel::Targets(const fs::path& clicked) const
    {
        if (m_Selection.Size() > 1 && m_Selection.Contains(clicked))
            return m_Selection.Ordered(VisiblePaths());
        return {clicked};
    }

    // ====================================================================== frame

    std::optional<ProgressPopupHost> ContentBrowserPanel::GetProgressHost() const
    {
        if (m_ProgressHostFrame != ImGui::GetFrameCount())
            return std::nullopt;
        return m_ProgressHost;
    }

    void ContentBrowserPanel::onImGuiRender()
    {
        // The whole window until the status bar is drawn, which then trims it.
        m_ProgressHost      = {ImGui::GetCurrentWindow()->InnerRect, ImGui::GetWindowViewport()->ID};
        m_ProgressHostFrame = ImGui::GetFrameCount();
        if (m_Root.empty())
        {
            ImGui::TextDisabled("No project is open.");
            return;
        }
        if (m_FocusRequested)
        {
            ImGui::SetWindowFocus(); // Brings a docked tab to the front.
            m_FocusRequested = false;
        }
        SyncMounts();
        m_Thumbnails.Update();
        std::error_code error;
        if (std::chrono::steady_clock::now() >= m_NextCheck && !fs::is_directory(m_Current, error))
            m_Current = m_Root;

        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && m_Renaming.empty() &&
            !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        {
            if (ImGui::IsMouseClicked(3))
                GoBack();
            if (ImGui::IsMouseClicked(4))
                GoForward();
        }

        DrawToolbar();
        m_FilterRow.MenuOpen = false;
        DrawFilterRow();
        RebuildVisible();
        UpdateSources(false);
        const ImGuiTableFlags flags   = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV;
        // The preview steps aside when the panel is too narrow for three columns.
        const bool            preview = m_ShowPreview && ImGui::GetContentRegionAvail().x >= EditorTheme::Px(720.0f);
        const int             columns = preview ? 3 : 2;
        const float           status  = ImGui::GetFrameHeight();
        // Children in table cells size against the window, not the cell: give them the height.
        m_ColumnHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - status - ImGui::GetStyle().ItemSpacing.y);
        if (ImGui::BeginTable("##BrowserLayout", columns, flags, {0.0f, m_ColumnHeight}))
        {
            m_ColumnHeight -= 2.0f * ImGui::GetStyle().CellPadding.y; // Cells pad their content.
            ImGui::TableSetupColumn("Folders", ImGuiTableColumnFlags_WidthFixed, 210.0f);
            ImGui::TableSetupColumn("Items", ImGuiTableColumnFlags_WidthStretch);
            if (preview)
                ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthFixed, 280.0f);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::BeginChild("##Tree", {0, m_ColumnHeight});
            DrawTree();
            ImGui::EndChild();
            ImGui::TableSetColumnIndex(1);
            DrawItems();
            if (preview)
            {
                ImGui::TableSetColumnIndex(2);
                ImGui::BeginChild("##Preview", {0, m_ColumnHeight}, ImGuiChildFlags_AlwaysUseWindowPadding);
                DrawPreview();
                ImGui::EndChild();
            }
            ImGui::EndTable();
        }
        DrawStatusBar();
        DrawContextMenus();
        DrawPrefabDialog();
        DrawDeleteDialog();
        DrawExtensionDialog();
        DrawMoveDialog();
        DrawPictureDialog();
        if (DrawAnimationDialog && DrawAnimationDialog())
            DrawAnimationDialog = {};
        DrawNewAssetChoice();
    }

    void ContentBrowserPanel::DrawDragTooltip()
    {
        const ImGuiPayload* payload = ImGui::GetDragDropPayload();
        if (!payload || !payload->IsDataType("asset_payload"))
        {
            m_Dragging = false;
            return;
        }
        if (!m_Dragging || !payload->Data || payload->DataSize <= 0 ||
            (GImGui->DragDropAcceptFlagsCurr & ImGuiDragDropFlags_AcceptNoPreviewTooltip))
            return;
        const std::string text(static_cast<const char*>(payload->Data), size_t(payload->DataSize));
        const fs::path    dragged = fs::u8path(text);
        ImGui::BeginTooltip();
        if (m_DragItems.size() > 1)
            ImGui::Text("%s  %zu items", ICON_FA_CLONE, m_DragItems.size());
        else
        {
            std::error_code error;
            if (dragged.extension() == ".prefab")
            {
                Entry entry;
                entry.Path = dragged;
                entry.Kind = Browser::AssetKind::Prefab;
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float side = EditorTheme::Px(72);
                DrawIcon(entry, at, {at.x + side, at.y + side});
                ImGui::Dummy({side, side});
                ImGui::SameLine();
            }
            ImGui::Text("%s  %s", fs::is_directory(dragged, error) ? ICON_FA_FOLDER : ICON_FA_FILE,
                        dragged.filename().u8string().c_str());
        }
        ImGui::EndTooltip();
    }

    // ---------------------------------------------------------------------- toolbar

    void ContentBrowserPanel::DrawToolbar()
    {
        using EditorTheme::Px;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {Px(3.0f), Px(4.0f)});
        // Create and import: the main actions, as text buttons.
        if (Widgets::TextButton(
                ICON_FA_PLUS, "Add", "Create in this folder", false, !m_Service || !m_Service->IsReadOnly(m_Current)))
            ImGui::OpenPopup("##Add");
        {
            // Below its button, or above it where it does not fit; it scrolls when neither side is high enough.
            const auto*  viewport = ImGui::GetWindowViewport();
            const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            const float  above  = low.y - viewport->WorkPos.y;
            const float  below  = viewport->WorkPos.y + viewport->WorkSize.y - high.y;
            const float  height = (NewAssets.size() + 1) * ImGui::GetTextLineHeightWithSpacing() +
                                 2 * ImGui::GetStyle().WindowPadding.y;
            const bool   down   = height <= below || below >= above;
            ImGui::SetNextWindowPos({low.x, down ? high.y : low.y}, ImGuiCond_Always, {0, down ? 0.0f : 1.0f});
            ImGui::SetNextWindowSizeConstraints({0, 0}, {FLT_MAX, std::max(down ? below : above, Px(60.0f))});
        }
        if (ImGui::BeginPopup("##Add"))
        {
            DrawNewAssets(m_Current);
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        // Imports the selected source files (or reimports them).
        std::vector<fs::path> importable;
        for (const auto& item : m_Selection.Items())
            if (CanImport(item))
                importable.push_back(item);
        ImGui::BeginDisabled(importable.empty() || !m_Import);
        if (Widgets::TextButton(ICON_FA_DOWNLOAD, "Import",
                                importable.empty() ? "Select source files to import" : "Import the selected source files"))
            m_Import(importable);
        ImGui::EndDisabled();
        ImGui::SameLine(0, Px(12.0f));

        if (IconButton(ICON_FA_ARROW_LEFT, "Back (Alt+Left, Mouse Back)", false, !m_Back.empty()))
            GoBack();
        ImGui::SameLine();
        if (IconButton(ICON_FA_ARROW_RIGHT, "Forward (Alt+Right, Mouse Forward)", false, !m_Forward.empty()))
            GoForward();
        ImGui::SameLine();
        if (IconButton(ICON_FA_ARROW_UP, "Parent folder (Backspace)", false, m_Current != m_Root))
            Navigate(m_Current == NavigationRoot(m_Current) ? m_Root : m_Current.parent_path());
        ImGui::SameLine();
        if (IconButton(ICON_FA_ROTATE_RIGHT, "Refresh: rescan the source files, then refresh the published products"))
            RefreshAll();
        ImGui::SameLine(0, Px(8.0f));

        // Breadcrumbs take the rest, up to the view menu.
        const float menu = ImGui::GetFrameHeight();
        DrawBreadcrumbs(std::max(Px(80.0f), ImGui::GetContentRegionAvail().x - menu - Px(8.0f)));
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - menu));
        if (IconButton(ICON_FA_GEAR, "View options"))
            ImGui::OpenPopup("##ViewMenu");
        if (ImGui::BeginPopup("##ViewMenu"))
        {
            if (ImGui::MenuItem(Label(ICON_FA_TABLE_CELLS_LARGE, "Grid").c_str(), nullptr, m_View == View::Grid))
                m_View = View::Grid;
            if (ImGui::MenuItem(Label(ICON_FA_LIST, "List").c_str(), nullptr, m_View == View::List))
                m_View = View::List;
            if (m_View == View::Grid)
            {
                ImGui::SetNextItemWidth(Px(160.0f));
                ImGui::SliderFloat("Icon size", &m_IconSize, 48.0f, 192.0f, "%.0f px");
            }
            ImGui::Separator();
            if (ImGui::BeginMenu(Label(ICON_FA_ARROW_DOWN_A_Z, "Sort by").c_str()))
            {
                const char* keys[] = {"Name", "Type", "Size", "Date modified"};
                for (int i = 0; i < 4; ++i)
                    if (ImGui::MenuItem(keys[i], nullptr, int(m_SortKey) == i))
                        m_SortKey = Browser::SortKey(i);
                ImGui::Separator();
                if (ImGui::MenuItem("Ascending", nullptr, m_Ascending))
                    m_Ascending = true;
                if (ImGui::MenuItem("Descending", nullptr, !m_Ascending))
                    m_Ascending = false;
                ImGui::EndMenu();
            }
            ImGui::Separator();
            ImGui::MenuItem(Label(ICON_FA_TABLE_COLUMNS, "Preview pane").c_str(), nullptr, &m_ShowPreview);
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
    }

    void ContentBrowserPanel::DrawFilterRow()
    {
        using EditorTheme::Px;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float  right = start.x + ImGui::GetContentRegionAvail().x;
        if (Widgets::TextButton(ICON_FA_FOLDER_OPEN, m_CurrentOnly ? "Current Folder" : "All Assets",
                                m_CurrentOnly ? "Search all assets" : "Search this folder and its subfolders", m_CurrentOnly))
        {
            m_CurrentOnly = !m_CurrentOnly;
            ImGui::MarkIniSettingsDirty();
        }
        m_FilterRow.ScopeMin = ImGui::GetItemRectMin();
        m_FilterRow.ScopeMax = ImGui::GetItemRectMax();
        ImRect row {m_FilterRow.ScopeMin, m_FilterRow.ScopeMax};
        ImGui::SameLine(0, Px(10.0f));
        // Leave room for Filters, the overflow chip and reset even in a narrow drawer.
        const float available = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(std::clamp(available - Px(215.0f), Px(40.0f), Px(240.0f)));
        if (ImGui::InputTextWithHint("##search", ICON_FA_MAGNIFYING_GLASS "  Search", m_Search.data(), m_Search.size()))
            m_Filter.Text = m_Search.data();
        row.Add(ImRect {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()});

        // One Filters button; the selected types follow it as chips.
        const auto selected = m_Filter.SelectedTypes();
        ImGui::SameLine(0, Px(10.0f));
        const bool openMenu = Widgets::TextButton(ICON_FA_FILTER, "Filters", "Filter by asset type", !selected.empty(), true);
        const ImRect button {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        row.Add(button);
        m_FilterRow.ButtonMin = button.Min;
        m_FilterRow.ButtonMax = button.Max;

        // Chips sit centred on the button's line; the reset button keeps its place at the end.
        const float spacing = Px(4.0f);
        const float reset   = selected.empty() ? 0.0f : Px(6.0f) + ImGui::GetFrameHeight();
        const float chipY   = button.Min.y + (button.GetHeight() - ImGui::GetFrameHeight()) * 0.5f;
        std::vector<float> widths;
        for (const auto kind : selected)
            widths.push_back(KindChipWidth(Browser::KindName(kind)));
        const auto layout = Browser::LayoutChipRow(widths, std::max(0.0f, right - button.Max.x - reset), spacing,
                                                   [](int hidden) { return OverflowChipWidth(hidden); });
        bool                            openFromChip = false;
        std::optional<Browser::AssetKind> removed;
        float                           x = button.Max.x;
        for (int i = 0; i < layout.Visible; ++i)
        {
            ImGui::SetCursorScreenPos({x + spacing, chipY});
            ImGui::PushID(int(selected[i]));
            if (KindChip(Browser::KindName(selected[i]), KindColor(selected[i])))
                removed = selected[i];
            ImGui::PopID();
            row.Add(ImRect {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()});
            x = ImGui::GetItemRectMax().x;
        }
        if (layout.OverflowChip)
        {
            ImGui::SetCursorScreenPos({x + spacing, chipY});
            openFromChip            = OverflowChip(layout.Overflow);
            m_FilterRow.OverflowMin = ImGui::GetItemRectMin();
            m_FilterRow.OverflowMax = ImGui::GetItemRectMax();
            row.Add(ImRect {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()});
            x = ImGui::GetItemRectMax().x;
        }
        if (!selected.empty())
        {
            ImGui::SetCursorScreenPos({x + Px(6.0f), button.Min.y + (button.GetHeight() - ImGui::GetFrameHeight()) * 0.5f});
            if (IconButton(ICON_FA_XMARK, "Show every type"))
                m_Filter.ShowAllTypes();
            row.Add(ImRect {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()});
        }
        // The next row starts below the tallest item, whatever the chips did.
        ImGui::SetCursorScreenPos(start);
        ImGui::Dummy({0.0f, row.Max.y - start.y});
        if (removed)
            m_Filter.TogglePill(*removed);
        m_FilterRow.RowMin   = row.Min;
        m_FilterRow.RowMax   = row.Max;
        m_FilterRow.Chips    = layout.Visible;
        m_FilterRow.Overflow = layout.OverflowChip ? layout.Overflow : 0;
        if (!layout.OverflowChip)
            m_FilterRow.OverflowMin = m_FilterRow.OverflowMax = {};

        if (openMenu || openFromChip)
        {
            ImGui::OpenPopup("##TypeFilters");
            ImGui::SetNextWindowPos({button.Min.x, button.Max.y + Px(2.0f)});
        }
        DrawTypeFilterMenu();
    }

    void ContentBrowserPanel::DrawTypeFilterMenu()
    {
        using EditorTheme::Px;
        m_FilterRow.MenuRows.clear();
        // The list stays under the Filters button and scrolls when the types outgrow the space there.
        const auto* viewport = ImGui::GetMainViewport();
        const float room     = viewport->WorkPos.y + viewport->WorkSize.y - m_FilterRow.ButtonMax.y - Px(8.0f);
        ImGui::SetNextWindowSizeConstraints({0.0f, 0.0f}, {FLT_MAX, std::max(room, Px(120.0f))});
        if (!ImGui::BeginPopup("##TypeFilters"))
            return;
        float width = Px(160.0f);
        for (int i = 1; i < Browser::AssetKindCount; ++i)
            width = std::max(width, ImGui::GetFontSize() + Px(30.0f) + ImGui::CalcTextSize(Browser::KindName(Browser::AssetKind(i))).x +
                                        Px(16.0f));
        // Both leave no type selected, which shows every type.
        const bool any = !m_Filter.ShowsAllTypes();
        ImGui::BeginDisabled(!any);
        if (ImGui::SmallButton("Select all"))
            m_Filter.SelectAllTypes();
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear"))
            m_Filter.ShowAllTypes();
        m_FilterRow.ClearCenter = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()).GetCenter();
        ImGui::EndDisabled();
        ImGui::Separator();
        for (int i = 1; i < Browser::AssetKindCount; ++i)
        {
            const auto kind = Browser::AssetKind(i);
            ImGui::PushID(i);
            if (KindCheckRow(Browser::KindName(kind), KindColor(kind), m_Filter.IsTypeSelected(kind), width))
                m_Filter.TogglePill(kind);
            m_FilterRow.MenuRows.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()).GetCenter());
            ImGui::PopID();
        }
        m_FilterRow.MenuOpen = true;
        m_FilterRow.MenuMin  = ImGui::GetWindowPos();
        m_FilterRow.MenuMax  = ImGui::GetCurrentWindow()->Rect().Max;
        ImGui::EndPopup();
    }

    void ContentBrowserPanel::DrawStatusBar()
    {
        size_t folders = 0;
        if (!m_Filter.IsActive())
            for (const auto& entry : m_Visible)
                folders += entry.Directory;
        std::string text = std::to_string(m_Visible.size() - folders) + " items";
        if (folders)
            text += ", " + std::to_string(folders) + (folders == 1 ? " folder" : " folders");
        if (!m_Selection.Empty())
            text += "  |  " + std::to_string(m_Selection.Size()) + " selected";
        m_ProgressHost.Rect.Max.y = ImGui::GetCursorScreenPos().y; // The popup sits above the status bar.
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", text.c_str());
        // What runs in the background, on the right; the progress popup has the details.
        if (m_Progress)
            if (const auto status = ProgressUI::StatusText(m_Progress->Tasks()); !status.empty())
            {
                const std::string running = ICON_FA_SPINNER "  " + status;
                const float       right   = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
                ImGui::SameLine();
                const float left = ImGui::GetCursorPosX();
                // Long details are cut at the panel's edge.
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float  w  = std::min(ImGui::CalcTextSize(running.c_str()).x, right - left);
                ImGui::SetCursorPosX(std::max(left, right - w));
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Accent);
                const ImVec2 min = ImGui::GetCursorScreenPos();
                ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                                          {min.x, at.y + ImGui::GetStyle().FramePadding.y},
                                          {min.x + w, at.y + ImGui::GetFrameHeight()},
                                          min.x + w,
                                          running.c_str(),
                                          nullptr,
                                          nullptr);
                ImGui::PopStyleColor();
                ImGui::Dummy({w, ImGui::GetFrameHeight()});
            }
    }

    void ContentBrowserPanel::DrawBreadcrumbs(float width)
    {
        const auto            root      = NavigationRoot(m_Current);
        std::vector<fs::path> segments  = {root};
        std::string           rootLabel = root.filename().u8string();
        if (m_Service)
            for (const auto& [prefix, directory] : m_Mounts)
                if (directory == root)
                    rootLabel = prefix;
        for (const auto& part : m_Current.lexically_relative(root))
            if (part != ".")
                segments.push_back(segments.back() / part);
        const auto name = [&](size_t i) {
            return i == 0 ? std::string(ICON_FA_HOUSE " ") + rootLabel : segments[i].filename().u8string();
        };
        // Hide leading folders (after the root) until the rest fits.
        const float separator = ImGui::CalcTextSize(">").x + 10.0f;
        float       total     = 0.0f;
        std::vector<float> widths;
        for (size_t i = 0; i < segments.size(); ++i)
        {
            widths.push_back(ImGui::CalcTextSize(name(i).c_str()).x + 12.0f + separator);
            total += widths.back();
        }
        size_t hidden = 0;
        while (total > width && hidden + 2 < segments.size())
            total -= widths[1 + hidden++];

        ImGui::BeginGroup();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        for (size_t i = 0; i < segments.size(); ++i)
        {
            if (i >= 1 && i <= hidden)
            {
                if (i == 1)
                {
                    ImGui::SameLine(0, 2.0f);
                    if (ImGui::Button("..."))
                        ImGui::OpenPopup("##HiddenCrumbs");
                    if (ImGui::BeginPopup("##HiddenCrumbs"))
                    {
                        for (size_t h = 1; h <= hidden; ++h)
                            if (ImGui::MenuItem(name(h).c_str()))
                                Navigate(segments[h]);
                        ImGui::EndPopup();
                    }
                }
                continue;
            }
            if (i > 0)
                ImGui::SameLine(0, 0);
            ImGui::PushID(int(i));
            const bool last = i + 1 == segments.size();
            if (last)
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Text);
            if (ImGui::Button(name(i).c_str()) && !last)
                Navigate(segments[i]);
            if (last)
                ImGui::PopStyleColor();
            AcceptDrop(segments[i]);
            // Each segment's subfolders, one click away.
            if (m_Cache.HasSubdirectories(segments[i]))
            {
                ImGui::SameLine(0, 0);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextDim);
                if (ImGui::Button(ICON_FA_CHEVRON_RIGHT "##sub"))
                    ImGui::OpenPopup("##Subfolders");
                ImGui::PopStyleColor();
                if (ImGui::BeginPopup("##Subfolders"))
                {
                    for (const auto& entry : m_Cache.List(segments[i]))
                        if (entry.Directory &&
                            ImGui::MenuItem(Label(ICON_FA_FOLDER, entry.Name.c_str()).c_str(), nullptr,
                                            i + 1 < segments.size() && entry.Path == segments[i + 1]))
                            Navigate(entry.Path);
                    ImGui::EndPopup();
                }
            }
            ImGui::PopID();
        }
        ImGui::PopStyleColor();
        ImGui::EndGroup();
    }

    // ---------------------------------------------------------------------- tree

    void ContentBrowserPanel::DrawTree()
    {
        const auto section = [](const char* title) {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextDim);
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
            ImGui::TextUnformatted(title);
            ImGui::PopFont();
            ImGui::PopStyleColor();
        };
        if (!m_Favorites.empty())
        {
            section("FAVORITES");
            std::string remove;
            for (const auto& favorite : m_Favorites)
            {
                const auto path = Normal(m_Root / fs::u8path(favorite));
                std::error_code error;
                if (!fs::is_directory(path, error))
                    continue;
                ImGui::PushID(favorite.c_str());
                // Parent/name tells apart favorites with the same name.
                const auto        parent = path.parent_path() == m_Root ? std::string() :
                                                                            path.parent_path().filename().u8string() + "/";
                const std::string label  = std::string(ICON_FA_FOLDER "  ") + parent + path.filename().u8string();
                if (ImGui::Selectable(label.c_str(), path == m_Current))
                    Navigate(path);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", favorite.c_str());
                AcceptDrop(path);
                if (ImGui::BeginPopupContextItem("##Favorite"))
                {
                    if (ImGui::MenuItem(Label(ICON_FA_STAR, "Remove from Favorites").c_str()))
                        remove = favorite;
                    if (ImGui::MenuItem(Label(ICON_FA_UP_RIGHT_FROM_SQUARE, "Show in File Manager").c_str()))
                        Reveal(path);
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            if (!remove.empty())
                m_Favorites.erase(std::remove(m_Favorites.begin(), m_Favorites.end(), remove), m_Favorites.end());
            ImGui::Dummy({0, EditorTheme::Px(4.0f)});
        }
        section("FOLDERS");
        ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        DrawTreeNode(m_Root, m_Root.filename().u8string());
        if (m_Service)
            for (const auto& [prefix, directory] : m_Mounts)
                DrawTreeNode(directory, prefix + (m_Service->IsReadOnly(directory) ? " (read-only)" : ""));
        m_RevealCurrent = false;
    }

    void ContentBrowserPanel::DrawTreeNode(const fs::path& directory, const std::string& label)
    {
        const bool         children = m_Cache.HasSubdirectories(directory);
        ImGuiTreeNodeFlags flags    = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                   ImGuiTreeNodeFlags_SpanFullWidth;
        if (directory == m_Current)
            flags |= ImGuiTreeNodeFlags_Selected;
        if (!children)
            flags |= ImGuiTreeNodeFlags_Leaf;
        if (m_RevealCurrent && directory != m_Current && Browser::IsWithin(m_Current, directory))
            ImGui::SetNextItemOpen(true);
        const std::string id    = directory.generic_u8string();
        const float       icon  = ImGui::GetFontSize();
        const float       start = ImGui::GetCursorScreenPos().x;
        if (CaptureControls::Items && !(flags & ImGuiTreeNodeFlags_Leaf))
            CaptureControls::Record(label.c_str(), ImGui::GetID(id.c_str()));
        const bool        open  = ImGui::TreeNodeEx(
            id.c_str(), flags, "%s%s", IconSpace(icon + EditorTheme::Px(6.0f)).c_str(), label.c_str());
        // The current folder and expanded folders show the open folder.
        const auto& image = directory == m_Current || (open && children) ? EditorResources::FolderOpenIcon :
                                                                           EditorResources::FolderIcon;
        if (image)
        {
            const ImVec2 at(start + ImGui::GetTreeNodeToLabelSpacing(),
                            (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y - icon) * 0.5f);
            ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(uintptr_t(image->GetImGuiTextureID())),
                                                 at,
                                                 {at.x + icon, at.y + icon},
                                                 {0, 1},
                                                 {1, 0});
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
            Navigate(directory);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        {
            m_MenuFolder     = directory;
            m_MenuTargets    = directory == m_Root ? std::vector<fs::path> {} : std::vector<fs::path> {directory};
            m_OpenFolderMenu = true;
        }
        if (directory != m_Root && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip))
        {
            m_DragItems                = {directory};
            m_Dragging                 = true;
            const std::string payload = directory.generic_u8string();
            ImGui::SetDragDropPayload("asset_payload", payload.data(), payload.size());
            ImGui::EndDragDropSource();
        }
        AcceptDrop(directory);
        if (!open)
            return;
        for (const auto& entry : m_Cache.List(directory))
            if (entry.Directory)
                DrawTreeNode(entry.Path, entry.Name);
        ImGui::TreePop();
    }

    // ---------------------------------------------------------------------- items

    void ContentBrowserPanel::DrawItems()
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::Colors().Inset);
        ImGui::BeginChild("##Items", {0, m_ColumnHeight}, ImGuiChildFlags_AlwaysUseWindowPadding);
        if (OutsideDrop)
            FileDropTargets::Add(
                ImGui::GetCurrentWindow()->InnerRect,
                [this, directory = m_Current](auto files, ImVec2) { OutsideDrop(std::move(files), directory); });
        ImGui::PopStyleColor();
        auto* window = ImGui::GetCurrentWindow();
        if (ImGui::BeginDragDropTargetCustom(window->InnerRect, window->GetID("##PrefabDrop")))
        {
            AcceptObject(m_Current);
            ImGui::EndDragDropTarget();
        }
        bool spriteMatch = false;
        if (!m_Filter.Text.empty())
            for (const auto& [id, file] : m_SpriteFiles)
            {
                Browser::Entry entry;
                entry.Kind = Browser::AssetKind::Texture;
                entry.Name = m_ProductNames.at(id);
                if (!m_Filter.Matches(entry) ||
                    (m_CurrentOnly && !AssetPath(file.lexically_relative(m_Current)).IsValid()))
                    continue;
                spriteMatch = true;
                DrawSpriteRow(id);
            }
        if (m_Visible.empty() && !spriteMatch)
        {
            const char* text = m_Filter.IsActive() ? "No items match the filter." : "This folder is empty.";
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 20.0f);
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(text).x) * 0.5f);
            ImGui::TextDisabled("%s", text);
        }
        else if (m_View == View::Grid)
            DrawGrid();
        else
            DrawList();
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            m_Pressed.clear(); // Released while the item was out of view.

        // Background: click clears the selection, right-click opens the folder menu.
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsAnyItemHovered())
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyCtrl && !io.KeyShift)
            {
                CommitRename();
                m_Selection.Clear();
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                m_MenuFolder     = m_Current;
                m_MenuTargets    = {};
                m_OpenFolderMenu = true;
            }
        }
        if (m_View == View::Grid && ImGui::IsWindowHovered() && io.KeyCtrl && io.MouseWheel != 0.0f)
            m_IconSize = std::clamp(m_IconSize + io.MouseWheel * 8.0f, 48.0f, 192.0f);
        HandleKeyboard(m_View == View::Grid ? m_Columns : 1);
        ImGui::EndChild();
    }

    void ContentBrowserPanel::DrawGrid()
    {
        const FileCard::Layout layout {m_IconSize};
        const float cardWidth = layout.Width, cardHeight = layout.Height, gap = FileCard::Gap;
        m_Columns = layout.Columns;
        ImDrawList* draw = ImGui::GetWindowDrawList();

        // Row spacing equals the clipper's row height.
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, gap});
        ImGuiListClipper clipper;
        const int        rows = int((m_Visible.size() + m_Columns - 1) / m_Columns);
        clipper.Begin(rows, cardHeight + gap);
        const auto scrollTo = ScrollTarget();
        if (scrollTo >= 0)
            clipper.IncludeItemByIndex(scrollTo / m_Columns);
        while (clipper.Step())
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                for (int column = 0; column < m_Columns; ++column)
                {
                    const size_t index = size_t(row) * m_Columns + column;
                    if (index >= m_Visible.size())
                        break;
                    const Entry& entry = m_Visible[index];
                    if (column)
                        ImGui::SameLine(0, gap);
                    ImGui::PushID(entry.Path.generic_u8string().c_str());
                    const ImVec2 min = ImGui::GetCursorScreenPos();
                    const ImVec2 max(min.x + cardWidth, min.y + cardHeight);
                    ImGui::SetNextItemAllowOverlap();
                    ImGui::InvisibleButton("##card", {cardWidth, cardHeight});
                    if (index == size_t(scrollTo))
                        ScrolledTo();
                    const bool hovered  = ImGui::IsItemHovered();
                    const bool selected = m_Selection.Contains(entry.Path);
                    HandleItem(entry);

                    const auto& palette = EditorTheme::Colors();
                    const float radius = FileCard::Radius();
                    if (!entry.Directory || hovered)
                        FileCard::Background(min, max, hovered);
                    if (!entry.Directory)
                        FileCard::Edge(min, max, ImGui::GetColorU32(KindColor(entry.Kind)));
                    if (selected)
                    {
                        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImVec4 {palette.Accent.x, palette.Accent.y, palette.Accent.z, 0.18f}), radius);
                        draw->AddRect(min, max, ImGui::GetColorU32(palette.Accent), radius, 0, EditorTheme::Px(1.5f));
                    }
                    const ImVec2 iconMin = layout.IconStart(min), iconMax = layout.IconEnd(min);
                    DrawIcon(entry, iconMin, iconMax);
                    DrawStatusBadge(entry, {iconMax.x, iconMin.y});

                    if (m_Renaming == entry.Path)
                    {
                        ImGui::SetCursorScreenPos(layout.NameStart(min));
                        DrawRenameField(entry, cardWidth - 8.0f);
                    }
                    else
                        FileCard::Label(layout, min, entry.Name, ImGui::GetColorU32(palette.Text));
                    if (layout.Details)
                    {
                        const std::string info =
                            entry.Directory ? std::string("Folder") :
                                              std::string(Browser::KindName(entry.Kind)) + "  " + FormatSize(entry.Size);
                        FileCard::Label(layout, min, info, ImGui::GetColorU32(palette.TextDim), true);
                    }
                    // Keep the layout cursor after the card for SameLine.
                    ImGui::SetCursorScreenPos(min);
                    ImGui::Dummy({cardWidth, cardHeight});
                    ImGui::PopID();
                }
        ImGui::PopStyleVar();
    }

    void ContentBrowserPanel::DrawList()
    {
        const ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_Sortable | ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingFixedFit;
        const bool results = m_Filter.IsActive();
        if (!ImGui::BeginTable(results ? "##Results" : "##List", results ? 6 : 5, flags))
            return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Modified", ImGuiTableColumnFlags_WidthFixed, 130.0f);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort, 100.0f);
        if (results)
            ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoSort);
        ImGui::TableHeadersRow();
        if (auto* specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsDirty && specs->SpecsCount > 0)
        {
            m_SortKey   = Browser::SortKey(std::clamp(int(specs->Specs[0].ColumnIndex), 0, 3));
            m_Ascending = specs->Specs[0].SortDirection != ImGuiSortDirection_Descending;
            specs->SpecsDirty = false;
            RebuildVisible();
        }

        const float     rowHeight = ImGui::GetFrameHeight();
        ImGuiListClipper clipper;
        clipper.Begin(int(m_Visible.size()), rowHeight);
        const auto scrollTo = ScrollTarget();
        if (scrollTo >= 0)
            clipper.IncludeItemByIndex(scrollTo);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const Entry& entry = m_Visible[i];
                ImGui::TableNextRow(0, rowHeight);
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(entry.Path.generic_u8string().c_str());
                const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                ImGui::Selectable("##row",
                                  m_Selection.Contains(entry.Path),
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                  {0, rowHeight});
                if (i == scrollTo)
                    ScrolledTo();
                HandleItem(entry);
                const float icon = rowHeight - 4.0f;
                DrawIcon(entry, {rowStart.x, rowStart.y + 2.0f}, {rowStart.x + icon, rowStart.y + 2.0f + icon});
                ImGui::SetCursorScreenPos({rowStart.x + icon + 6.0f, rowStart.y});
                if (m_Renaming == entry.Path)
                    DrawRenameField(entry, ImGui::GetContentRegionAvail().x);
                else
                {
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(entry.Name.c_str());
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", Browser::KindName(entry.Kind));
                ImGui::TableSetColumnIndex(2);
                ImGui::AlignTextToFramePadding();
                if (!entry.Directory)
                    ImGui::TextDisabled("%s", FormatSize(entry.Size).c_str());
                ImGui::TableSetColumnIndex(3);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", FormatTime(entry.Modified).c_str());
                ImGui::TableSetColumnIndex(4);
                ImGui::AlignTextToFramePadding();
                if (const auto* status = entry.Directory ? nullptr : StatusOf(entry.Path))
                {
                    if (status->Products)
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ImportedColor), ICON_FA_CHECK " Imported");
                    else if (CanImport(entry.Path))
                        ImGui::TextDisabled("Not imported");
                }
                if (results)
                {
                    ImGui::TableSetColumnIndex(5);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled("%s", FolderLabel(entry.Path).c_str());
                }
                ImGui::PopID();
            }
        ImGui::EndTable();
    }

    ImU32 ContentBrowserPanel::DrawFilePreview(const Entry& entry, ImVec2 upperLeft, ImVec2 lowerRight)
    {
        DrawIcon(entry, upperLeft, lowerRight);
        return ImGui::GetColorU32(KindColor(entry.Kind));
    }

    void ContentBrowserPanel::DrawIcon(const Entry& entry, ImVec2 low, ImVec2 high)
    {
        if (entry.Kind == Browser::AssetKind::UIStyle)
        {
            const float size = (high.x - low.x) * .7f;
            const ImVec2 center((low.x + high.x) * .5f, (low.y + high.y) * .5f);
            const ImVec2 at(center.x - size * .5f, center.y - size * .5f);
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size, at, ImGui::GetColorU32(KindColor(entry.Kind)),
                                                ICON_FA_PAINTBRUSH);
            return;
        }
        if (DrawAudioIcon(entry, low, high) || DrawVideoIcon(entry, low, high))
            return;
        ImDrawList*    draw    = ImGui::GetWindowDrawList();
        Ref<Texture2D> texture = entry.Directory ? EditorResources::FolderIcon : nullptr;
        if (!entry.Directory && Browser::ThumbnailCache::Supports(entry.Path))
            texture = m_Thumbnails.Get(entry.Path, entry.Modified, high.x - low.x <= 32.0f ? 64u : 192u);
        else if (!entry.Directory && m_MaterialThumbnail && IsRendered(entry.Path))
            texture = m_MaterialThumbnail(entry.Path, 128);
        const bool broken = entry.Kind == Browser::AssetKind::Prefab && BrokenPrefab && BrokenPrefab(entry.Path);
        if (!texture || broken)
            texture = entry.Directory ? EditorResources::FolderIcon : EditorResources::GetFileIcon(entry.Path);
        if (!texture)
            return;
        // Keep the image's aspect ratio inside the square.
        const float width  = float(texture->GetWidth()), height = float(texture->GetHeight());
        const float side   = high.x - low.x;
        const float scale  = side / std::max(width, height);
        const ImVec2 size(width * scale, height * scale);
        const ImVec2 at(low.x + (side - size.x) * 0.5f, low.y + (side - size.y) * 0.5f);
        draw->AddImage(static_cast<ImTextureID>(uintptr_t(texture->GetImGuiTextureID())),
                       at,
                       {at.x + size.x, at.y + size.y},
                       {0, 1},
                       {1, 0});
        if (broken)
            draw->AddText({low.x, low.y}, ImGui::GetColorU32(WarningColor), ICON_FA_TRIANGLE_EXCLAMATION);
    }

    void ContentBrowserPanel::DrawStatusBadge(const Entry& entry, ImVec2 corner)
    {
        if (entry.Directory)
            return;
        const auto* status = StatusOf(entry.Path);
        if (!status)
            return;
        ImDrawList*  draw = ImGui::GetWindowDrawList();
        const ImVec2 center(corner.x - 6.0f, corner.y + 6.0f);
        if (status->Products)
        {
            draw->AddCircleFilled(center, 5.0f, ImportedColor);
            draw->AddCircle(center, 5.0f, IM_COL32(20, 20, 20, 255), 0, 1.0f);
        }
        else if (CanImport(entry.Path))
            draw->AddCircle(center, 4.5f, NotImportedColor, 0, 1.5f);
    }

    void ContentBrowserPanel::DrawRenameField(const Entry& entry, float width)
    {
        const bool focusing = std::exchange(m_RenameFocus, false);
        if (focusing)
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(width);
        // Activation selects everything; the callback then narrows the selection
        // to the name without its extension, once.
        const auto select = [](ImGuiInputTextCallbackData* data) {
            auto* selection = static_cast<int*>(data->UserData);
            if (*selection >= 0)
            {
                data->SelectionStart = 0;
                data->SelectionEnd = data->CursorPos = std::min(*selection, data->BufTextLen);
                *selection                            = -1;
            }
            return 0;
        };
        const bool submitted = ImGui::InputText("##rename",
                                                m_RenameBuffer.data(),
                                                m_RenameBuffer.size(),
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways,
                                                select,
                                                &m_RenameSelection);
        if (m_Draft && ImGui::IsItemEdited())
            m_DraftError.clear();
        if (m_Draft && !m_DraftError.empty() && (ImGui::IsItemActive() || ImGui::IsItemHovered()))
            ImGui::SetTooltip("%s", m_DraftError.c_str());
        if ((ImGui::IsItemActive() || ImGui::IsItemDeactivated()) && ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            if (m_Draft)
            {
                m_Draft.reset();
                Refresh();
            }
            m_Renaming.clear();
            return;
        }
        // A refused name gets the focus back: that it lost it with Enter does not commit it again.
        if (submitted || (!focusing && ImGui::IsItemDeactivated()))
            CommitRename();
        (void)entry;
    }

    void ContentBrowserPanel::DrawItemTooltip(const Entry& entry)
    {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(entry.Name.c_str());
        if (m_Filter.IsActive())
            ImGui::TextDisabled("%s", FolderLabel(entry.Path).c_str());
        ImGui::TextDisabled("%s", Browser::KindName(entry.Kind));
        if (!entry.Directory)
        {
            ImGui::TextDisabled("%s, modified %s", FormatSize(entry.Size).c_str(), FormatTime(entry.Modified).c_str());
            if (const auto* status = StatusOf(entry.Path))
            {
                if (status->Products)
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ImportedColor),
                                       "Imported (%zu products)",
                                       status->Products);
                else if (CanImport(entry.Path))
                    ImGui::TextDisabled("Not imported");
            }
        }
        ImGui::EndTooltip();
    }

    void ContentBrowserPanel::HandleItem(const Entry& entry)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        {
            m_Pressed.clear();
            if (m_Renaming != entry.Path)
                CommitRename();
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                m_Selection.Set(entry.Path);
                Open(entry);
                return;
            }
            // A click collapses the selection on release. A drag keeps the group together.
            if (!io.KeyCtrl && !io.KeyShift && m_Selection.Size() > 1 && m_Selection.Contains(entry.Path))
                m_Pressed = entry.Path;
            else
                m_Selection.Click(entry.Path, io.KeyCtrl, io.KeyShift, io.KeyShift ? VisiblePaths() : std::vector<fs::path> {});
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        {
            if (!m_Selection.Contains(entry.Path))
                m_Selection.Set(entry.Path);
            m_MenuTargets  = Targets(entry.Path);
            m_OpenItemMenu = true;
        }
        // The tooltip comes from DrawDragTooltip: it stays when this item is no longer drawn (a drawer
        // closes as the drag leaves it).
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip))
        {
            m_Pressed.clear();
            if (!ImGui::GetDragDropPayload())
                m_DragItems = Targets(entry.Path);
            m_Dragging = true;
            const std::string payload = entry.Path.generic_u8string();
            ImGui::SetDragDropPayload("asset_payload", payload.data(), payload.size());
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_Pressed == entry.Path)
            m_Selection.Set(entry.Path);
        if (entry.Directory)
            AcceptDrop(entry.Path);
        else if (ImGui::BeginDragDropTarget())
        {
            AcceptObject(entry.Path.extension() == ".prefab" ? entry.Path : fs::path {});
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemHovered() && GImGui->HoveredIdTimer > 0.6f && !ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
            m_Renaming != entry.Path)
            DrawItemTooltip(entry);
    }

    void ContentBrowserPanel::AcceptDrop(const fs::path& directory)
    {
        if (OutsideDrop)
            FileDropTargets::Add(GImGui->LastItemData.Rect,
                                 [this, directory](auto files, ImVec2) { OutsideDrop(std::move(files), directory); });
        if (!ImGui::BeginDragDropTarget())
            return;
        AcceptObject(directory);
        if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
        {
            const fs::path dropped =
                fs::u8path(std::string(static_cast<const char*>(payload->Data), size_t(payload->DataSize)));
            const bool fromBrowser =
                std::find(m_DragItems.begin(), m_DragItems.end(), dropped) != m_DragItems.end();
            MoveInto(fromBrowser ? m_DragItems : std::vector<fs::path> {dropped}, directory);
            m_DragItems.clear();
        }
        ImGui::EndDragDropTarget();
    }

    void ContentBrowserPanel::HandleKeyboard(int columns)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || io.WantTextInput || !m_Renaming.empty())
            return;
        const auto& targets = m_Selection.Items();
        const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
        if (io.KeyCtrl)
        {
            if (pressed(ImGuiKey_A))
                m_Selection.SetAll(VisiblePaths());
            if (pressed(ImGuiKey_C) && !targets.empty())
                CopyToClipboard(m_Selection.Ordered(VisiblePaths()), false);
            if (pressed(ImGuiKey_X) && !targets.empty())
                CopyToClipboard(m_Selection.Ordered(VisiblePaths()), true);
            if (pressed(ImGuiKey_V))
                Paste(m_Current);
            if (pressed(ImGuiKey_D) && !targets.empty())
                Duplicate(m_Selection.Ordered(VisiblePaths()));
            return;
        }
        if (io.KeyAlt)
        {
            if (pressed(ImGuiKey_LeftArrow))
                GoBack();
            if (pressed(ImGuiKey_RightArrow))
                GoForward();
            if (pressed(ImGuiKey_UpArrow) && m_Current != m_Root)
                Navigate(m_Current == NavigationRoot(m_Current) ? m_Root : m_Current.parent_path());
            return;
        }
        if (pressed(ImGuiKey_Backspace) && m_Current != m_Root)
            Navigate(m_Current == NavigationRoot(m_Current) ? m_Root : m_Current.parent_path());
        if (pressed(ImGuiKey_F2) && targets.size() == 1)
            StartRename(*targets.begin());
        if (pressed(ImGuiKey_Delete) && !targets.empty())
            RequestDelete(m_Selection.Ordered(VisiblePaths()));
        if (pressed(ImGuiKey_Enter) && targets.size() == 1)
            for (const auto& entry : m_Visible)
                if (entry.Path == *targets.begin())
                {
                    Open(entry);
                    break;
                }
        // Arrow keys move the selection.
        if (m_Visible.empty())
            return;
        int step = 0;
        if (pressed(ImGuiKey_RightArrow))
            step = 1;
        if (pressed(ImGuiKey_LeftArrow))
            step = -1;
        if (pressed(ImGuiKey_DownArrow))
            step = columns;
        if (pressed(ImGuiKey_UpArrow))
            step = -columns;
        if (!step)
            return;
        const auto paths = VisiblePaths();
        const auto anchor = std::find(paths.begin(), paths.end(), m_Selection.Anchor());
        const int  index  = anchor == paths.end() ? 0 :
                                                    std::clamp(int(anchor - paths.begin()) + step, 0, int(paths.size()) - 1);
        m_Selection.Set(paths[index]);
    }

    // ---------------------------------------------------------------------- preview

    void ContentBrowserPanel::DrawPreview()
    {
        const auto& selected = m_Selection.Items();
        if (selected.size() != 1)
        {
            if (selected.empty())
            {
                ImGui::TextUnformatted((std::string(ICON_FA_FOLDER_OPEN "  ") + m_Current.filename().u8string()).c_str());
                ImGui::TextDisabled("%zu items", m_Visible.size());
            }
            else
            {
                uint64_t total = 0;
                for (const auto& entry : m_Visible)
                    if (m_Selection.Contains(entry.Path))
                        total += entry.Size;
                ImGui::Text("%zu items selected", selected.size());
                ImGui::TextDisabled("%s", FormatSize(total).c_str());
            }
            return;
        }
        const auto  path  = *selected.begin();
        const auto  found = std::find_if(m_Visible.begin(), m_Visible.end(), [&](const Entry& e) { return e.Path == path; });
        if (found == m_Visible.end())
            return;
        const Entry& entry = *found;
        if (path != m_PreviewPath)
        {
            m_PreviewPath = path;
            m_PreviewText.clear();
            m_Dependents.reset();
            if (!entry.Directory && IsTextFile(entry.Extension))
            {
                std::ifstream file(path, std::ios::binary);
                m_PreviewText.resize(16 * 1024);
                file.read(m_PreviewText.data(), std::streamsize(m_PreviewText.size()));
                m_PreviewText.resize(size_t(file.gcount()));
            }
        }

        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(entry.Name.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("%s", Browser::KindName(entry.Kind));
        ImGui::Spacing();

        // Visual preview.
        const float width = ImGui::GetContentRegionAvail().x;
        Ref<Texture2D> visual;
        if (!entry.Directory && Browser::ThumbnailCache::Supports(path))
            visual = m_Thumbnails.Get(path, entry.Modified, 512);
        else if (!entry.Directory && m_MaterialThumbnail && IsRendered(path))
            visual = m_MaterialThumbnail(path, 256);
        if (visual)
        {
            if (auto texture = visual)
            {
                const float w = float(texture->GetWidth()), h = float(texture->GetHeight());
                // Leave room for the details below in short panels.
                const float limit = std::clamp(ImGui::GetContentRegionAvail().y * 0.4f, 64.0f, 260.0f);
                const float scale = std::min(width / w, limit / h);
                ImGui::Image(static_cast<ImTextureID>(uintptr_t(texture->GetImGuiTextureID())),
                             {w * scale, h * scale},
                             {0, 1},
                             {1, 0});
            }
            else
                ImGui::TextDisabled("Loading preview...");
        }
        else if (const auto* clip = entry.Directory ? nullptr : AudioClipOf(path))
            DrawAudioPreview(*clip, width);
        else if (const auto* video = entry.Directory ? nullptr : VideoClipOf(path))
        {
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            const float  side = std::min(width, 96.0f);
            DrawIcon(entry, at, {at.x + side, at.y + side});
            ImGui::Dummy({side, side});
            DrawVideoPreview(*video);
        }
        else if (!m_PreviewText.empty())
            ImGui::InputTextMultiline("##text",
                                      m_PreviewText.data(),
                                      m_PreviewText.size() + 1,
                                      {width, 160.0f},
                                      ImGuiInputTextFlags_ReadOnly);
        else
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float  side = std::min(width, 96.0f);
            DrawIcon(entry, at, {at.x + side, at.y + side});
            ImGui::Dummy({side, side});
        }

        ImGui::Spacing();
        if (PropertyGrid::BeginGroup("Details"))
        {
            if (!entry.Directory)
                PropertyGrid::Text("Size", FormatSize(entry.Size));
            PropertyGrid::Text("Modified", FormatTime(entry.Modified));
            const auto folder = path.parent_path().lexically_relative(m_Root).generic_u8string();
            PropertyGrid::Text("Folder", folder == "." ? m_Root.filename().u8string() : folder);
            PropertyGrid::EndGroup();
        }

        const auto* status = entry.Directory ? nullptr : StatusOf(path);
        if (!status)
            return;
        if (!PropertyGrid::BeginGroup("Asset"))
            return;
        const auto& source = status->Source;
        {
            PropertyGrid::Row("Source ID");
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(source.sourceAssetID.ToString().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_COPY "##id"))
                ImGui::SetClipboardText(source.sourceAssetID.ToString().c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Copy the source ID");
            if (CanImport(path))
            {
                const auto importer = Importers().Resolve(path, source.Import.Importer);
                PropertyGrid::Text("Importer",
                                   std::holds_alternative<RegisteredImporter>(importer) ?
                                       std::get<RegisteredImporter>(importer).Name :
                                       std::string("(invalid)"));
                std::string settings;
                for (const auto& [key, value] : source.Import.Settings)
                    settings += (settings.empty() ? "" : "\n") + key + " = " + value;
                PropertyGrid::Text("Settings", settings.empty() ? "Defaults" : settings, settings.empty());
                // A HRTF data set: its one import option, and why its last import failed.
                if (AudioSpatialEditing::IsHRTFFile(path))
                {
                    PropertyGrid::Text("Normalize", AudioSpatialEditing::NormalizeVolumeText(source.Import.Settings));
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Normalize volume: evens out the measured responses' loudness (Settings)");
                    if (m_Service)
                    {
                        auto snapshot = m_Service->GetSnapshot();
                        if (const auto* value = std::get_if<EditorAssetImportSnapshot>(&snapshot))
                            m_ImportFailures.Observe(*value);
                    }
                    if (const auto* reason = m_ImportFailures.Find(source.sourceAssetID);
                        reason && PropertyGrid::Row("Import error"))
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
                        ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION " %s", reason->c_str());
                        ImGui::PopStyleColor();
                    }
                }
                PropertyGrid::Row("Status");
                ImGui::AlignTextToFramePadding();
                if (status->Products)
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ImportedColor),
                                       ICON_FA_CHECK " Imported (%zu)",
                                       status->Products);
                else
                    ImGui::TextDisabled("Not imported");
            }
            PropertyGrid::EndGroup();
        }
        if (status->Products && m_Registry && CaptureControls::Tree("Products"))
        {
            for (const auto& record : m_Registry->GetAllProducts())
                if (record.Target == EditorAssetTarget && !record.IsMeshAlias() &&
                    record.Metadata.assetID.GetSourceID() == source.sourceAssetID)
                {
                    if (m_SpriteFiles.count(record.Metadata.assetID))
                    {
                        DrawSpriteRow(record.Metadata.assetID);
                        continue;
                    }
                    const auto name = m_ProductNames.find(record.Metadata.assetID);
                    ImGui::BulletText("%s  %s", ProductTypeName(record.Metadata.Type),
                                      name == m_ProductNames.end() ? "" : name->second.c_str());
                    // A skeleton product's menu: a ragdoll generated on it (opens the ragdoll editor).
                    if (record.Metadata.Type != AssetType::Skeleton)
                        continue;
                    ImGui::PushID(static_cast<int>(record.Metadata.assetID.GetLocalID()));
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Right-click for Create Ragdoll");
                    if (ImGui::BeginPopupContextItem("##SkeletonProduct"))
                    {
                        if (ImGui::MenuItem(Label(ICON_FA_PERSON_FALLING, "Create Ragdoll").c_str(),
                                            nullptr,
                                            false,
                                            bool(m_CreateRagdollFromSkeleton)))
                            m_CreateRagdollFromSkeleton(record.Metadata.assetID);
                        ImGui::EndPopup();
                    }
                    ImGui::PopID();
                }
            ImGui::TreePop();
        }
        if (CanImport(path))
        {
            const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            if (ImGui::Button(status->Products ? ICON_FA_ROTATE_RIGHT " Reimport" : ICON_FA_DOWNLOAD " Import",
                              {half, 0.0f}) &&
                m_Import)
                m_Import({path});
            ImGui::SameLine();
            if (ImGui::Button(ICON_FA_GEAR " Settings", {half, 0.0f}) && m_ImportSettings)
                m_ImportSettings(path);
        }
        ImGui::Spacing();
        if (!m_Dependents)
        {
            if (ImGui::Button(ICON_FA_MAGNIFYING_GLASS " Find references", {-FLT_MIN, 0.0f}) && m_Service)
            {
                auto plan = m_Service->PlanSourceAssetDeletion(source.sourceAssetID);
                if (auto* value = std::get_if<SourceAssetDeletionPlan>(&plan))
                    m_Dependents = value->Dependents;
                else
                    Report(std::get<AssetError>(plan));
            }
        }
        else if (m_Dependents->empty())
            ImGui::TextDisabled("No other asset references it.");
        else
        {
            ImGui::TextDisabled("Referenced by:");
            for (const auto& dependent : *m_Dependents)
                ImGui::BulletText("%s", dependent.Path.ToString().c_str());
        }
    }

    // ---------------------------------------------------------------------- menus and dialogs

    std::vector<fs::path> ContentBrowserPanel::Dragged(const fs::path& file) const
    {
        const bool selection = std::find(m_DragItems.begin(), m_DragItems.end(), file) != m_DragItems.end();
        return selection ? m_DragItems : std::vector<fs::path> {file};
    }

    void ContentBrowserPanel::DrawContextMenus()
    {
        if (m_OpenItemMenu)
            ImGui::OpenPopup("##ItemMenu");
        if (m_OpenFolderMenu)
            ImGui::OpenPopup("##FolderMenu");
        m_OpenItemMenu = m_OpenFolderMenu = false;
        const bool hasClipboard           = !m_Clipboard.empty();

        if (ImGui::BeginPopup("##ItemMenu"))
        {
            const auto&     targets = m_MenuTargets;
            const bool      single  = targets.size() == 1;
            std::error_code error;
            const bool      folder = single && fs::is_directory(targets.front(), error);
            if (m_Service && CreatedAnimation && !targets.empty() && ImGui::MenuItem("Create Sprite Animation..."))
            {
                try
                {
                    auto               directory = folder ? targets.front() : targets.front().parent_path();
                    auto               root      = m_Service->LogicalSourcePath(directory).GetPath();
                    std::set<fs::path> files;
                    if (!folder)
                        for (auto& path : targets)
                            files.insert(m_Service->LogicalSourcePath(path).GetPath());
                    SpritePicturePlan plan;
                    plan.Scan(*m_Service, root, files);
                    DrawAnimationDialog = [this,
                                           directory,
                                           root,
                                           folder,
                                           files,
                                           plan  = std::move(plan),
                                           first = true,
                                           name  = std::string("Animation")]() mutable {
                        const char* title = "Create Sprite Animation";
                        if (first)
                        {
                            first = false;
                            ImGui::OpenPopup(title);
                        }
                        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
                            return false;
                        ImGui::InputText("File", &name);
                        bool  ready     = plan.Draw(*m_Service, [&] { plan.Scan(*m_Service, root, files); });
                        auto& sequences = plan.Sequences;
                        if (ready && sequences.empty())
                            ImGui::TextUnformatted("No pictures found.");
                        ImGui::BeginChild("Preview", {350, 220});
                        for (auto& seq : sequences)
                        {
                            ImGui::Text("%s   %zu frames", seq.Movement.Name.c_str(), seq.Movement.Frames.size());
                            for (auto& gap : seq.Gaps)
                                ImGui::TextDisabled("Missing %s", gap.c_str());
                        }
                        ImGui::EndChild();
                        bool done = false;
                        ImGui::BeginDisabled(!ready || sequences.empty() || name.empty() ||
                                             name.find_first_of("/\\:") != std::string::npos ||
                                             m_Service->IsReadOnly(directory));
                        if (ImGui::Button("Create"))
                        {
                            auto            file = directory / fs::u8path(name + ".spriteanim");
                            SpriteAnimation data;
                            if (folder)
                                data.Folder = root.empty() ? "." : root.generic_u8string();
                            for (auto& seq : sequences)
                                data.Animations.push_back(seq.Movement);
                            if (auto failure = WriteEditorSource(file, data.Encode(), false))
                                m_ReportError(failure->Message);
                            else
                            {
                                CreatedAnimation(file);
                                done = true;
                            }
                        }
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        done |= ImGui::Button("Cancel");
                        if (done)
                            ImGui::CloseCurrentPopup();
                        ImGui::EndPopup();
                        return done;
                    };
                }
                catch (const std::exception& e)
                {
                    m_ReportError(e.what());
                }
            }
            if (single && !folder && OpenSprite)
            {
                auto  importer = Importers().Resolve(targets.front());
                auto* resolved = std::get_if<RegisteredImporter>(&importer);
                if (resolved && resolved->Name == "TextureImporter" && ImGui::MenuItem("Sprite Editor"))
                    OpenSprite(targets.front());
            }
            if (m_Service && (folder || !single) && ImGui::MenuItem("Picture import settings..."))
            {
                m_OpenPictures        = true;
                m_SavePictureDefaults = false;
                m_Pictures            = {};
                m_PictureError.clear();
                auto sources = m_Service->GetSources();
                if (auto* failure = std::get_if<AssetError>(&sources))
                    m_PictureError = failure->Message;
                else
                {
                    if (folder)
                        m_Pictures.Folder = targets.front();
                    std::set<fs::path> selection(targets.begin(), targets.end());
                    for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
                    {
                        if (!source.Exists)
                            continue;
                        auto path = m_Service->ResolveSourcePath(source.Path);
                        if (folder ? !AssetPath(path.lexically_relative(targets.front())).IsValid() :
                                     !selection.count(path))
                            continue;
                        auto  importer = Importers().Resolve(path);
                        auto* resolved = std::get_if<RegisteredImporter>(&importer);
                        if (!resolved || resolved->Name != "TextureImporter" || m_Service->IsReadOnly(path))
                            continue;
                        if (m_Pictures.Sources.empty())
                            m_Pictures.Settings = source.Import;
                        m_Pictures.Sources.push_back(source.sourceAssetID);
                    }
                    m_PictureSettings.GetDraft().Reset(TextureImporter().GetSettingsSchema(),
                                                       m_Pictures.Settings.Settings);
                }
            }
            if (single)
            {
                if (ImGui::MenuItem(Label(folder ? ICON_FA_FOLDER_OPEN : ICON_FA_FILE, "Open").c_str(), "Enter"))
                    for (const auto& entry : m_Visible)
                        if (entry.Path == targets.front())
                            Open(entry);
                if (!folder)
                    EditorMenus::DrawSections(EditorMenus::BrowserAsset().Sections, [&](const EditorMenus::Entry& command) {
                        if (ImGui::MenuItem(Label(command.Icon, command.Label).c_str())) // As its neighbours.
                            Reveal(targets.front());
                    });
                if (!folder && CanImport(targets.front()))
                {
                    const auto* status = StatusOf(targets.front());
                    if (ImGui::MenuItem(Label(status && status->Products ? ICON_FA_ROTATE_RIGHT : ICON_FA_DOWNLOAD,
                                              status && status->Products ? "Reimport" : "Import")
                                            .c_str()) &&
                        m_Import)
                        m_Import({targets.front()});
                    if (ImGui::MenuItem(Label(ICON_FA_GEAR, "Import Settings...").c_str()) && m_ImportSettings)
                        m_ImportSettings(targets.front());
                    if (targets.front().extension() == ".material" &&
                        ImGui::MenuItem(Label(ICON_FA_CLONE, "Create Material Instance").c_str(),
                                        nullptr,
                                        false,
                                        status && status->Products) &&
                        m_CreateInstance)
                        m_CreateInstance(targets.front());
                    if (Browser::KindOf(targets.front(), false) == Browser::AssetKind::Model &&
                        ImGui::MenuItem(Label(ICON_FA_PALETTE, "Extract Materials").c_str(),
                                        nullptr,
                                        false,
                                        status && status->Products) &&
                        m_ExtractMaterials)
                        m_ExtractMaterials(targets.front());
                    // A ragdoll generated from the model's skeleton (opens the ragdoll editor).
                    if (Browser::KindOf(targets.front(), false) == Browser::AssetKind::Model &&
                        ImGui::MenuItem(Label(ICON_FA_PERSON_FALLING, "Create Ragdoll").c_str(),
                                        nullptr,
                                        false,
                                        status && status->Products && bool(m_CreateRagdoll)))
                        m_CreateRagdoll(targets.front());
                }
                if (folder && ImGui::MenuItem(Label(ICON_FA_STAR, IsFavorite(targets.front()) ?
                                                                      "Remove from Favorites" :
                                                                      "Add to Favorites")
                                                  .c_str()))
                    ToggleFavorite(targets.front());
                ImGui::Separator();
            }
            else
            {
                std::vector<fs::path> importable;
                std::copy_if(targets.begin(), targets.end(), std::back_inserter(importable), [this](const fs::path& path) {
                    return CanImport(path);
                });
                if (!importable.empty() && m_Import)
                {
                    if (ImGui::MenuItem(
                            Label(ICON_FA_DOWNLOAD, ("Import " + std::to_string(importable.size()) + " files").c_str())
                                .c_str()))
                        m_Import(importable);
                    ImGui::Separator();
                }
            }
            // Audio files: one AudioEvent playing them all. Those not imported yet are imported for it.
            if (m_CreateAudioEventFromClips && !folder &&
                std::all_of(targets.begin(), targets.end(), [](const fs::path& target) { return AudioEditing::IsAudioFile(target); }))
            {
                if (ImGui::MenuItem(Label(ICON_FA_LAYER_GROUP, "Create Audio Event from selection").c_str()))
                    m_CreateAudioEventFromClips(targets), Refresh();
                if (m_CreateMusicSetFromClips &&
                    ImGui::MenuItem(Label(ICON_FA_MUSIC, "Create Music Set from selection").c_str()))
                    m_CreateMusicSetFromClips(targets), Refresh();
                ImGui::Separator();
            }
            if (ImGui::MenuItem(Label(ICON_FA_PEN, "Rename").c_str(), "F2", false, single))
                StartRename(targets.front());
            if (!single && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Select one item to rename");
            if (ImGui::MenuItem(Label(ICON_FA_CLONE, "Duplicate").c_str(), "Ctrl+D"))
                Duplicate(targets);
            if (ImGui::MenuItem(Label(ICON_FA_SCISSORS, "Cut").c_str(), "Ctrl+X"))
                CopyToClipboard(targets, true);
            if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy").c_str(), "Ctrl+C"))
                CopyToClipboard(targets, false);
            if (folder && ImGui::MenuItem(Label(ICON_FA_PASTE, "Paste Into").c_str(), nullptr, false, hasClipboard))
                Paste(targets.front());
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.40f, 1.0f));
            if (ImGui::MenuItem(Label(ICON_FA_TRASH, "Delete").c_str(), "Del"))
                RequestDelete(targets);
            ImGui::PopStyleColor();
            if (single)
            {
                ImGui::Separator();
                if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy Path").c_str()))
                    ImGui::SetClipboardText(targets.front().u8string().c_str());
                if (const auto* status = folder ? nullptr : StatusOf(targets.front());
                    status && ImGui::MenuItem(Label(ICON_FA_COPY, "Copy Source ID").c_str()))
                    ImGui::SetClipboardText(status->Source.sourceAssetID.ToString().c_str());
                if (ImGui::MenuItem(Label(ICON_FA_UP_RIGHT_FROM_SQUARE, "Show in File Manager").c_str()))
                    Reveal(targets.front());
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("##FolderMenu"))
        {
            const auto folder = m_MenuFolder;
            if (ImGui::BeginMenu(Label(ICON_FA_PLUS, "Create").c_str(), !m_Service || !m_Service->IsReadOnly(folder)))
            {
                DrawNewAssets(folder);
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(Label(ICON_FA_PASTE, "Paste").c_str(), "Ctrl+V", false, hasClipboard))
                Paste(folder);
            if (!m_MenuTargets.empty())
            {
                ImGui::Separator();
                if (ImGui::MenuItem(Label(ICON_FA_STAR, IsFavorite(folder) ? "Remove from Favorites" : "Add to Favorites")
                                        .c_str()))
                    ToggleFavorite(folder);
                if (ImGui::MenuItem(Label(ICON_FA_PEN, "Rename").c_str()))
                {
                    Navigate(folder.parent_path());
                    StartRename(folder);
                }
                if (ImGui::MenuItem(Label(ICON_FA_SCISSORS, "Cut").c_str()))
                    CopyToClipboard(m_MenuTargets, true);
                if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy").c_str()))
                    CopyToClipboard(m_MenuTargets, false);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.40f, 1.0f));
                if (ImGui::MenuItem(Label(ICON_FA_TRASH, "Delete").c_str()))
                    RequestDelete(m_MenuTargets);
                ImGui::PopStyleColor();
            }
            else if (folder != m_Root && ImGui::MenuItem(Label(ICON_FA_STAR, IsFavorite(folder) ?
                                                                                "Remove from Favorites" :
                                                                                "Add to Favorites")
                                                              .c_str()))
                ToggleFavorite(folder);
            ImGui::Separator();
            if (ImGui::BeginMenu(Label(ICON_FA_TABLE_CELLS_LARGE, "View").c_str()))
            {
                if (ImGui::MenuItem("Grid", nullptr, m_View == View::Grid))
                    m_View = View::Grid;
                if (ImGui::MenuItem("List", nullptr, m_View == View::List))
                    m_View = View::List;
                ImGui::MenuItem("Preview pane", nullptr, &m_ShowPreview);
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(Label(ICON_FA_ROTATE_RIGHT, "Refresh").c_str()))
                RefreshAll();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Rescan the source files, then refresh the published products");
            if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy Path").c_str()))
                ImGui::SetClipboardText(folder.u8string().c_str());
            if (ImGui::MenuItem(Label(ICON_FA_UP_RIGHT_FROM_SQUARE, "Show in File Manager").c_str()))
                Reveal(folder);
            ImGui::EndPopup();
        }
    }

    bool ContentBrowserPanel::AskMove(const std::vector<fs::path>& items, const fs::path& directory, bool rename)
    {
        auto related = m_Operations.Related(items, rename);
        if (auto* error = std::get_if<AssetError>(&related))
        {
            Report(*error);
            return true;
        }
        m_RelatedFiles = std::get<std::vector<fs::path>>(std::move(related));
        if (m_RelatedFiles.empty())
            return false;
        m_MoveItems     = items;
        m_MoveDirectory = directory;
        m_MoveForRename = rename;
        return true;
    }

    Ref<Texture2D> ContentBrowserPanel::SpriteThumbnail(AssetID id, uint32_t size)
    {
        auto found = m_SpriteFiles.find(id);
        if (found == m_SpriteFiles.end())
            return {};
        const auto&     file = found->second;
        std::error_code error;
        auto            modified = fs::last_write_time(file, error);
        if (error)
            return {};
        auto sidecar = fs::last_write_time(fs::path(file) += ".kmeta", error);
        return m_Thumbnails.Get(file, std::max(modified, sidecar), size, id.GetLocalID());
    }

    void ContentBrowserPanel::DrawSpriteRow(AssetID id)
    {
        const auto key = id.ToString();
        ImGui::PushID(key.c_str());
        const auto& name = m_ProductNames.at(id);
        auto        at   = ImGui::GetCursorScreenPos();
        float       side = ImGui::GetTextLineHeight() * 2;
        ImGui::Selectable("##sprite", false, 0, {0, side});
        if (OpenSprite && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
            OpenSprite(m_SpriteFiles.at(id));
        if (ImGui::BeginDragDropSource())
        {
            ImGui::SetDragDropPayload("sprite_asset", key.data(), key.size());
            ImGui::TextUnformatted(name.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemVisible())
        {
            auto* draw = ImGui::GetWindowDrawList();
            if (auto texture = SpriteThumbnail(id, 128))
            {
                auto ratio = side / std::max(texture->GetWidth(), texture->GetHeight());
                draw->AddImage(static_cast<ImTextureID>(texture->GetImGuiTextureID()),
                               at,
                               {at.x + texture->GetWidth() * ratio, at.y + texture->GetHeight() * ratio},
                               {0, 1},
                               {1, 0});
            }
            draw->AddText({at.x + side + 4, at.y + side * 0.25f}, ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
        }
        ImGui::PopID();
    }

    void ContentBrowserPanel::DrawPictureDialog()
    {
        const char* title = "Picture import settings";
        if (m_OpenPictures)
        {
            ImGui::OpenPopup(title);
            m_OpenPictures = false;
        }
        ImGui::SetNextWindowSize({460, 540}, ImGuiCond_Appearing);
        if (!ImGui::BeginPopupModal(title))
            return;
        ImGui::TextWrapped("Replace import settings on %zu pictures.", m_Pictures.Sources.size());
        if (!m_Pictures.Folder.empty())
            ImGui::Checkbox("Use for new pictures in this folder", &m_SavePictureDefaults);
        if (!m_PictureError.empty())
            ImGui::TextWrapped("%s", m_PictureError.c_str());
        if (ImGui::BeginChild("Settings", {0, -ImGui::GetFrameHeightWithSpacing()}))
            m_PictureSettings.DrawConfigure(false);
        ImGui::EndChild();
        ImGui::BeginDisabled(!m_Service || (m_Pictures.Sources.empty() && !m_SavePictureDefaults));
        if (ImGui::Button("Apply to all"))
        {
            auto batch = m_Pictures;
            if (!m_SavePictureDefaults)
                batch.Folder.clear();
            batch.Settings.Settings = m_PictureSettings.GetDraft().Settings();
            for (auto it = batch.Settings.Settings.begin(); it != batch.Settings.Settings.end();)
                if (it->first.rfind("sprite_edit.", 0) == 0)
                    it = batch.Settings.Settings.erase(it);
                else
                    ++it;
            auto started = m_Service->StartPictures(std::move(batch));
            if (auto* error = std::get_if<AssetError>(&started))
                m_PictureError = error->Message;
            else
                ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void ContentBrowserPanel::DrawMoveDialog()
    {
        constexpr const char* title = "Move related files?##Browser";
        if (!m_MoveItems.empty() && !ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (m_MoveForRename)
            ImGui::Text("Renaming to %s will break links in these files.",
                        m_MoveDirectory.filename().u8string().c_str());
        else
            ImGui::TextUnformatted("These files use relative paths. Moving them together keeps the links.");
        const auto folder = m_MoveForRename ? m_MoveDirectory.parent_path() / m_MoveDirectory.stem() : m_MoveDirectory;
        ImGui::Text("Move together to folder: %s", folder.filename().u8string().c_str());
        ImGui::BeginChild("Related files", {460, 140});
        for (const auto& file : m_RelatedFiles)
            ImGui::TextUnformatted(file.lexically_relative(m_Root).generic_u8string().c_str());
        ImGui::EndChild();
        const bool together = ImGui::Button(m_MoveForRename ? "Review move together" : "Move together");
        if (m_MoveForRename)
            ImGui::SameLine();
        const bool rename = m_MoveForRename && ImGui::Button("Rename anyway");
        if (together && m_MoveForRename)
        {
            if (!AskMove(m_MoveItems, folder, false))
            {
                Report(AssetError {AssetErrorCode::InvalidArgument, "The links changed. Review the files again."});
                m_MoveItems.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        else if (together || rename)
        {
            if (rename)
            {
                auto current = m_Operations.Related(m_MoveItems, true);
                if (const auto* failure = std::get_if<AssetError>(&current))
                    Report(*failure);
                else if (std::get<std::vector<fs::path>>(current) != m_RelatedFiles)
                    Report(AssetError {AssetErrorCode::InvalidArgument, "The links changed. Review the files again."});
                else
                {
                    auto result = m_Operations.Rename(m_MoveItems.front(), m_MoveDirectory.filename().u8string());
                    if (const auto* error = std::get_if<AssetError>(&result))
                        Report(*error);
                    else
                        SelectAfterChange({std::get<fs::path>(result)});
                }
            }
            else
            {
                auto moved = m_Operations.MoveTogether(m_MoveItems, folder, m_RelatedFiles);
                if (const auto* failure = std::get_if<AssetError>(&moved))
                    Report(*failure);
                else
                    SelectAfterChange(std::get<std::vector<fs::path>>(moved));
            }
            m_MoveItems.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            m_MoveItems.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void ContentBrowserPanel::DrawExtensionDialog()
    {
        constexpr const char* Title = "Change File Extension##Browser";
        if (!m_ExtensionItem.empty() && !ImGui::IsPopupOpen(Title))
            ImGui::OpenPopup(Title);
        if (!ImGui::BeginPopupModal(Title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        const std::string extension = m_ExtensionItem.extension().u8string();
        ImGui::Text("\"%s\" does not end with \"%s\".", m_ExtensionName.c_str(), extension.c_str());
        ImGui::TextDisabled("With another extension the editor does not know the file as this asset any more.");
        ImGui::Spacing();
        const auto finish = [&](std::string name) {
            const auto item = std::exchange(m_ExtensionItem, {});
            if (!name.empty())
                Rename(item, name);
            ImGui::CloseCurrentPopup();
        };
        // Not the key press that ended the rename.
        const bool answers = !ImGui::IsWindowAppearing();
        if (ImGui::Button(("Keep " + extension).c_str()) || (answers && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
            finish(m_ExtensionName + extension);
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, DangerColor);
        if (ImGui::Button("Change Extension"))
            finish(m_ExtensionName);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || (answers && ImGui::IsKeyPressed(ImGuiKey_Escape)))
            finish({});
        ImGui::EndPopup();
    }

    void ContentBrowserPanel::DrawDeleteDialog()
    {
        if (m_OpenDeleteDialog)
        {
            ImGui::OpenPopup("Delete Assets##Browser");
            m_OpenDeleteDialog = false;
        }
        if (!ImGui::BeginPopupModal("Delete Assets##Browser", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        ImGui::Text("Delete %zu item%s?", m_DeleteTargets.size(), m_DeleteTargets.size() == 1 ? "" : "s");
        for (size_t i = 0; i < std::min<size_t>(m_DeleteTargets.size(), 8); ++i)
            ImGui::BulletText("%s", m_DeleteTargets[i].lexically_relative(m_Root).generic_u8string().c_str());
        if (m_DeleteTargets.size() > 8)
            ImGui::TextDisabled("...and %zu more", m_DeleteTargets.size() - 8);
        if (m_DeletePreview)
        {
            if (m_DeletePreview->Folders)
                ImGui::TextDisabled("%zu files in total, including the contents of %zu folder%s.",
                                    m_DeletePreview->Files,
                                    m_DeletePreview->Folders,
                                    m_DeletePreview->Folders == 1 ? "" : "s");
            if (!m_DeletePreview->Dependents.empty())
            {
                ImGui::Spacing();
                ImGui::TextColored(WarningColor,
                                   ICON_FA_TRIANGLE_EXCLAMATION " %zu other asset%s reference these and lose the "
                                   "reference until reimported:",
                                   m_DeletePreview->Dependents.size(),
                                   m_DeletePreview->Dependents.size() == 1 ? "" : "s");
                for (size_t i = 0; i < std::min<size_t>(m_DeletePreview->Dependents.size(), 8); ++i)
                    ImGui::BulletText("%s", m_DeletePreview->Dependents[i].Path.ToString().c_str());
            }
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Files are deleted from disk. This cannot be undone.");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, DangerColor);
        if (ImGui::Button(ICON_FA_TRASH " Delete", {120.0f, 0.0f}))
        {
            auto removed = m_Operations.Delete(m_DeleteTargets);
            if (const auto* error = std::get_if<AssetError>(&removed))
                Report(*error);
            m_Selection.Clear();
            m_DeleteTargets.clear();
            Refresh();
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {120.0f, 0.0f}) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            m_DeleteTargets.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // ---------------------------------------------------------------------- actions

    void ContentBrowserPanel::Open(const Entry& entry)
    {
        if (entry.Directory)
            Navigate(entry.Path);
        else if (m_OpenFile)
            m_OpenFile(entry.Path);
    }

    void ContentBrowserPanel::DrawNewAssets(const fs::path& folder)
    {
        if (PrefabSelection)
        {
            const auto item = PrefabSelection(0, {});
            if (ImGui::MenuItem("Create Prefab...", nullptr, false, item.Object != 0))
                CreatePrefab(item.Object, folder);
            if (!item.Object && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Select one object in the Hierarchy.");
        }
        if (ImGui::MenuItem(Label(ICON_FA_FOLDER_PLUS, "Folder").c_str()))
            NewFolder(folder);
        for (const auto& asset : NewAssets)
        {
            if (!ImGui::MenuItem(Label(asset.Icon, (asset.Label + (asset.Dialog || asset.Choose ? "..." : "")).c_str()).c_str()))
                continue;
            if (asset.Dialog)
                asset.Dialog(folder);
            else if (asset.Choose)
                m_Choosing = asset, m_ChoosingFolder = folder, m_OpenChoice = true;
            else
                StartNew(asset, folder, asset.Stem);
        }
    }

    void ContentBrowserPanel::DrawNewAssetChoice()
    {
        if (!m_Choosing)
            return;
        constexpr const char* Popup = "##NewAssetChoice";
        if (std::exchange(m_OpenChoice, false))
            ImGui::OpenPopup(Popup);
        const auto* viewport = ImGui::GetWindowViewport();
        ImGui::SetNextWindowSizeConstraints({EditorTheme::Px(280.0f), 0}, {FLT_MAX, viewport->WorkSize.y * 0.6f});
        if (!ImGui::BeginPopup(Popup))
        {
            m_Choosing.reset(); // Clicked away.
            return;
        }
        std::string stem = m_Choosing->Stem;
        if (m_Choosing->Choose(stem))
        {
            const auto asset = *std::exchange(m_Choosing, {});
            ImGui::CloseCurrentPopup();
            StartNew(asset, m_ChoosingFolder, stem);
        }
        ImGui::EndPopup();
    }

    static fs::path FreeName(const fs::path& folder, const std::string& stem, const std::string& extension)
    {
        auto            file = folder / fs::u8path(stem + extension);
        std::error_code error;
        for (unsigned i = 2; fs::exists(file, error); ++i)
            file = folder / fs::u8path(stem + std::to_string(i) + extension);
        return file;
    }

    void ContentBrowserPanel::AcceptObject(const fs::path& target)
    {
        if (PrefabSelection)
            if (const auto* payload = Kans::AcceptPanelDrop("entity_payload"))
                if (!target.empty() && payload->DataSize == sizeof(uint64_t))
                    CreatePrefab(*static_cast<const uint64_t*>(payload->Data), target);
    }

    void ContentBrowserPanel::CreatePrefab(uint64_t object, const fs::path& target)
    {
        m_ReplacePrefab = target.extension() == ".prefab" && fs::is_regular_file(target);
        auto request    = PrefabSelection(object, m_ReplacePrefab ? target : fs::path {});
        if (!request.Object)
        {
            if (m_ReportError)
                m_ReportError("Select one object in the Hierarchy.");
            return;
        }
        auto stem = request.Name;
        for (char& ch : stem)
            if (std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos || (unsigned char)ch < 32)
                ch = '_';
        m_PrefabTarget  = m_ReplacePrefab ? target : FreeName(target, stem.empty() ? "Prefab" : stem, ".prefab");
        m_PrefabRequest = std::move(request);
    }

    void ContentBrowserPanel::DrawPrefabDialog()
    {
        if (!m_PrefabRequest.Object)
            return;
        auto save = [&](bool nested) {
            const auto object = std::exchange(m_PrefabRequest.Object, 0);
            if (SavePrefab(object, m_PrefabTarget, nested, m_ReplacePrefab))
            {
                Reveal(m_PrefabTarget);
                if (!m_ReplacePrefab)
                    StartRename(m_PrefabTarget);
            }
        };
        if (!m_ReplacePrefab && !m_PrefabRequest.Linked)
            return save(false);
        const char* title = "Create Prefab##Browser";
        if (!ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (m_ReplacePrefab)
            ImGui::Text("Replace %s? %zu instances in this scene will follow.",
                        m_PrefabTarget.filename().u8string().c_str(),
                        m_PrefabRequest.Followers);
        if (m_PrefabRequest.Linked)
        {
            ImGui::Text("Keep %s inside the new prefab?", m_PrefabRequest.Name.c_str());
            if (ImGui::Button("Keep inside"))
                save(true);
            ImGui::SameLine();
        }
        if (ImGui::Button(m_PrefabRequest.Linked ? "Independent copy" : "Replace"))
            save(false);
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
            m_PrefabRequest = {};
        if (!m_PrefabRequest.Object)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void ContentBrowserPanel::StartNew(const NewAsset& asset, const fs::path& folder, const std::string& stem)
    {
        CommitRename();
        Navigate(folder);
        StartRename(FreeName(folder, stem, asset.Extension));
        m_Draft = asset;
        m_DraftError.clear();
        m_ScrollTo = m_Renaming;
        Refresh();
    }

    std::string ContentBrowserPanel::CreateNew(const NewAsset& asset, const fs::path& folder, std::string name)
    {
        const auto& extension = asset.Extension;
        if (name.size() >= extension.size() &&
            Browser::Lowercase(name.substr(name.size() - extension.size())) == Browser::Lowercase(extension))
            name.resize(name.size() - extension.size());
        std::error_code error;
        if (!Browser::ValidName(name))
            return "A file cannot have this name";
        if (fs::exists(folder / fs::u8path(name + extension), error))
            return name + extension + " exists already";
        return asset.Create(folder, name);
    }

    void ContentBrowserPanel::CreateHere(const std::string& extension)
    {
        for (const auto& asset : NewAssets)
            if (asset.Extension == extension && asset.Create)
            {
                const auto file = FreeName(m_Current, asset.Stem, extension);
                if (const auto error = CreateNew(asset, m_Current, file.stem().u8string()); !error.empty())
                    Report({AssetErrorCode::InvalidArgument, error});
                Refresh();
                return;
            }
    }

    void ContentBrowserPanel::StartRename(const fs::path& item)
    {
        m_Draft.reset();
        m_Renaming = item;
        m_RenameBuffer.fill(0);
        const auto name = item.filename().u8string();
        std::copy_n(name.begin(), std::min(name.size(), m_RenameBuffer.size() - 1), m_RenameBuffer.begin());
        m_RenameFocus = true;
        // "clothes_Light.tga" selects "clothes_Light"; folders and ".hidden" names select all.
        std::error_code error;
        const auto      dot = name.rfind('.');
        m_RenameSelection   = !fs::is_directory(item, error) && dot != std::string::npos && dot > 0 ?
                                  int(dot) :
                                  int(name.size());
        m_Selection.Set(item);
    }

    void ContentBrowserPanel::CommitRename()
    {
        if (m_Renaming.empty())
            return;
        if (m_Draft)
        {
            // Creating can open editors and navigate: the browser is out of the rename before.
            const auto asset  = *std::exchange(m_Draft, {});
            const auto draft  = std::exchange(m_Renaming, {});
            const auto folder = draft.parent_path();
            m_DraftError      = CreateNew(asset, folder, m_RenameBuffer.data());
            if (!m_DraftError.empty())
            {
                m_Draft       = asset;
                m_Renaming    = draft;
                m_RenameFocus = true;
                return;
            }
            Refresh();
            return;
        }
        const auto item = m_Renaming;
        m_Renaming.clear();
        const std::string name = m_RenameBuffer.data();
        if (name.empty() || name == item.filename().u8string())
            return;
        std::error_code error;
        if (item.has_extension() && !fs::is_directory(item, error) &&
            Browser::Lowercase(fs::u8path(name).extension().u8string()) !=
                Browser::Lowercase(item.extension().u8string()))
        {
            // Without it the asset is an unknown file: asked before.
            m_ExtensionItem = item;
            m_ExtensionName = name;
            return;
        }
        Rename(item, name);
    }

    void ContentBrowserPanel::Rename(const fs::path& item, const std::string& name)
    {
        if (Browser::ValidName(name) && item.filename() != fs::u8path(name) &&
            AskMove({item}, item.parent_path() / fs::u8path(name), true))
            return;
        auto renamed = m_Operations.Rename(item, name);
        if (const auto* error = std::get_if<AssetError>(&renamed))
            Report(*error);
        else
            SelectAfterChange({std::get<fs::path>(renamed)});
    }

    void ContentBrowserPanel::RequestDelete(std::vector<fs::path> items)
    {
        if (items.empty())
            return;
        auto preview = m_Operations.PlanDelete(items);
        if (const auto* error = std::get_if<AssetError>(&preview))
        {
            Report(*error);
            m_DeletePreview.reset();
        }
        else
            m_DeletePreview = std::get<Browser::DeletionPreview>(preview);
        m_DeleteTargets    = std::move(items);
        m_OpenDeleteDialog = true;
    }

    void ContentBrowserPanel::Duplicate(const std::vector<fs::path>& items)
    {
        std::vector<fs::path> copies;
        // Copies go next to their originals.
        for (const auto& item : items)
        {
            auto copied = m_Operations.Copy({item}, item.parent_path());
            if (const auto* error = std::get_if<AssetError>(&copied))
            {
                Report(*error);
                break;
            }
            for (const auto& copy : std::get<std::vector<fs::path>>(copied))
                copies.push_back(copy);
        }
        SelectAfterChange(copies);
    }

    void ContentBrowserPanel::CopyToClipboard(const std::vector<fs::path>& items, bool cut)
    {
        m_Clipboard    = items;
        m_ClipboardCut = cut;
        // Also as text for other applications.
        std::string text;
        for (const auto& item : items)
            text += item.u8string() + "\n";
        ImGui::SetClipboardText(text.c_str());
    }

    void ContentBrowserPanel::Paste(const fs::path& directory)
    {
        if (m_Clipboard.empty())
            return;
        if (m_ClipboardCut)
        {
            MoveInto(m_Clipboard, directory);
            m_Clipboard.clear();
            return;
        }
        auto copied = m_Operations.Copy(m_Clipboard, directory);
        if (const auto* error = std::get_if<AssetError>(&copied))
            Report(*error);
        else if (Normal(directory) == m_Current)
            SelectAfterChange(std::get<std::vector<fs::path>>(copied));
        Refresh();
    }

    void ContentBrowserPanel::MoveInto(const std::vector<fs::path>& items, const fs::path& directory)
    {
        std::vector<fs::path> moving;
        for (const auto& item : items)
            if (Normal(item.parent_path()) != Normal(directory) && Normal(item) != Normal(directory))
                moving.push_back(item);
        if (moving.empty())
            return;
        if (AskMove(moving, directory))
            return;
        auto moved = m_Operations.Move(moving, directory);
        if (const auto* error = std::get_if<AssetError>(&moved))
            Report(*error);
        m_Selection.Clear();
        Refresh();
    }

    void ContentBrowserPanel::NewFolder(const fs::path& parent)
    {
        auto created = m_Operations.CreateFolder(parent);
        if (const auto* error = std::get_if<AssetError>(&created))
        {
            Report(*error);
            return;
        }
        Navigate(parent);
        Refresh();
        StartRename(std::get<fs::path>(created));
    }

    bool ContentBrowserPanel::IsFavorite(const fs::path& directory) const
    {
        const auto relative = Normal(directory).lexically_relative(m_Root).generic_u8string();
        return std::find(m_Favorites.begin(), m_Favorites.end(), relative) != m_Favorites.end();
    }

    void ContentBrowserPanel::ToggleFavorite(const fs::path& directory)
    {
        const auto relative = Normal(directory).lexically_relative(m_Root).generic_u8string();
        const auto found    = std::find(m_Favorites.begin(), m_Favorites.end(), relative);
        if (found != m_Favorites.end())
            m_Favorites.erase(found);
        else if (relative != ".")
            m_Favorites.push_back(relative);
    }

    void ContentBrowserPanel::Report(const AssetError& error)
    {
        if (m_ReportError)
            m_ReportError(error.Message);
    }

    int ContentBrowserPanel::ScrollTarget() const
    {
        if (m_ScrollTo.empty())
            return -1;
        for (size_t i = 0; i < m_Visible.size(); ++i)
            if (m_Visible[i].Path == m_ScrollTo)
                return int(i);
        return -1;
    }

    void ContentBrowserPanel::ScrolledTo()
    {
        ImGui::SetScrollHereY(0.5f);
        m_ScrollTo.clear();
    }

    void ContentBrowserPanel::Reveal(const fs::path& file)
    {
        const auto target = Normal(file);
        if (NavigationRoot(target).empty())
            return;
        Navigate(target.parent_path());
        m_Search.fill(0);
        m_Filter = {};
        m_FolderSelection.Clear();
        Refresh();
        m_Selection.Set(target);
        m_ScrollTo       = target;
        m_FocusRequested = true;
    }

    void ContentBrowserPanel::SelectAfterChange(const std::vector<fs::path>& paths)
    {
        Refresh();
        m_Selection.SetAll(paths);
    }
} // namespace Kans
