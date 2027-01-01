#include "ProjectSettingsPanel.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "Kans3D/UI/UIAsset.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Components/ComponentEditors.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

#include "UI/Fields/PictureFields.h"
namespace Kans
{
    namespace
    {
        // Text drawn bottom-up from `position` (its baseline left), for column headings.
        void VerticalText(ImVec2 position, const char* text, ImU32 color)
        {
            ImDrawList* draw  = ImGui::GetWindowDrawList();
            const int   first = draw->VtxBuffer.Size;
            // Glyphs are clipped before they are turned: widen the clip to the right by the text's
            // length (the turned text ends left of that, inside the window's own bounds).
            const ImVec2 size = ImGui::CalcTextSize(text);
            ImVec2       min = draw->GetClipRectMin(), max = draw->GetClipRectMax();
            max.x += size.x;
            draw->PushClipRect(min, max, false);
            draw->AddText(position, color, text);
            draw->PopClipRect();
            // Rotate the glyphs a quarter turn counterclockwise about `position`.
            for (int i = first; i < draw->VtxBuffer.Size; ++i)
            {
                ImDrawVert& v  = draw->VtxBuffer[i];
                const float dx = v.pos.x - position.x, dy = v.pos.y - position.y;
                v.pos = {position.x + dy, position.y - dx};
            }
        }
    } // namespace

    void ProjectSettingsPanel::Bind(const std::filesystem::path& projectFile)
    {
        m_ProjectFile = projectFile;
        m_RecoveredDisk.reset();
        m_Bound = false;
        m_Status.clear();
        if (projectFile.empty())
            return;
        auto loaded = LoadProjectFile(projectFile);
        if (auto* error = std::get_if<AssetError>(&loaded))
        {
            m_Status = error->Message;
            return;
        }
        Accept(std::get<ProjectFile>(loaded));
    }

    void ProjectSettingsPanel::Accept(const ProjectFile& project)
    {
        m_Project = project;
        m_Physics.Bind(m_ProjectFile, project);
        m_Audio.Bind(m_ProjectFile, project);
        m_RecoveredDisk.reset();
        m_SavePending = m_ExportPending = m_RenderPending = m_GamePending = false;
        m_Status.clear();
        m_AudioStatus.clear();
        m_RenderStatus.clear();
        m_GameStatus.clear();
        m_Bound = true;
    }

    void ProjectSettingsPanel::SetAssetChoices(const AssetChoiceList& choices)
    {
        m_ExportAssets = choices;
        m_HRTFs.clear();
        m_Styles.clear();
        for (const auto& choice : choices)
            if (choice.Type == AssetType::AudioHRTF)
                m_HRTFs.push_back(choice);
            else if (choice.Type == AssetType::UIStyle)
                m_Styles.push_back(choice);
    }

    void ProjectSettingsPanel::Draw()
    {
        if (!m_Bound)
        {
            ImGui::TextDisabled("%s", m_Status.empty() ? "No project." : m_Status.c_str());
            return;
        }
        // Stack the navigation above the settings when there is no room beside them.
        const bool  compact = ImGui::GetContentRegionAvail().x < EditorTheme::Px(440);
        const float list    = compact ? -FLT_MIN : EditorTheme::Px(140.0f);
        if (ImGui::BeginChild(
                "##Pages",
                {list, compact ? ImGui::GetTextLineHeightWithSpacing() * 3 + ImGui::GetStyle().WindowPadding.y * 2 : 0},
                ImGuiChildFlags_Borders))
        {
            if (compact)
            {
                ImGui::Columns(2, "Pages", false);
                ImGui::SetColumnOffset(1, ImGui::GetWindowWidth() * .45f);
            }
            if (ImGui::Selectable(ICON_FA_ATOM "  Physics", m_Page == Page::Physics))
                m_Page = Page::Physics;
            if (compact)
                ImGui::NextColumn();
            if (ImGui::Selectable(ICON_FA_VOLUME_HIGH "  Audio", m_Page == Page::Audio))
                m_Page = Page::Audio;
            if (compact)
                ImGui::NextColumn();
            if (ImGui::Selectable(ICON_FA_DESKTOP "  UI", m_Page == Page::UI))
                m_Page = Page::UI;
            if (compact)
                ImGui::NextColumn();
            if (ImGui::Selectable(ICON_FA_IMAGE "  Rendering", m_Page == Page::Rendering))
                m_Page = Page::Rendering;
            if (compact)
                ImGui::NextColumn();
            if (ImGui::Selectable(ICON_FA_GAMEPAD "  Game", m_Page == Page::Game))
                m_Page = Page::Game;
            if (compact)
                ImGui::NextColumn();
            if (ImGui::Selectable(ICON_FA_FILE_EXPORT "  Export", m_Page == Page::Export))
                m_Page = Page::Export;
            if (compact)
                ImGui::Columns();
        }
        ImGui::EndChild();
        if (!compact)
            ImGui::SameLine();
        if (ImGui::BeginChild("##Page", {0, 0}))
        {
            if (m_Page == Page::Audio)
                DrawAudio();
            else if (m_Page == Page::UI)
            {
                if (PropertyGrid::BeginGroup("Default styles"))
                {
                    const int types = int(UIWidgetType::Tabs) + 1;
                    for (int i = 0; i < types + 2; ++i)
                    {
                        const char* type = i < types ? UITypeName(UIWidgetType(i)) : i == types ? "Item" : "Tooltip";
                        const bool  set  = m_Project.UIStyles.count(type) != 0;
                        if (!PropertyGrid::Row(type, "Used when the widget leaves a value unset", set))
                            continue;
                        ImGui::PushID(type);
                        AssetID     id    = set ? m_Project.UIStyles.at(type) : AssetID();
                        std::string label = set ? "(missing)" : "Engine default";
                        for (const auto& choice : m_Styles)
                            if (choice.ID == id)
                                label = std::filesystem::u8path(choice.Name).stem().u8string();
                        if (ImGui::BeginCombo("##style", label.c_str()))
                        {
                            if (ImGui::Selectable("Engine default", !set))
                                id = {};
                            for (const auto& choice : m_Styles)
                            {
                                ImGui::PushID(choice.ID.ToString().c_str());
                                if (AssetChoiceRow(choice, std::filesystem::u8path(choice.Name).stem().u8string(),
                                                   choice.ID == id))
                                    id = choice.ID;
                                ImGui::PopID();
                            }
                            ImGui::EndCombo();
                        }
                        if (PropertyGrid::RowReset(set))
                            id = {};
                        if (id != (set ? m_Project.UIStyles.at(type) : AssetID()))
                        {
                            if (id.IsValid())
                                m_Project.UIStyles[type] = id;
                            else
                                m_Project.UIStyles.erase(type);
                            SetProjectUIStyles(m_Project.UIStyles);
                            m_RenderPending = m_SavePending = true;
                        }
                        ImGui::PopID();
                    }
                    PropertyGrid::EndGroup();
                }
            }
            else if (m_Page == Page::Export)
                DrawExport();
            else if (m_Page == Page::Game)
                DrawGame();
            else if (m_Page == Page::Rendering)
            {
                auto settings = KansFileSystem::GetProjectMeshLodSettings();
                if (PropertyGrid::BeginGroup("Geometry"))
                {
                    int mode = int(settings.ClusterCulling);
                    if (PropertyGrid::Combo("Cluster culling", ClusterModes, 3, mode) |
                        PropertyGrid::Int("Auto threshold", settings.ClusterThreshold, 1, 65536))
                    {
                        settings.ClusterCulling = ClusterMode(mode);
                        KansFileSystem::SetProjectMeshLodSettings(settings);
                        m_RenderPending = m_SavePending = true;
                    }
                    PropertyGrid::EndGroup();
                }
                if (PropertyGrid::BeginGroup("Spot shadows"))
                {
                    bool edited = false;
                    if (PropertyGrid::Row("Map budget", "Maximum shadowed spot lights per view (0 to 32). "
                                                       "Additional lights keep shining without a shadow map."))
                        edited = ImGui::DragInt("##SpotBudget", &settings.MaxShadowedSpotLights, .2f, 0, 32,
                                                "%d", ImGuiSliderFlags_AlwaysClamp);
                    if (PropertyGrid::Row("Half rate after 8", "Update lower priority maps every other frame after "
                                                              "the first eight. Moving lights still update every frame."))
                        edited |= ImGui::Checkbox("##HalfRateSpotShadows", &settings.HalfRateSpotShadows);
                    if (edited)
                    {
                        KansFileSystem::SetProjectMeshLodSettings(settings);
                        m_RenderPending = m_SavePending = true;
                    }
                    PropertyGrid::EndGroup();
                }
                if (PropertyGrid::BeginGroup("Mesh LOD"))
                {
                    const bool edited = PropertyGrid::Float("LOD bias", settings.Bias, .05f, -4.f, 4.f, "%.2f") |
                                        PropertyGrid::Int("Shadow LOD bias", settings.ShadowBias, -3, 3);
                    if (edited)
                    {
                        KansFileSystem::SetProjectMeshLodSettings(settings);
                        m_RenderPending = m_SavePending = true;
                    }
                    if (!m_RenderStatus.empty())
                        PropertyGrid::Text("Save", m_RenderStatus, true);
                    PropertyGrid::EndGroup();
                }
                auto streaming = KansFileSystem::GetProjectTextureStreamingSettings();
                if (PropertyGrid::BeginGroup("Texture streaming"))
                {
                    int        pool   = int(streaming.PoolMiB);
                    int        upload = int(streaming.UploadKiB);
                    const bool edited = PropertyGrid::Int("Pool MiB (0 = automatic)", pool, 0, 65536) |
                                        PropertyGrid::Int("Upload KiB/frame", upload, 1, 65536);
                    if (edited)
                    {
                        KansFileSystem::SetProjectTextureStreamingSettings({uint32_t(pool), uint32_t(upload)});
                        m_RenderPending = m_SavePending = true;
                    }
                    PropertyGrid::EndGroup();
                }
                if (PropertyGrid::BeginGroup("Game picture"))
                {
                    if (PictureFields(KansFileSystem::Picture()))
                        m_RenderPending = m_SavePending = true;
                    PropertyGrid::EndGroup();
                }
                if (PropertyGrid::BeginGroup("Sorting layers"))
                {
                    auto&       sorting = KansFileSystem::Sorting();
                    auto&       layers  = sorting.Layers;
                    const char* modes[] = {"Distance", "View depth", "Custom axis"};
                    int         mode    = int(sorting.Mode);
                    if (PropertyGrid::Combo("Sort by", modes, 3, mode))
                    {
                        sorting.Mode    = SortingMode(mode);
                        m_RenderPending = m_SavePending = true;
                    }
                    if (mode == 2 && PropertyGrid::Vec3("Axis", sorting.Axis, 0, 0.01f))
                        m_RenderPending = m_SavePending = true;
                    const char* planes[] = {"XY", "XZ"};
                    int         plane    = sorting.PlaneXZ ? 1 : 0;
                    if (PropertyGrid::Combo("2D plane", planes, 2, plane))
                    {
                        sorting.PlaneXZ = plane == 1;
                        m_RenderPending = m_SavePending = true;
                    }
                    float units = sorting.PixelsPerUnit;
                    if (PropertyGrid::Float("Pixels per unit", units, 1) && units > 0 && std::isfinite(units))
                    {
                        sorting.PixelsPerUnit = units;
                        m_RenderPending = m_SavePending = true;
                    }
                    size_t from = layers.size(), to = from, removeIndex = from;
                    for (size_t i = 0; i < layers.size(); ++i)
                    {
                        auto& layer = layers[i];
                        ImGui::PushID(int(layer.ID));
                        if (PropertyGrid::Row(("Layer " + std::to_string(i + 1)).c_str()))
                        {
                            ImGui::SmallButton("=");
                            if (ImGui::BeginDragDropSource())
                            {
                                ImGui::SetDragDropPayload("SortingLayer", &i, sizeof(i));
                                ImGui::TextUnformatted(layer.Name.c_str());
                                ImGui::EndDragDropSource();
                            }
                            if (ImGui::BeginDragDropTarget())
                            {
                                if (const auto* payload = ImGui::AcceptDragDropPayload("SortingLayer"))
                                {
                                    from = *static_cast<const size_t*>(payload->Data);
                                    to   = i;
                                }
                                ImGui::EndDragDropTarget();
                            }
                            ImGui::SameLine();
                            if (!layer.ID)
                                ImGui::TextUnformatted("Default");
                            else
                            {
                                auto name = layer.Name;
                                ImGui::SetNextItemWidth(-ImGui::GetFrameHeight());
                                if (ImGui::InputText("##Name", &name, ImGuiInputTextFlags_EnterReturnsTrue) &&
                                    !name.empty() && !sorting.Find(name))
                                {
                                    layer.Name      = name;
                                    m_RenderPending = m_SavePending = true;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("-"))
                                    removeIndex = i;
                            }
                        }
                        ImGui::PopID();
                    }
                    if (removeIndex < layers.size())
                    {
                        const auto removed = sorting.Remove(removeIndex);
                        if (!removed.empty() && Log::GetCoreLogger())
                            CORE_WARN("Removed sorting layer '{}'. Objects and masks using it now use Default.",
                                      removed);
                        m_RenderPending = m_SavePending = true;
                    }
                    else if (from < layers.size() && from != to)
                    {
                        auto layer = layers[from];
                        layers.erase(layers.begin() + from);
                        layers.insert(layers.begin() + to, layer);
                        m_RenderPending = m_SavePending = true;
                    }
                    if (PropertyGrid::Row("New layer") && ImGui::SmallButton("Add"))
                    {
                        uint32_t id;
                        do
                        {
                            id = uint32_t(uint64_t(UUID()));
                        } while (layers[sorting.Rank(id)].ID == id);
                        unsigned index = 1;
                        while (sorting.Find("Layer " + std::to_string(index)))
                            ++index;
                        layers.push_back({id, "Layer " + std::to_string(index)});
                        m_RenderPending = m_SavePending = true;
                    }
                    PropertyGrid::EndGroup();
                }
                if (PropertyGrid::BeginGroup("Render layers"))
                {
                    auto& layers = KansFileSystem::RenderLayers();
                    for (unsigned i = 0; i < layers.Order.size(); ++i)
                    {
                        unsigned slot = layers.Order[i];
                        ImGui::PushID(int(slot));
                        if (PropertyGrid::Row(("Layer " + std::to_string(slot)).c_str()))
                        {
                            if (!slot)
                                ImGui::TextUnformatted("Default");
                            else
                            {
                                auto buffer = layers.Names[slot];
                                ImGui::SetNextItemWidth(-45);
                                if (ImGui::InputText("##Name", &buffer, ImGuiInputTextFlags_EnterReturnsTrue) &&
                                    !buffer.empty() && !layers.Find(buffer))
                                {
                                    layers.Names[slot] = buffer;
                                    m_RenderPending = m_SavePending = true;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Up") && i > 1)
                                {
                                    std::swap(layers.Order[i], layers.Order[i - 1]);
                                    m_RenderPending = m_SavePending = true;
                                }
                            }
                        }
                        ImGui::PopID();
                    }
                    PropertyGrid::EndGroup();
                }
            }
            else
                DrawPhysics();
        }
        ImGui::EndChild();
        if (m_SavePending && !ImGui::IsAnyItemActive())
            Save();
    }

    bool ProjectSettingsPanel::IsDirty() const
    {
        return m_Bound &&
               (m_RenderPending || m_ExportPending || m_GamePending || m_Physics.IsDirty() || m_Audio.IsDirty());
    }

    const std::string& ProjectSettingsPanel::GetStatus() const
    {
        if (m_RenderPending)
            return m_RenderStatus;
        if (m_GamePending || m_ExportPending)
            return m_GameStatus;
        return m_Physics.IsDirty() ? m_Status : m_AudioStatus;
    }

    bool ProjectSettingsPanel::Discard()
    {
        auto loaded = LoadProjectFile(m_ProjectFile);
        if (auto* error = std::get_if<AssetError>(&loaded))
        {
            m_Status = m_GameStatus = m_RenderStatus = m_AudioStatus = error->Message;
            return false;
        }
        if (auto error = Apply(std::get<ProjectFile>(loaded), std::nullopt))
        {
            m_Status = m_GameStatus = m_RenderStatus = m_AudioStatus = *error;
            return false;
        }
        return true;
    }

    std::optional<std::string> ProjectSettingsPanel::Apply(const ProjectFile&         project,
                                                           std::optional<std::string> recovery,
                                                           const ProjectFile*         disk)
    {
        // An older project can have audio budgets outside the editor's range.
        const auto audio = AudioSpatialEditing::ProjectAudioValues::From(project);
        const bool updateAudio = audio != m_Audio.Get();
        if (updateAudio)
            if (auto error = m_Audio.Apply(audio, m_Engine, m_Assets))
                return error;
        KansFileSystem::SetProjectPhysicsSettings(project.Physics);
        KansFileSystem::Physics2D() = project.Physics2D;
        SetProjectUIStyles(project.UIStyles);
        KansFileSystem::SetProjectMeshLodSettings(project.MeshLod);
        KansFileSystem::RenderLayers() = project.RenderLayers;
        KansFileSystem::Picture()      = project.Picture;
        KansFileSystem::Sorting()      = project.Sorting;
        KansFileSystem::SetProjectTextureStreamingSettings(project.TextureStreaming);
        const bool updateExport = recovery || m_RecoveredDisk || m_ExportPending;
        Accept(project);
        if (recovery)
        {
            m_RecoveredDisk = std::move(recovery);
            m_RenderPending = m_GamePending = true;
            if (disk)
                m_Project = Snapshot(disk);
        }
        if (updateExport && ExportChanged)
            ExportChanged(m_Project);
        if (updateAudio && m_AudioChanged)
            m_AudioChanged(audio);
        return std::nullopt;
    }

    ProjectFile ProjectSettingsPanel::Snapshot(const ProjectFile* disk) const
    {
        // A normal save merges only edited pages. Recovery owns every page, even an omitted
        // section that the reader filled with defaults. Other project fields belong to disk.
        const bool  all     = !disk || m_RecoveredDisk.has_value();
        ProjectFile project = disk ? *disk : m_Project;
        if (all || m_Physics.IsDirty())
        {
            project.Physics   = m_Physics.Get();
            project.Physics2D = m_Physics.Get2D();
        }
        if (all || m_Audio.IsDirty())
        {
            const auto& audio                = m_Audio.Get();
            project.AudioHRTF                = audio.HRTF;
            project.DefaultAudioSpatializer  = audio.DefaultSpatializer;
            project.DefaultAudioOcclusion    = audio.DefaultOcclusion;
            project.MaxOcclusionRaysPerFrame = audio.MaxOcclusionRaysPerFrame;
            project.OcclusionStaleFrames     = audio.OcclusionStaleFrames;
        }
        if (all || m_ExportPending)
            project.AlwaysInclude = m_Project.AlwaysInclude;
        if (all || m_RenderPending)
        {
            project.UIStyles         = m_Project.UIStyles;
            project.MeshLod          = KansFileSystem::GetProjectMeshLodSettings();
            project.RenderLayers     = KansFileSystem::RenderLayers();
            project.Picture          = KansFileSystem::Picture();
            project.Sorting          = KansFileSystem::Sorting();
            project.TextureStreaming = KansFileSystem::GetProjectTextureStreamingSettings();
        }
        if (all || m_GamePending)
        {
            project.GameResolution = m_Project.GameResolution;
            project.WindowMode     = m_Project.WindowMode;
        }
        return project;
    }

    std::optional<AssetError> ProjectSettingsPanel::SaveIndependentEdit(const ProjectFile& project)
    {
        if (!m_RecoveredDisk)
            return SaveProjectFile(m_ProjectFile, project);

        // Only the mixer and plugin panel write here. Both start from the current file.
        auto checked = CheckEditorSource(m_ProjectFile, *m_RecoveredDisk);
        if (auto* error = std::get_if<AssetError>(&checked))
            return *error;
        if (!std::get<bool>(checked))
            return AssetError {AssetErrorCode::NotFound, "The project file was removed."};
        if (auto error = ProjectVersionProblem(project))
            return error;
        if (auto error = SaveProjectFile(m_ProjectFile, project, ProjectFileMode::Save, TemplateVersion::Preserve))
            return error;
        // Use exactly the bytes we wrote. Reading back could accept a later external edit.
        m_RecoveredDisk          = ProjectSourceText(project, TemplateVersion::Preserve) + '\n';
        m_Project.Plugins        = project.Plugins;
        m_Project.AudioBusLayout = project.AudioBusLayout;
        return std::nullopt;
    }

    bool ProjectSettingsPanel::Save()
    {
        m_SavePending = false;
        if (!IsDirty())
            return true;
        const auto fail = [&](const AssetError& error) {
            m_Status = m_GameStatus = m_RenderStatus = m_AudioStatus = error.Message;
            return false;
        };
        bool create = false;
        if (m_RecoveredDisk)
        {
            auto checked = CheckEditorSource(m_ProjectFile, *m_RecoveredDisk);
            if (auto* error = std::get_if<AssetError>(&checked))
                return fail(*error);
            create = !std::get<bool>(checked);
        }
        ProjectFile project;
        if (create)
            project = Snapshot();
        else
        {
            auto loaded = LoadProjectFile(m_ProjectFile);
            if (auto* error = std::get_if<AssetError>(&loaded))
                return fail(*error);
            project = Snapshot(&std::get<ProjectFile>(loaded));
        }
        if (auto error = ProjectVersionProblem(project))
            return fail(*error);
        if (auto error = SaveProjectFile(m_ProjectFile,
                                         project,
                                         create ? ProjectFileMode::Create : ProjectFileMode::Save,
                                         TemplateVersion::Preserve))
            return fail(*error);
        const bool exportChanged = m_ExportPending;
        Accept(project);
        if (exportChanged && ExportChanged)
            ExportChanged(project);
        return true;
    }

    void ProjectSettingsPanel::DrawExport()
    {
        namespace fs    = std::filesystem;
        const auto root = m_ProjectFile.parent_path();
        ImGui::TextWrapped("Add scenes and assets used only by scripts. Folders include future files.");
        auto add = [&](const std::string& kind, const std::string& value) {
            for (const auto& row : m_Project.AlwaysInclude)
                if (row.Kind == kind && row.Value == value)
                    return;
            m_Project.AlwaysInclude.push_back({kind, value});
            m_ExportPending = m_SavePending = true;
        };
        ImGui::TextWrapped("Encryption stops ordinary unpacking. The game contains the key, so a determined person can still read the content.");
        const auto picker = [&](bool assets) {
            const char* popup = assets ? "Assets" : "Paths";
            if (ImGui::Button(assets ? "Add asset" : "Add scene or folder"))
            {
                m_Choices.clear();
                m_PickerError.clear();
                if (assets)
                {
                    for (const auto& choice : m_ExportAssets)
                    {
                        auto path = choice.SourcePath.lexically_relative(root).generic_u8string();
                        m_Choices.push_back({path + " / " + choice.Name,
                                             choice.ID.IsValid() ? "Asset" : "Source",
                                             choice.ID.IsValid() ? choice.ID.ToString() : path});
                    }
                }
                else
                {
                    std::error_code error;
                    const auto      folderName = m_Project.AssetDirectory.generic_u8string();
                    m_Choices.push_back({folderName + "/", "Folder", folderName});
                    for (fs::recursive_directory_iterator it(root / m_Project.AssetDirectory, error), end;
                         !error && it != end;
                         it.increment(error))
                    {
                        const bool folder = it->is_directory(error);
                        if (error)
                            break;
                        if (folder || it->path().extension() == ".kans")
                        {
                            const auto path = it->path().lexically_relative(root).generic_u8string();
                            m_Choices.push_back({path + (folder ? "/" : ""), folder ? "Folder" : "Scene", path});
                        }
                    }
                    if (error)
                        m_PickerError = error.message();
                    std::sort(m_Choices.begin(), m_Choices.end(), [](const ExportChoice& a, const ExportChoice& b) {
                        return a.Label < b.Label;
                    });
                }
                ImGui::OpenPopup(popup);
            }
            ImGui::SetNextWindowSize({(std::min)(EditorTheme::Px(480), ImGui::GetIO().DisplaySize.x - 16), 0});
            if (!ImGui::BeginPopup(popup))
                return;
            const bool refresh = Picker::Filter() || ImGui::IsWindowAppearing();
            if (refresh)
            {
                m_Matches.clear();
                for (int i = 0; i < int(m_Choices.size()); ++i)
                    if (Picker::Matches(m_Choices[i].Label))
                        m_Matches.push_back(i);
            }
            if (!m_PickerError.empty())
                ImGui::TextWrapped("%s", m_PickerError.c_str());
            if (ImGui::BeginChild("Results", {0, ImGui::GetTextLineHeightWithSpacing() * 10}))
            {
                if (refresh)
                    ImGui::SetScrollY(0);
                ImGuiListClipper rows;
                rows.Begin(int(m_Matches.size()));
                if (!m_Matches.empty() && !Picker::Empty())
                    rows.IncludeItemByIndex(0);
                while (rows.Step())
                    for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i)
                    {
                        const auto& choice = m_Choices[m_Matches[i]];
                        ImGui::PushID(i);
                        if (Picker::Row(choice.Label.c_str(), false))
                            add(choice.Kind, choice.Value);
                        ImGui::PopID();
                    }
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        };
        picker(false);
        if (ImGui::GetContentRegionAvail().x > ImGui::GetItemRectSize().x + ImGui::CalcTextSize("Add asset").x +
                                                   ImGui::GetStyle().ItemSpacing.x +
                                                   2 * ImGui::GetStyle().FramePadding.x)
            ImGui::SameLine();
        picker(true);
        if (!PropertyGrid::BeginGroup("Always include"))
            return;
        for (size_t i = 0; i < m_Project.AlwaysInclude.size(); ++i)
        {
            const auto& row  = m_Project.AlwaysInclude[i];
            std::string name = row.Value;
            auto        path = root / fs::u8path(row.Value);
            if (row.Kind == "Asset")
            {
                path.clear();
                for (const auto& choice : m_ExportAssets)
                    if (choice.ID == AssetID::FromString(row.Value))
                    {
                        name = choice.Name;
                        path = choice.SourcePath;
                        break;
                    }
            }
            std::error_code error;
            const bool exists = row.Kind == "Folder" ? fs::is_directory(path, error) : fs::is_regular_file(path, error);
            ImGui::PushID(int(i));
            bool remove = false;
            if (PropertyGrid::Row(name.c_str(), row.Value.c_str(), false))
            {
                const float side  = ImGui::GetFrameHeight();
                const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(!exists ? "Missing" : row.Kind == "Source" ? "File" : row.Kind.c_str());
                ImGui::SameLine(right - side);
                remove = ImGui::Button(ICON_FA_XMARK, {side, side});
                ImGui::SetItemTooltip("Remove");
            }
            ImGui::PopID();
            if (remove)
            {
                m_Project.AlwaysInclude.erase(m_Project.AlwaysInclude.begin() + i);
                m_ExportPending = m_SavePending = true;
                break;
            }
        }
        if (!m_GameStatus.empty())
            PropertyGrid::Text("Save", m_GameStatus, true);
        PropertyGrid::EndGroup();
    }

    void ProjectSettingsPanel::DrawGame()
    {
        if (!PropertyGrid::BeginGroup("Game"))
            return;
        // The shipped game's start-up size and window mode; Play in the editor does not use them.
        const ProjectFile defaults;
        int               width = int(m_Project.GameResolution.x), height = int(m_Project.GameResolution.y);
        const int         widthDefault = int(defaults.GameResolution.x), heightDefault = int(defaults.GameResolution.y);
        if (PropertyGrid::Int("Resolution width", width, 1, 16384, &widthDefault))
            m_Project.GameResolution.x = uint32_t(std::clamp(width, 1, 16384)), m_GamePending = m_SavePending = true;
        if (PropertyGrid::Int("Resolution height", height, 1, 16384, &heightDefault))
            m_Project.GameResolution.y = uint32_t(std::clamp(height, 1, 16384)), m_GamePending = m_SavePending = true;
        const char* modes[]     = {"Windowed", "Fullscreen", "Windowed fullscreen"};
        const int   modeDefault = int(defaults.WindowMode);
        int         mode        = int(m_Project.WindowMode);
        if (PropertyGrid::Combo("Window mode", modes, 3, mode, &modeDefault))
        {
            m_Project.WindowMode = GameWindowMode(mode);
            m_GamePending = m_SavePending = true;
        }
        if (!m_GameStatus.empty())
            PropertyGrid::Text("Save", m_GameStatus, true);
        PropertyGrid::EndGroup();
    }

    void ProjectSettingsPanel::DrawAudio()
    {
        namespace Spatial                         = AudioSpatialEditing;
        const auto& p                             = EditorTheme::Colors();
        auto        values                        = m_Audio.Get();
        bool        changed                       = false;
        m_AudioBoxes                              = {};
        ComponentEditors::LastAudioSpatialBoxes() = {};
        const auto last = [] { return ImRect {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}; };
        if (!m_AudioStatus.empty())
            ImGui::TextColored(p.Danger, ICON_FA_TRIANGLE_EXCLAMATION "  %s", m_AudioStatus.c_str());
        ImGui::TextDisabled("Saved in %s. The editor's audio engine takes changes at once; sources and events "
                            "override them per sound.",
                            m_Audio.GetFile().filename().u8string().c_str());
        if (PropertyGrid::BeginGroup("Spatializer"))
        {
            const bool modified = values.DefaultSpatializer != AudioSpatializer::Panning;
            if (PropertyGrid::Row("Default spatializer",
                                  "What sources and events set to Inherit play with: Panning (speaker gains) or HRTF "
                                  "(binaural, for headphones; stereo output only)",
                                  modified))
            {
                ImGui::PushID("DefaultSpatializer");
                const char* names[]      = {"Panning", "HRTF"};
                const int   index        = int(values.DefaultSpatializer);
                const bool  open         = ImGui::BeginCombo("##value", names[index]);
                m_AudioBoxes.Spatializer = last();
                if (open)
                {
                    for (int i = 0; i < 2; ++i)
                    {
                        if (ImGui::Selectable(names[i], i == index) && i != index)
                            values.DefaultSpatializer = AudioSpatializer(i), changed = true;
                        m_AudioBoxes.SpatializerItems.emplace_back(i, last());
                    }
                    ImGui::EndCombo();
                }
                if (PropertyGrid::RowReset(modified))
                    values.DefaultSpatializer = AudioSpatializer::Panning, changed = true;
                ImGui::PopID();
            }
            const bool hrtfModified = values.HRTF.IsValid();
            if (PropertyGrid::Row("HRTF",
                                  "The head-related transfer function HRTF voices render with: Steam Audio's built-in "
                                  "one, or an imported .sofa file",
                                  hrtfModified))
            {
                ImGui::PushID("HRTF");
                const EditorAssetChoice* current = nullptr;
                for (const auto& choice : m_HRTFs)
                    if (choice.ID == values.HRTF)
                        current = &choice;
                const std::string preview = current ? AssetChoiceImport::Get().Label(
                                                          *current, std::filesystem::u8path(current->Name).stem().u8string()) :
                                            values.HRTF.IsValid() ?
                                                      std::string(ICON_FA_TRIANGLE_EXCLAMATION " (missing)") :
                                                      std::string("Built-in");
                const bool        open    = ImGui::BeginCombo("##value", preview.c_str());
                m_AudioBoxes.HRTF         = last();
                if (open)
                {
                    if (ImGui::Selectable("Built-in", !values.HRTF.IsValid()) && values.HRTF.IsValid())
                        values.HRTF = {}, changed = true;
                    m_AudioBoxes.HRTFItems.emplace_back(AssetID {}, last());
                    for (const auto& choice : m_HRTFs)
                    {
                        ImGui::PushID(choice.ID.ToString().c_str());
                        if (AssetChoiceRow(choice, std::filesystem::u8path(choice.Name).stem().u8string(),
                                              choice.ID == values.HRTF) &&
                            choice.ID != values.HRTF)
                            values.HRTF = choice.ID, changed = true;
                        m_AudioBoxes.HRTFItems.emplace_back(choice.ID, last());
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", choice.Name.c_str());
                        ImGui::PopID();
                    }
                    if (m_HRTFs.empty())
                        ImGui::TextDisabled("Add a .sofa file to the project to choose one");
                    ImGui::EndCombo();
                }
                if (PropertyGrid::RowReset(hrtfModified))
                    values.HRTF = {}, changed = true;
                ImGui::PopID();
            }
            if (m_Engine && m_Engine->IsInitialized() && !m_Engine->IsHRTFAvailable())
                m_AudioBoxes.HRTFNote = "Steam Audio is not available: HRTF voices are panned.";
            else if (!m_Audio.GetHRTFError().empty())
                m_AudioBoxes.HRTFNote =
                    "Could not load the HRTF (" + m_Audio.GetHRTFError() + "); the built-in one plays.";
            if (!m_AudioBoxes.HRTFNote.empty() && PropertyGrid::Row(""))
            {
                ImGui::PushStyleColor(ImGuiCol_Text, p.Warning);
                ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION " %s", m_AudioBoxes.HRTFNote.c_str());
                ImGui::PopStyleColor();
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Default occlusion"))
        {
            changed |= ComponentEditors::AudioOcclusionRows(
                values.DefaultOcclusion, nullptr, AudioOcclusionSettings {}, "the built-in default");
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Occlusion budget"))
        {
            int       rays    = int(values.MaxOcclusionRaysPerFrame);
            const int raysDef = int(DefaultMaxOcclusionRaysPerFrame);
            if (PropertyGrid::Row("Max occlusion rays per frame",
                                  "Rays the main thread casts per frame at most, shared by every occluded voice "
                                  "(the most audible first); voices over the budget wait for a later frame",
                                  rays != raysDef))
            {
                ImGui::PushID("Rays");
                if (ImGui::DragInt("##value",
                                   &rays,
                                   0.25f,
                                   1,
                                   int(Spatial::MaxRaysPerFrameLimit),
                                   "%d",
                                   ImGuiSliderFlags_AlwaysClamp))
                    values.MaxOcclusionRaysPerFrame = uint32_t(rays), changed = true;
                m_AudioBoxes.Rays = last();
                if (PropertyGrid::RowReset(rays != raysDef))
                    values.MaxOcclusionRaysPerFrame = DefaultMaxOcclusionRaysPerFrame, changed = true;
                ImGui::PopID();
            }
            int       stale    = int(values.OcclusionStaleFrames);
            const int staleDef = int(DefaultOcclusionStaleFrames);
            if (PropertyGrid::Row("Occlusion stale frames",
                                  "How many frames a voice keeps its last occlusion result before it is cast again; "
                                  "higher saves rays, lower follows moving walls sooner",
                                  stale != staleDef))
            {
                ImGui::PushID("Stale");
                if (ImGui::DragInt("##value",
                                   &stale,
                                   0.1f,
                                   1,
                                   int(Spatial::MaxStaleFramesLimit),
                                   "%d frames",
                                   ImGuiSliderFlags_AlwaysClamp))
                    values.OcclusionStaleFrames = uint32_t(stale), changed = true;
                m_AudioBoxes.Stale = last();
                if (PropertyGrid::RowReset(stale != staleDef))
                    values.OcclusionStaleFrames = DefaultOcclusionStaleFrames, changed = true;
                ImGui::PopID();
            }
            PropertyGrid::EndGroup();
        }
        if (changed)
        {
            if (auto error = m_Audio.Apply(values, m_Engine, m_Assets))
                m_AudioStatus = *error;
            else
            {
                m_SavePending = true;
                if (m_AudioChanged)
                    m_AudioChanged(m_Audio.Get());
            }
        }
    }

    void ProjectSettingsPanel::DrawPhysics()
    {
        static const PhysicsSettings defaults;
        auto                         settings = m_Physics.Get();
        bool                         changed  = false;
        if (!m_Status.empty())
            ImGui::TextColored(EditorTheme::Colors().Danger, ICON_FA_TRIANGLE_EXCLAMATION "  %s", m_Status.c_str());
        ImGui::TextDisabled("Saved in %s. A running scene keeps the settings it started with.",
                            m_Physics.GetFile().filename().u8string().c_str());
        if (PropertyGrid::BeginGroup("Simulation"))
        {
            changed |= PropertyGrid::Vec3("Gravity", settings.Gravity, defaults.Gravity, 0.05f);
            // The fixed step as a rate, which is how it is usually chosen.
            float       rate        = float(1.0 / settings.FixedTimeStep);
            const float rateDefault = float(1.0 / defaults.FixedTimeStep);
            if (PropertyGrid::Float("Fixed rate", rate, 0.5f, 1.0f, 1000.0f, "%.1f Hz", &rateDefault))
            {
                settings.FixedTimeStep = 1.0 / double(std::clamp(rate, 1.0f, 1000.0f));
                changed                = true;
            }
            int       substeps        = int(settings.MaxSubStepsPerFrame);
            const int substepsDefault = int(defaults.MaxSubStepsPerFrame);
            if (PropertyGrid::Int("Max steps per frame", substeps, 1, 64, &substepsDefault))
                settings.MaxSubStepsPerFrame = uint32_t(std::clamp(substeps, 1, 64)), changed = true;
            int position = int(settings.SolverPositionIterations), velocity = int(settings.SolverVelocityIterations);
            const int positionDefault = int(defaults.SolverPositionIterations),
                      velocityDefault = int(defaults.SolverVelocityIterations);
            if (PropertyGrid::Int("Position iterations", position, 1, 255, &positionDefault))
                settings.SolverPositionIterations = uint32_t(std::clamp(position, 1, 255)), changed = true;
            if (PropertyGrid::Int("Velocity iterations", velocity, 1, 255, &velocityDefault))
                settings.SolverVelocityIterations = uint32_t(std::clamp(velocity, 1, 255)), changed = true;
            changed |= PropertyGrid::Float("Bounce threshold",
                                           settings.BounceThreshold,
                                           0.01f,
                                           0.0f,
                                           100.0f,
                                           "%.2f m/s",
                                           &defaults.BounceThreshold);
            changed |= PropertyGrid::Float(
                "Sleep threshold", settings.SleepThreshold, 0.0005f, 0.0f, 10.0f, "%.4f", &defaults.SleepThreshold);
            int       workers        = int(settings.WorkerThreads);
            const int workersDefault = int(defaults.WorkerThreads);
            if (PropertyGrid::Int("Worker threads", workers, 0, 64, &workersDefault))
                settings.WorkerThreads = uint32_t(std::clamp(workers, 0, 64)), changed = true;
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Contacts and queries"))
        {
            int       contacts        = int(settings.MaxContactsPerPair);
            const int contactsDefault = int(defaults.MaxContactsPerPair);
            if (PropertyGrid::Int("Max contacts per pair", contacts, 1, 4096, &contactsDefault))
                settings.MaxContactsPerPair = uint32_t(std::clamp(contacts, 1, 4096)), changed = true;
            changed |= PropertyGrid::Checkbox(
                "Queries hit triggers", settings.QueriesHitTriggers, &defaults.QueriesHitTriggers);
            changed |= PropertyGrid::Checkbox(
                "Kinematic contact pairs", settings.EnableKinematicPairs, &defaults.EnableKinematicPairs);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Default material"))
        {
            changed |= ComponentEditors::PhysicsMaterialRows(settings.DefaultMaterial);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Debug drawing", nullptr, nullptr, false))
        {
            // Saved with the project (games draw them too); the viewport's View menu adds its own.
            const std::pair<PhysicsDebugFlags, const char*> flags[] = {
                {PhysicsDebugFlags::Colliders, "Colliders"},
                {PhysicsDebugFlags::CentersOfMass, "Centers of mass"},
                {PhysicsDebugFlags::Sleeping, "Sleeping bodies"},
                {PhysicsDebugFlags::Contacts, "Contacts"},
                {PhysicsDebugFlags::Joints, "Joints"},
            };
            for (const auto& [flag, name] : flags)
            {
                bool       on    = uint32_t(settings.DebugDraw) & uint32_t(flag);
                const bool reset = false;
                if (PropertyGrid::Checkbox(name, on, &reset))
                {
                    settings.DebugDraw = PhysicsDebugFlags(on ? uint32_t(settings.DebugDraw) | uint32_t(flag) :
                                                                uint32_t(settings.DebugDraw) & ~uint32_t(flag));
                    changed            = true;
                }
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Layers", nullptr, nullptr, false))
        {
            for (uint32_t i = 0; i < 32; ++i)
            {
                ImGui::PushID(int(i));
                const std::string label = "Layer " + std::to_string(i);
                if (PropertyGrid::Row(label.c_str(), nullptr, settings.LayerNames[i] != defaults.LayerNames[i]))
                    changed |= ImGui::InputText("##name", &settings.LayerNames[i]);
                ImGui::PopID();
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Layer collision matrix"))
        {
            PropertyGrid::BeginFree();
            DrawCollisionMatrix(settings, changed);
            PropertyGrid::EndFree();
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Physics 2D"))
        {
            ImGui::PushID("Physics2D");
            auto flat = m_Physics.Get2D();
            int plane = flat.XZ ? 1 : 0;
            const char* planes[] = {"XY", "XZ"};
            bool modified = PropertyGrid::Combo("Plane", planes, 2, plane);
            flat.XZ = plane == 1;
            modified |= PropertyGrid::Float("Gravity X", flat.Gravity.x, .05f);
            modified |= PropertyGrid::Float(flat.XZ ? "Gravity Z" : "Gravity Y", flat.Gravity.y, .05f);
            auto matrix = settings;
            matrix.CollisionMatrix = flat.CollisionMatrix;
            PropertyGrid::BeginFree();
            DrawCollisionMatrix(matrix, modified);
            PropertyGrid::EndFree();
            if (modified)
            {
                flat.CollisionMatrix = matrix.CollisionMatrix;
                m_Physics.Apply2D(flat);
                m_SavePending = true;
            }
            ImGui::PopID();
            PropertyGrid::EndGroup();
        }
        if (changed)
        {
            if (auto error = m_Physics.Apply(settings))
                m_Status = *error;
            else
                m_SavePending = true;
        }
    }

    void ProjectSettingsPanel::DrawCollisionMatrix(PhysicsSettings& settings, bool& changed)
    {
        ImGui::Checkbox("Show all 32 layers", &m_AllLayers);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Otherwise only renamed layers (and Default) are shown");
        const auto layers = PhysicsEditing::MatrixLayers(settings, m_AllLayers);
        // Rows list the layers top-down, columns right-to-left, so each pair has one box (Unity's triangle).
        float labelWidth = 0.0f;
        for (uint32_t layer : layers)
            labelWidth = std::max(labelWidth, ImGui::CalcTextSize(settings.LayerNames[layer].c_str()).x);
        const float  cell   = ImGui::GetFrameHeight();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImU32  text   = ImGui::GetColorU32(ImGuiCol_Text);
        const float  header = labelWidth + EditorTheme::Px(6.0f);
        const float  left   = origin.x + labelWidth + EditorTheme::Px(8.0f);
        const size_t count  = layers.size();
        // Column headings: names standing on the grid.
        for (size_t c = 0; c < count; ++c)
        {
            const uint32_t layer = layers[count - 1 - c];
            VerticalText({left + c * cell + (cell - ImGui::GetTextLineHeight()) * 0.5f, origin.y + header},
                         settings.LayerNames[layer].c_str(),
                         text);
        }
        for (size_t r = 0; r < count; ++r)
        {
            const uint32_t row = layers[r];
            const float    y   = origin.y + header + EditorTheme::Px(4.0f) + r * cell;
            ImGui::SetCursorScreenPos({origin.x + labelWidth - ImGui::CalcTextSize(settings.LayerNames[row].c_str()).x,
                                       y + ImGui::GetStyle().FramePadding.y});
            ImGui::TextUnformatted(settings.LayerNames[row].c_str());
            // Row r has the columns down to its own layer.
            for (size_t c = 0; c + r < count; ++c)
            {
                const uint32_t column = layers[count - 1 - c];
                ImGui::SetCursorScreenPos({left + c * cell, y});
                ImGui::PushID(int(row * 32 + column));
                bool collide = settings.LayersCollide(row, column);
                if (ImGui::Checkbox("##pair", &collide))
                {
                    PhysicsEditing::ToggleLayerCollision(settings, row, column);
                    changed = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s / %s", settings.LayerNames[row].c_str(), settings.LayerNames[column].c_str());
                ImGui::PopID();
            }
        }
        ImGui::SetCursorScreenPos({origin.x, origin.y + header + EditorTheme::Px(4.0f) + count * cell});
        ImGui::Dummy({left - origin.x + count * cell, EditorTheme::Px(4.0f)});
    }
} // namespace Kans
