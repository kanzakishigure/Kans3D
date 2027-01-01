#include "TimelinePanel.h"
#include <chrono>
#include <cstdio>
#include <exception>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineAudioPlayer.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "../../Debug/CaptureControls.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Docking/PanelFocus.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    namespace
    {
        int FreeTakeNumber(const std::string& name, int number, std::string& problem)
        {
            const auto      folder = KansFileSystem::GetAssetFolder() / "Takes";
            std::error_code error;
            while (std::filesystem::exists(TimelineTake::File(folder, name, number), error))
                ++number;
            if (error)
                problem = error.message();
            return number;
        }
    } // namespace

    std::string TimelinePanel::TakeName() const
    {
        if (!Recorder.Name.empty())
            return Recorder.Name;
        if (m_Loaded && m_Scene == GetScene())
            return m_File.stem().u8string();
        return GetScene() ? GetScene()->GetName() : "";
    }

    std::string TimelinePanel::SourceNames() const
    {
        std::string names;
        auto        append = [&](const std::string& name) {
            if (!names.empty())
                names += ", ";
            names += name;
        };
        if (auto scene = GetScene())
        {
            for (const auto& source : Recorder.Sources)
            {
                if (!source.Enabled)
                    continue;
                auto entity = scene->GetEntityByUUID(source.Target);
                if (!entity)
                    continue;
                auto readable = [&](const std::string& path) {
                    glm::vec4 value {};
                    return TimelineProperty(*scene, entity, path, value, false);
                };
                if (source.Transform || source.Active ||
                    std::any_of(source.Properties.begin(), source.Properties.end(), readable))
                    append(EntityLabel(entity));
            }
            if (Recorder.RuntimeSpawns && Recorder.Options.IncludeSpawned &&
                (Recorder.Options.SpawnTransform || Recorder.Options.SpawnActive) &&
                (Recorder.StartPlay || (m_PlayMode && m_PlayMode())))
                append("Runtime spawns");
        }
        return names;
    }

    void TimelinePanel::StartTake(bool selection)
    {
        if (TakeBusy() || !GetScene() || (!selection && SourceNames().empty()))
            return;
        m_Take.Sources           = Recorder.Sources;
        m_Take.Options           = Recorder.Options;
        m_Take.Options.Countdown = 0;
        if (selection)
        {
            m_Take.Sources.clear();
            for (auto entity : m_Hierarchy.GetSelection())
                m_Take.Sources.push_back({entity.GetUUID()});
        }
        m_TakeScene = GetScene();
        m_TakeName  = TakeName();
        if (m_NumberName != m_TakeName)
        {
            m_Number     = 1;
            m_NumberName = m_TakeName;
        }
        std::string problem;
        m_Number = FreeTakeNumber(m_TakeName, m_Number, problem);
        if (!problem.empty())
        {
            m_TakeMessage = problem;
            return;
        }
        m_GameTake      = m_PlayMode && m_PlayMode();
        m_StopAfterTake = !m_GameTake && Recorder.StartPlay;
        m_Take.Options.IncludeSpawned &= Recorder.RuntimeSpawns && (m_GameTake || m_StopAfterTake);
        m_Remaining = Recorder.Options.Countdown;
        m_StartTime = TakeClock::now();
        m_Counting  = m_Remaining > 0;
        if (!m_Counting)
            BeginTake();
    }

    bool TimelinePanel::RememberEditScene(Scene& scene)
    {
        m_Take.RememberScene(scene);
        if (!HasChanges() || !m_Loaded || &scene != GetScene())
            return true;

        // Only the runtime Player is transient in a scene snapshot. Keep the component's
        // source, bindings and the open documents unchanged across Play and Stop.
        std::map<AssetID, Ref<const TimelineAsset>> open;
        for (const auto& parent : m_Parents)
            open[parent.ID] = CreateRef<TimelineAsset>(parent.Data);
        open[m_Asset]    = CreateRef<TimelineAsset>(m_Data);
        const auto root  = m_Parents.empty() ? m_Asset : m_Parents.front().ID;
        auto       valid = ValidateTimelineTree(open.at(root)->GetData(), root, [&](AssetID id) {
            auto found = open.find(id);
            return found == open.end() ? ChildAsset(id) : found->second;
        });
        if (auto error = std::get_if<AssetError>(&valid))
        {
            m_Status = "Cannot play the open timeline. " + error->Message;
            return false;
        }
        for (auto entity : Players())
        {
            auto& c     = entity.GetComponent<TimelinePlayerComponent>();
            auto  found = open.find(c.Timeline);
            if (found == open.end() || (!c.Timeline.IsValid() && entity.GetUUID() != m_Owner))
                continue;
            auto player       = CreateRef<TimelinePlayer>(scene, entity.GetUUID(), found->second);
            player->Timelines = open;
            m_PreviousPlayers.emplace_back(entity.GetUUID(), c.Player);
            c.Player = std::move(player);
        }
        return true;
    }

    void TimelinePanel::PlayFailed()
    {
        for (auto& [id, player] : m_PreviousPlayers)
            if (auto entity = GetScene()->GetEntityByUUID(id); entity && entity.HasComponent<TimelinePlayerComponent>())
                entity.GetComponent<TimelinePlayerComponent>().Player = std::move(player);
        m_PreviousPlayers.clear();
    }

    void TimelinePanel::PlayStarted()
    {
        m_PreviousPlayers.clear();
        if (m_Waiting)
        {
            m_Waiting  = false;
            m_GameTake = true;
            BeginTake();
        }
        else if (TakeBusy() && !m_GameTake)
            EndTake("Play started.");
    }

    void TimelinePanel::BeginTake()
    {
        m_Counting = false;
        if (m_StopAfterTake && !m_GameTake)
        {
            // StartPlay may wait for imports, compilation or a save prompt.
            m_Waiting = true;
            if (!m_TakeTransport)
                return EndTake("Play unavailable.");
            m_TakeTransport(true);
            if (m_Waiting && m_PlayMode && m_PlayMode())
                PlayStarted();
            return;
        }
        if (!m_GameTake)
            m_Take.RememberScene(*m_TakeScene);
        m_Take.Begin(*m_TakeScene, std::clamp(Recorder.Rate, 1, 240));
        m_Recording = true;
        m_StartTime = TakeClock::now();
    }

    void TimelinePanel::TickTake(bool playing, bool switched, bool waiting)
    {
        if (switched && playing && GetScene())
            m_Take.RememberScene(*GetScene());
        if (!TakeBusy())
            return;
        if (switched || GetScene() != m_TakeScene)
            return StopTake(GetScene() ? "Scene changed." : "Scene deleted.");
        if (m_Waiting)
        {
            if (playing)
                PlayStarted();
            else if (!waiting)
                EndTake("Play did not start.");
            return;
        }
        if (playing != m_GameTake)
            return EndTake(playing ? "Play started." : "Play stopped.");
        double elapsed = std::chrono::duration<double>(TakeClock::now() - m_StartTime).count();
        if (m_Counting)
        {
            m_Remaining = Recorder.Options.Countdown - elapsed;
            if (m_Remaining <= 0)
                BeginTake();
        }
        else if (playing)
            m_Take.Advance(*m_TakeScene);
        else
            m_Take.Sample(*m_TakeScene, elapsed);
    }

    std::string TimelinePanel::TakeTime() const { return m_Recording ? Seconds(m_Take.Elapsed) : ""; }

    void TimelinePanel::EndTake(const char* reason)
    {
        m_StopAfterTake = false;
        if (TakeBusy())
            StopTake(reason);
    }

    void TimelinePanel::StopTake(const char* reason)
    {
        m_Counting = m_Waiting = false;
        m_TakeMessage          = reason;
        m_TakeBuild.clear();
        if (!m_Recording)
        {
            m_TakeMessage += " Recording cancelled.";
            return;
        }
        m_Recording = false;
        if (m_StopAfterTake && m_PlayMode && m_PlayMode())
            m_TakeTransport(false);
        try
        {
            m_Take.Finish();
            m_TakeMessage += m_Take.Warning;
            if (!m_Take.Data.Length || m_Take.Data.Bindings.empty())
            {
                m_TakeMessage += " No samples recorded.";
                return;
            }
            auto path = TimelineTake::Save(
                KansFileSystem::GetAssetFolder() / "Takes", m_TakeName, m_Take.Data, std::fwrite, m_Number);
            m_Number = 1;
            m_NumberName.clear();
            m_TakesFolder.clear();
            m_LastTakeFile = path;
            m_TakeMessage  = "Saved " + path.stem().u8string() + (m_TakeMessage.empty() ? "" : "  " + m_TakeMessage);
            m_TakeBuild = BuildSavedSource(m_Service, path);
        }
        catch (const std::exception& error)
        {
            m_TakeMessage += error.what();
        }
    }

    void TimelinePanel::RefreshTakes()
    {
        auto folder = KansFileSystem::GetAssetFolder() / "Takes";
        try
        {
            auto stamp = std::filesystem::exists(folder) ? std::filesystem::last_write_time(folder) :
                                                           std::filesystem::file_time_type {};
            if (m_TakesFolder == folder && stamp == m_TakesStamp)
                return;
            m_Recent.clear();
            m_ListError.clear();
            std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
            if (std::filesystem::exists(folder))
                for (auto& item : std::filesystem::directory_iterator(folder))
                    if (item.path().extension() == ".timeline")
                        files.emplace_back(item.last_write_time(), item.path());
            std::sort(files.rbegin(), files.rend());
            for (auto& [time, path] : files)
            {
                if (m_Recent.size() == 10)
                    break;
                auto& take = m_Recent.emplace_back();
                take.File  = Canonical(path);
                auto date  = std::chrono::system_clock::to_time_t(
                    std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                                           time - decltype(stamp)::clock::now()));
                char buffer[32];
                if (auto local = std::localtime(&date))
                    if (std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M", local))
                        take.Date = buffer;
                try
                {
                    std::ifstream input(path);
                    if (!input)
                        throw std::runtime_error("Cannot read " + path.u8string());
                    auto data   = DecodeTimelineNode(YAML::Load(input));
                    take.Length = data.Length;
                    // TimelineTake encodes existing actor UUIDs in its binding IDs.
                    for (auto& binding : data.Bindings)
                        if (binding.Kind != TimelineBindingKind::Spawnable && binding.ID.compare(0, 5, "Actor") == 0)
                            take.Bindings.emplace(binding.ID, std::stoull(binding.ID.substr(5)));
                }
                catch (const std::exception& error)
                {
                    take.Error = error.what();
                }
            }
            m_TakesFolder = folder;
            m_TakesStamp  = stamp;
        }
        catch (const std::exception& error)
        {
            m_ListError = error.what();
        }
    }

    AssetID TimelinePanel::PublishedTake(const SavedTake& take) const
    {
        for (auto& choice : m_Choices)
            if (choice.Imported && choice.Type == AssetType::Timeline && Canonical(choice.SourcePath) == take.File)
                return choice.ID;
        return {};
    }

    bool TimelinePanel::InsertTake(const SavedTake& take)
    {
        auto id = PublishedTake(take);
        if (!m_Loaded || IsReadOnly() || (m_PlayMode && m_PlayMode()) || !id.IsValid())
            return false;
        TimelineSubsequence section;
        section.Child    = id;
        section.Start    = m_Time;
        section.End      = m_Time + take.Length;
        section.Entities = take.Bindings;
        m_Status         = InsertSections({section}, SIZE_MAX, true);
        return m_Status.empty();
    }

    bool TimelinePanel::ApplyPendingPlayers()
    {
        if (!GetScene() || GetScene() != m_Scene || (m_PlayMode && m_PlayMode()))
            return false;
        bool assigned = false;
        for (auto it = m_PendingPlayers.begin(); it != m_PendingPlayers.end();)
        {
            auto            entity = GetScene()->GetEntityByUUID(it->first);
            auto            id     = FileID(it->second);
            std::error_code error;
            if (!entity || !entity.HasComponent<TimelinePlayerComponent>() ||
                entity.GetComponent<TimelinePlayerComponent>().Timeline.IsValid() ||
                !std::filesystem::is_regular_file(it->second, error))
                Notice("Player or file changed. Could not assign " + it->second.filename().u8string());
            else if (!id.IsValid())
            {
                ++it;
                continue;
            }
            else
            {
                entity.PatchComponent<TimelinePlayerComponent>([&](auto& component) { component.Timeline = id; });
                for (auto* stack : {&m_Back, &m_Forward})
                    for (auto& visit : *stack)
                        if (visit.Owner == it->first && visit.Path.front().File == it->second)
                            visit.Path.front().ID = id;
                if (m_Owner == it->first)
                {
                    if (m_Parents.empty())
                        m_Asset = id;
                    else
                        m_Parents.front().ID = id;
                }
                assigned = true;
            }
            it = m_PendingPlayers.erase(it);
        }
        return assigned;
    }

    void TimelinePanel::SyncScene()
    {
        auto scene = GetScene();
        if (scene != m_Scene)
        {
            m_DropMenu.reset();
            if (m_Scene || m_Loaded)
            {
                DiscardPreview();
                m_Back.clear();
                m_Forward.clear();
                m_Files.clear();
                m_Pinned = false;
                if (!HasChanges())
                    DiscardChanges();
                else
                {
                    m_Owner  = 0;
                    m_Pinned = true;
                }
                Notice(
                    m_PendingPlayers.empty() ?
                        "Scene changed. Previous timeline bindings cleared." :
                        "Scene changed. New timeline files were kept, but pending player assignments were cancelled.");
                m_PendingPlayers.clear();
            }
            m_Scene = scene;
            m_Selection.clear();
        }
    }

    void TimelinePanel::Notice(std::string message)
    {
        m_Notice      = std::move(message);
        m_NoticeUntil = (ImGui::GetCurrentContext() ? ImGui::GetTime() : 0) + 8;
    }

    void TimelinePanel::Refresh()
    {
        SyncScene();
        bool play = m_PlayMode && m_PlayMode();
        if (play != m_WasPlayMode)
        {
            m_WasPlayMode = play;
            m_Drag        = DragKind::None;
            if (play)
            {
                DiscardPreview();
                m_Follow.Follow(m_Owner);
            }
        }
        auto* player = Component();
        auto  root   = m_Parents.empty() ? m_Asset : m_Parents.front().ID;
        if (m_Owner && (!player || player->Timeline != root))
        {
            m_AutoKey = false;
            StopPreview();
            m_Owner          = 0;
            m_Pinned         = m_Loaded;
            const auto& file = m_Parents.empty() ? m_File : m_Parents.front().File;
            if (!file.empty() && std::find(m_Files.begin(), m_Files.end(), file) == m_Files.end())
                m_Files.push_back(file);
            Notice(player ? "The player's timeline was replaced. The original file is still open." :
                            "Timeline Player deleted. Scene bindings cleared.");
        }
        if (!m_Loaded)
        {
            m_CheckedChange.reset();
            m_FileNotice.clear();
        }
        if (m_Loaded)
        {
            if (!m_Asset.IsValid() && !m_Owner)
                m_Asset = FileID(m_File);
            std::error_code error;
            auto            time = std::filesystem::last_write_time(m_File, error);
            if (error || time == m_Source.Modified || m_CheckedChange != time)
            {
                m_CheckedChange.reset();
                m_FileNotice.clear();
            }
            if (error)
            {
                auto path = SourcePath(m_Asset);
                if (!path.empty() && path != m_File && std::filesystem::is_regular_file(path, error))
                    FileMoved(std::filesystem::path(m_File), path);
                else
                    m_FileNotice =
                        "Timeline moved or deleted. Restore " + m_File.filename().u8string() + " before saving.";
            }
            else if (time != m_Source.Modified && !m_CheckedChange)
            {
                if (m_Dirty)
                {
                    std::ifstream input(m_File, std::ios::binary);
                    if (input && std::string(std::istreambuf_iterator<char>(input), {}) == m_Source.Text)
                        m_Source.Modified = time;
                    else
                    {
                        if (input)
                            m_CheckedChange = time;
                        m_FileNotice =
                            "Timeline changed outside the editor. Restore the original or discard your edits.";
                    }
                }
                else
                {
                    Reload(true);
                }
            }
        }
        else if (m_Asset.IsValid() && m_File.empty() && !SourcePath(m_Asset).empty())
            Load();

        std::vector<UUID> selection;
        for (auto entity : m_Hierarchy.GetSelection())
            selection.push_back(entity.GetUUID());
        auto selected = m_Hierarchy.GetSelected();
        if (!m_Pinned && selection != m_Selection && selected && selected.HasComponent<TimelinePlayerComponent>() &&
            selected.GetUUID() != m_Owner)
        {
            Open(selected);
            return;
        }
        m_Selection = std::move(selection);
    }

    void TimelinePanel::DrawTakes()
    {
        SyncScene();
        if (!PropertyGrid::BeginGroup("Takes"))
            return;
        PropertyGrid::BeginFree();
        RefreshTakes();
        UpdateSavedStatus(m_Service, m_LastTakeFile, m_TakeBuild);
        if (!m_TakeMessage.empty())
            ImGui::TextWrapped("%s", m_TakeMessage.c_str());
        if (!m_TakeBuild.empty() && m_TakeBuild != "Saved." && m_TakeBuild != "Saved; building...")
            ImGui::TextWrapped("%s", m_TakeBuild.c_str());
        if (!m_Loaded)
        {
            ImGui::TextWrapped("Open a timeline to add takes to it");
            if (ImGui::Button("Open timeline"))
                ImGui::OpenPopup("##takeTimeline");
            if (ImGui::BeginPopup("##takeTimeline"))
            {
                DrawChoices(true);
                ImGui::EndPopup();
            }
        }
        if (!m_ListError.empty())
            ImGui::TextWrapped("%s", m_ListError.c_str());
        if (m_Recent.empty())
            ImGui::TextDisabled("No takes in this project yet.");
        for (auto& take : m_Recent)
        {
            auto name = take.File.stem().u8string();
            ImGui::PushID(name.c_str());
            ImGui::TextWrapped("%s", name.c_str());
            ImGui::TextDisabled("%s   %s", Seconds(take.Length).c_str(), take.Date.c_str());
            if (!take.Error.empty())
                ImGui::TextWrapped("%s", take.Error.c_str());
            auto id = PublishedTake(take);
            if (ImGui::Button("Open"))
                OpenFile(take.File);
            ImGui::SameLine();
            const char* reason = !m_Loaded                            ? "Open a timeline first." :
                                 m_PlayMode && m_PlayMode()           ? "Stop Play before adding a take." :
                                 IsReadOnly() || m_Data.PatternPreset ? "Open an editable timeline to add takes." :
                                 !take.Error.empty()                  ? "Fix the take error above and rebuild it." :
                                 !id.IsValid() ? "Wait for the take to build or import it in the Content Browser." :
                                                 nullptr;
            ImGui::BeginDisabled(reason);
            if (ImGui::Button("Add to timeline") && !InsertTake(take))
                m_TakeMessage = GetStatus();
            ImGui::EndDisabled();
            DisabledTooltip(reason);
            ImGui::PopID();
        }
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
    }

    void TimelinePanel::DrawRecord()
    {
        ImGui::SameLine();
        TakeButton(true);
    }

    void TimelinePanel::TakeButton(bool transport)
    {
        using EditorTheme::Px;
        const bool busy      = TakeBusy();
        auto       names     = busy ? std::string {} : SourceNames();
        bool       selection = transport && !busy && names.empty();
        if (selection)
            for (auto entity : m_Hierarchy.GetSelection())
            {
                if (!names.empty())
                    names += ", ";
                names += EntityLabel(entity);
            }
        const float  size = transport ? ImGui::GetFrameHeight() : Px(54);
        const auto   pos  = ImGui::GetCursorScreenPos();
        const ImVec2 center {pos.x + size / 2, pos.y + size / 2};
        ImGui::BeginDisabled(!transport && !busy && names.empty());
        const bool pressed = ImGui::InvisibleButton("###RecordTake", {size, size});
        CaptureControls::Record("Record take", ImGui::GetItemID());
        auto draw = ImGui::GetWindowDrawList();
        auto red  = ImGui::GetColorU32(ImVec4(1, ImGui::IsItemHovered() ? .38f : .18f, .21f, 1));
        if (!transport)
            draw->AddCircle(center, size * .46f, red, 0, Px(2));
        if (busy)
        {
            float r = size * .24f;
            draw->AddRectFilled({center.x - r, center.y - r}, {center.x + r, center.y + r}, red, Px(2));
        }
        else
            draw->AddCircleFilled(center, size * .34f, red);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",
                              busy          ? (m_Recording ? "Stop recording" : "Cancel recording") :
                              names.empty() ? (transport ? "Open Take Recorder" :
                                                           "Enable a source and choose a property to record.") :
                                              ("Record " + names).c_str());
        if (transport && busy)
        {
            ImGui::SameLine();
            ImGui::TextColored({1, .3f, .3f, 1},
                               "%s",
                               m_Waiting ? "Waiting" : Seconds(m_Counting ? m_Remaining : m_Take.Elapsed).c_str());
        }
        if (!pressed)
            return;
        if (busy)
            StopTake();
        else if (names.empty())
        {
            if (ShowRecorder)
                ShowRecorder();
        }
        else
            StartTake(selection);
    }

    void TimelinePanel::DrawTakeRecorder()
    {
        using EditorTheme::Px;
        const auto  start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        if (!GetScene())
        {
            ImGui::TextDisabled("Open a scene to record.");
            DrawTakes();
            return;
        }
        std::string problem;
        auto        freeNumber = [&](int number) { return FreeTakeNumber(TakeName(), number, problem); };
        if (!TakeBusy() && m_NumberName != TakeName())
        {
            m_NumberName = TakeName();
            m_Number     = freeNumber(1);
        }
        int next = freeNumber(m_Number);
        if (ImGui::BeginTable("##header", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthFixed, Px(58));
            ImGui::TableSetupColumn("Take", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!TakeBusy() && (next != m_Number || !problem.empty()));
            TakeButton(false);
            ImGui::EndDisabled();
            if (!TakeBusy() && (next != m_Number || !problem.empty()) &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(
                    "%s", problem.empty() ? "Take number in use. Choose the next free number." : problem.c_str());
            ImGui::TableNextColumn();
            if (TakeBusy())
            {
                ImGui::Text("%s  #%03d", m_TakeName.c_str(), m_Number);
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * (m_Counting ? 2.2f : 1.45f));
                ImGui::TextColored({1, .29f, .29f, 1},
                                   "%s",
                                   m_Counting ? std::to_string(int(std::ceil(m_Remaining))).c_str() :
                                   m_Waiting  ? "Waiting for Play" :
                                                TakeTime().c_str());
                ImGui::PopFont();
            }
            else
            {
                PropertyGrid::Begin("Take", 70);
                if (PropertyGrid::Row("Name"))
                    ImGui::InputTextWithHint("##name", TakeName().c_str(), &Recorder.Name);
                if (PropertyGrid::Row("Number"))
                {
                    if (ImGui::InputInt("##number", &m_Number))
                    {
                        m_Number = std::clamp(m_Number, 1, 99999999);
                        next     = freeNumber(m_Number);
                    }
                }
                PropertyGrid::End();
            }
            ImGui::EndTable();
        }
        if (m_Recording)
            ImGui::GetWindowDrawList()->AddRect(
                start, {start.x + width, ImGui::GetCursorScreenPos().y}, IM_COL32(245, 55, 65, 255), Px(4), 0, Px(2));
        if (!problem.empty())
            ImGui::TextWrapped("%s", problem.c_str());
        if (!TakeBusy() && next != m_Number)
        {
            ImGui::Text("Take %d is taken.", m_Number);
            ImGui::SameLine();
            if (ImGui::Button(("Use " + std::to_string(next) + "###NextFree").c_str()))
                m_Number = next;
        }
        if (!TakeBusy() && SourceNames().empty())
            ImGui::TextWrapped("Add or enable a source and choose at least one property. Runtime spawns require Play.");
        ImGui::BeginDisabled(TakeBusy());
        const bool wide = width >= Px(720);
        if (ImGui::BeginTable("##settings", wide ? 3 : 1))
        {
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Rate", 90);
            PropertyGrid::Int("Frame rate", Recorder.Rate, 1, 240);
            PropertyGrid::End();
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Delay", 90);
            PropertyGrid::Float("Countdown", Recorder.Options.Countdown, .1f, 0, 60, "%.1f s");
            PropertyGrid::End();
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Play", 196);
            PropertyGrid::Checkbox("Start Play when recording", Recorder.StartPlay);
            PropertyGrid::End();
            ImGui::EndTable();
        }
        DrawSources();
        DrawDetails();
        if (PropertyGrid::BeginGroup("Advanced", nullptr, nullptr, false))
        {
            auto& options = Recorder.Options;
            PropertyGrid::Float("Teleport distance", options.TeleportDistance, .1f, 0, 10000, "%.2f m");
            PropertyGrid::Float("Position", options.Position, .0001f, 0, 100, "%.4f m");
            PropertyGrid::Float("Rotation", options.Degrees, .01f, 0, 180, "%.2f deg");
            PropertyGrid::Float("Other values", options.Percent, .01f, 0, 100, "%.2f %%");
            PropertyGrid::EndGroup();
        }
        ImGui::EndDisabled();
        if (TakeBusy() && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && GImGui->HoveredIdIsDisabled &&
            ImGui::GetIO().MousePos.y >= start.y + Px(58))
            ImGui::SetTooltip("Stop or cancel recording before editing sources and settings.");
        DrawTakes();
    }

    void TimelinePanel::DrawSources()
    {
        const auto top = ImGui::GetCursorScreenPos();
        if (!PropertyGrid::BeginGroup("Sources"))
            return;
        PropertyGrid::BeginFree();
        auto& sources = Recorder.Sources;
        if (!sources.empty() && !m_SelectedSource && !Recorder.RuntimeSpawns)
            m_SelectedSource = sources.front().Target;
        auto add = [&](UUID id) {
            if (!id)
                return;
            if (std::none_of(sources.begin(), sources.end(), [&](const auto& src) { return src.Target == id; }))
                sources.push_back({id});
            m_SelectedSource = id;
        };
        if (ImGui::Button("+ Source"))
            ImGui::OpenPopup("##sources");
        ImGui::SameLine();
        ImGui::TextDisabled("Drop entities here");
        if (ImGui::BeginPopup("##sources"))
        {
            if (ImGui::MenuItem("Selection", nullptr, false, !m_Hierarchy.GetSelection().empty()))
                for (auto entity : m_Hierarchy.GetSelection())
                    add(entity.GetUUID());
            uint64_t picked = 0;
            ImGui::SetNextItemWidth(EditorTheme::Px(230));
            if (ComponentEditors::EntityCombo("Source", picked, GetScene(), {}, "Pick an entity") && picked)
            {
                add(picked);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem("Runtime spawns", nullptr, false, !Recorder.RuntimeSpawns))
            {
                Recorder.RuntimeSpawns = Recorder.Options.IncludeSpawned = true;
                m_SelectedSource                                         = 0;
            }
            ImGui::EndPopup();
        }
        auto row = [&](bool& enabled, const std::string& name, size_t count, UUID id) {
            ImGui::PushID(std::to_string(uint64_t(id)).c_str());
            ImGui::Checkbox("##enabled", &enabled);
            ImGui::SameLine();
            auto space = ImGui::GetContentRegionAvail().x - EditorTheme::Px(78);
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
            if (ImGui::Selectable((name + "###source").c_str(),
                                  m_SelectedSource == id,
                                  0,
                                  {space > 0 ? space : EditorTheme::Px(20), ImGui::GetFrameHeight()}))
                m_SelectedSource = id;
            ImGui::PopStyleVar();
            ImGui::SameLine();
            ImGui::TextDisabled("%zu", count);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Recorded properties");
            ImGui::SameLine();
            bool remove = ImGui::Button(ICON_FA_TRASH);
            ImGui::PopID();
            return remove;
        };
        for (auto it = sources.begin(); it != sources.end();)
        {
            auto entity = GetScene()->GetEntityByUUID(it->Target);
            auto name   = std::string(ICON_FA_CUBE "  ") + (entity ? EntityLabel(entity) : "Missing entity");
            if (row(it->Enabled, name, it->Transform + it->Active + it->Properties.size(), it->Target))
                it = sources.erase(it);
            else
                ++it;
        }
        if (Recorder.RuntimeSpawns && row(Recorder.Options.IncludeSpawned,
                                          ICON_FA_CUBES "  Runtime spawns",
                                          Recorder.Options.SpawnTransform + Recorder.Options.SpawnActive,
                                          0))
            Recorder.RuntimeSpawns = Recorder.Options.IncludeSpawned = false;
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
        const auto end = ImGui::GetCursorScreenPos();
        if (!TakeBusy() && ImGui::BeginDragDropTargetCustom({top, {end.x + ImGui::GetContentRegionAvail().x, end.y}},
                                                            ImGui::GetID("##dropSource")))
        {
            if (auto payload = Kans::AcceptPanelDrop("entity_payload");
                payload && payload->DataSize == sizeof(uint64_t))
            {
                UUID dropped = *static_cast<const uint64_t*>(payload->Data);
                auto entity  = GetScene()->GetEntityByUUID(dropped);
                if (entity && m_Hierarchy.IsSelected(entity))
                    for (auto selected : m_Hierarchy.GetSelection())
                        add(selected.GetUUID());
                else if (entity)
                    add(dropped);
            }
            ImGui::EndDragDropTarget();
        }
    }

    void TimelinePanel::DrawDetails()
    {
        auto& sources = Recorder.Sources;
        if (Recorder.RuntimeSpawns && (!m_SelectedSource || sources.empty()))
        {
            if (PropertyGrid::BeginGroup("Source details"))
            {
                PropertyGrid::Checkbox("Transform", Recorder.Options.SpawnTransform);
                PropertyGrid::Checkbox("Active", Recorder.Options.SpawnActive);
                PropertyGrid::Text("Source", "Prefab instances created during Play");
                PropertyGrid::EndGroup();
            }
            return;
        }
        if (sources.empty())
            return;
        auto it = std::find_if(
            sources.begin(), sources.end(), [&](const auto& source) { return source.Target == m_SelectedSource; });
        if (it == sources.end())
            it = sources.begin();
        auto& src        = *it;
        m_SelectedSource = src.Target;
        if (!PropertyGrid::BeginGroup("Source details"))
            return;
        ImGui::PushID(std::to_string(uint64_t(src.Target)).c_str());
        PropertyGrid::Checkbox("Transform", src.Transform);
        PropertyGrid::Checkbox("Active", src.Active);
        PropertyGrid::InputText("Search", m_Search);
        auto entity = GetScene()->GetEntityByUUID(src.Target);
        if (PropertyGrid::Row("Custom path"))
        {
            auto& path = src.CustomPath;
            if (ImGui::InputTextWithHint("##custom", "Enter to add", &path, ImGuiInputTextFlags_EnterReturnsTrue))
            {
                glm::vec4 value {};
                if (!entity || !TimelineProperty(*GetScene(), entity, path, value, false))
                    m_TakeMessage = "Cannot read " + path;
                else if (std::find(src.Properties.begin(), src.Properties.end(), path) == src.Properties.end())
                    src.Properties.push_back(path);
            }
        }
        std::set<std::string> paths(src.Properties.begin(), src.Properties.end());
        if (entity)
        {
            auto  available = EntityRecordPaths(entity);
            auto& builtins  = TimelinePropertyPaths();
            available.insert(available.end(), builtins.begin(), builtins.end());
            for (auto& path : available)
            {
                glm::vec4 value {};
                if (src.Transform &&
                    (path == "Transform.Position" || path == "Transform.Rotation" || path == "Transform.Scale"))
                    continue;
                if (TimelineProperty(*GetScene(), entity, path, value, false))
                    paths.insert(path);
            }
        }
        std::map<std::string, std::vector<std::string>> groups;
        for (auto& path : paths)
            if (m_Search.empty() || ImStristr(path.c_str(), nullptr, m_Search.c_str(), nullptr))
                groups[path.find('.') == std::string::npos ? "Custom" : path.substr(0, path.find('.'))].push_back(path);
        for (auto& [group, items] : groups)
            if (PropertyGrid::BeginGroup(group.c_str(), nullptr, nullptr, true))
            {
                for (const auto& path : items)
                {
                    auto at = std::find(src.Properties.begin(), src.Properties.end(), path);
                    bool on = at != src.Properties.end();
                    if (PropertyGrid::Checkbox(path.substr(path.find('.') + 1).c_str(), on))
                    {
                        if (on)
                            src.Properties.push_back(path);
                        else
                            src.Properties.erase(at);
                    }
                }
                PropertyGrid::EndGroup();
            }
        ImGui::PopID();
        PropertyGrid::EndGroup();
    }
} // namespace Kans
