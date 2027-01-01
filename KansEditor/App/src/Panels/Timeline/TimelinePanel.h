#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "Kans3D/Timeline/Timeline.h"
#include "Panels/Scene/HierarchyPanel.h"
#include "KansEditorCore/Audio/AudioPreviewCache.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Panels/TimelineAudioEditing.h"
#include "KansEditorCore/Panels/TimelineFollow.h"
#include "KansEditorCore/Panels/TimelineParticleEditing.h"
#include "KansEditorCore/Panels/TimelineTake.h"
#include "UI/Docking/IniSection.h"

namespace Kans
{
    class EditorProgress;
    class AssetManager;
    class AudioClipAsset;
    class EditorAssetImportService;
    class TimelineAudioPlayer;

    // The timeline of a Timeline Player: its bindings on the left, each with its tracks, and on
    // the right a time ruler with the tracks' keys, clips, ranges, events and camera cuts, which
    // drag along the time axis (snapping to frames). The selected item is edited on the far right.
    // Preview evaluates the timeline in the scene at the playhead and restores the bound entities
    // when it ends; edits are saved to the .timeline file, which is then rebuilt.
    // During Play or Simulate the window is read-only and follows the player that runs this
    // timeline: its time, the clips and cuts active now and the events that fired.
    // Audio tracks show their clips' waveforms and fades; while the preview plays, they sound through
    // the bound audio engine (a TimelineAudioPlayer driven by the playhead, silent while scrubbing).
    // Edits go into the window's own undo history (Ctrl+Z while it has focus); a drag is one step.
    class TimelinePanel
    {
        friend class EditorLayer;
    public:
        explicit TimelinePanel(HierarchyPanel& hierarchy);
        ~TimelinePanel();
        void Draw();
        void DrawSimulationActions(Entity);
        void BeginBake(const std::string& binding);
        void SetTakeTransport(std::function<void(bool)> callback) { m_TakeTransport = std::move(callback); }
        void                  TickTake(bool playing, bool switched, bool waiting = false);
        void                  DrawTakeRecorder();
        void                  EndTake(const char* reason);
        void                  PlayStarted();
        bool                  IsEditorTake() const { return m_Recording && !m_GameTake; }
        std::string           TakeTime() const;
        TakeSettings          Recorder;
        std::function<void()> ShowRecorder, ShowTimeline;
        std::function<std::vector<std::filesystem::path>(const std::filesystem::path&)> DraggedFiles;
        bool RememberEditScene(Scene& scene);
        void PlayFailed();
        void SetProgress(EditorProgress* value) { m_Progress = value; }
        // Edits the timeline of `owner`, an entity with a Timeline Player.
        void Open(Entity owner);
        void                                             OpenFile(const std::filesystem::path& file);
        AssetDocument*                                   ToolDocument(const std::filesystem::path& file, bool editing);
        void                                             RefreshPanel(const std::filesystem::path& file);
        bool                                             HasChanges() const;
        bool                                             HasChanges(const std::filesystem::path& file) const;
        bool                                             IsLoaded() const { return m_Loaded; }
        bool                                             SaveChanges(bool includeParents);
        void                                             DiscardChanges();
        std::function<void(bool, std::function<void()>)> ConfirmSwitch;
        bool AddSubsequence(AssetID id);
        bool EnterSubsequence(size_t index);
        void LeaveSubsequence();
        void SelectAnimation(size_t track, size_t item);
        void SelectWarp(size_t key);
        // Finish new-file assignments on their original players, even with the window hidden.
        bool ApplyPendingPlayers();
        void SyncScene();
        // The open timeline, pending players and navigation history follow file or folder moves.
        void FileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
        void SetAssetChoices(AssetChoiceList choices) { m_Choices = std::move(choices); }
        void SetAssetManager(AssetManager* assets) { m_Assets = assets; }
        void Bind(EditorAssetImportService* service) { m_Service = service; }
        // Shows the viewport through the scene's primary camera (camera cuts) while previewing.
        void SetViewThroughCamera(std::function<void(bool)> show) { m_ViewThrough = std::move(show); }
        bool IsPreviewing() const { return m_Previewing; }
        UUID VideoClockOwner() const { return m_Loaded && (m_Previewing || m_VideoScrub) ? m_Owner : UUID(0); }
        // The engine the preview's audio tracks play through (may be null); a new engine stops them.
        void SetAudioEngine(AudioEngine* engine);
        bool HasFocus() const { return m_Focused; }
        // The window's undo history (Ctrl+Z / Ctrl+Y while it has focus).
        bool                                 Undo();
        bool                                 Redo();
        const TimelineAudioEditing::History& History() const { return m_History; }
        // Writes the .timeline file and rebuilds it (stops preview first).
        void Save();
        // Restores the scene; called before play mode, saving, undo and closing the project.
        void StopPreview();
        // Closing the panel ends preview. Switching major tabs just silences it until the playhead resumes.
        void StopPreviewIfHidden(bool sceneActive = true);
        // Whether the scene is in Play or Simulate, asked once a frame.
        void SetPlayModeQuery(std::function<bool()> playing) { m_PlayMode = std::move(playing); }
        // What the window follows during Play (updated by Draw).
        const TimelineFollow::Model& Follow() const { return m_Follow; }
        bool                         IsReadOnly() const;

        // For tests: the timeline being edited, and its unsaved state.
        TimelineData&       Data() { return m_Data; }
        const TimelineData& Data() const { return m_Data; }
        bool                IsDirty() const { return m_Dirty; }
        double              Playhead() const { return m_Time; }
        void                SetPlayhead(double time);
        void                SetPreview(bool preview);
        // Keys the entity's transform (or its offset from where preview started, for a relative
        // track) at the playhead on its binding's transform track, creating them as needed.
        bool KeyTransform(Entity entity, unsigned channels = 7, std::string binding = {});
        void SetAutoKey(bool enabled, bool addTracks);
        void CaptureEdits(bool dragging = false);
        bool IsAutoKeying() const { return m_Previewing && m_AutoKey; }
        void RecordSpace(size_t track, double time, uint32_t source);

        // Audio tracks, as the menus and drops add them: a track (2D when `binding` is empty) and a
        // clip at `start` (seconds), sized to the clip's length; the reason when it is refused.
        size_t                     AddAudioTrack(const std::string& binding = {});
        std::optional<std::string> AddAudioClip(size_t track, AssetID clip, double start);
        void                       SelectAudioClip(size_t track, size_t clip);
        // Plays or pauses the preview (and its audio), as the toolbar's play button does.
        void SetPlaying(bool playing);
        bool IsPlaying() const { return m_Playing; }
        // The preview's audio: whether it has a player, and its voices and drift.
        bool               HasPreviewAudio() const { return bool(m_Audio); }
        TimelineAudioStats GetPreviewAudioStats() const;
        const std::string& GetStatus() const { return m_Status; }
        // Audio clips the preview plays and draws without an asset manager (tests).
        std::map<AssetID, Ref<const AudioClipAsset>> AudioClips;
        // Where the last frame drew each audio clip (screen space), for tooltips and UI tests.
        struct AudioClipBox
        {
            size_t Track = 0, Clip = 0;
            ImRect Bar;
            ImVec2 FadeIn, FadeOut; // Fade handles.
            size_t WaveformColumns = 0;
        };
        const std::vector<AudioClipBox>& GetAudioClipBoxes() const { return m_AudioBoxes; }
        // Where the last frame drew each particle section (screen space), for UI tests.
        struct ParticleSectionBox
        {
            size_t Track = 0, Section = 0;
            ImRect Bar;
        };
        const std::vector<ParticleSectionBox>& GetParticleSectionBoxes() const { return m_ParticleBoxes; }

        // The window's regions as the last frame drew them (screen space), for tests: the toolbar along the top
        // (the open timeline's name on its right), the track list on the left and the time area on the right with
        // the divider between them, the transport under the list, the visible-range bar under the time area (its
        // track and thumb) and the selected item's editor at the right edge; and each row's top in the list and in
        // the time area.
        struct Layout
        {
            ImRect             Toolbar, AssetName, List, Divider, TimeArea, Transport, RangeBar, RangeTrack, RangeThumb, Inspector;
            std::vector<float> ListRows, TimeRows;
            ImRect             BatchValue, TimingButton, Magnet, PatternProperty, PatternCurve, EditPreset;
            double             DragDelta = 0;
            std::string        DropHint;
            ImRect             AnimateEntity, AddTimeline;
            std::string        Readout;
            bool               MissingTempo = false;
            bool               MixedValue   = false;
        };
        const Layout& GetLayout() const { return m_Layout; }
        // The toolbar's, the list header's and the transport's actions as the last frame drew them, with whether each
        // was enabled.
        const std::vector<std::pair<std::string, bool>>& GetToolbarItems() const { return m_ToolbarItems; }
        // The track list's width (dragged on the divider), in pixels; saved in imgui.ini.
        float ListWidth() const;
        void  SetListWidth(float pixels);
        void  InstallSettingsHandler();
        void  UninstallSettingsHandler() { m_Settings.Detach(); }
        // The time area's view: its first second and how many seconds it shows.
        double VisibleStart() const { return m_Scroll; }
        double VisibleSeconds() const;

        friend struct CaptureRunner;
        enum class RowKind
        {
            Binding,
            Transform,
            Animation,
            Space,
            Activation,
            Particle,
            Property,
            Fade,
            Pattern,
            Audio,
            Events,
            Cuts,
            Subsequence,
            Warp
        };
        struct Row
        {
            RowKind     Kind;
            size_t      Track = 0; // Index into the track list of its kind (Binding: into Bindings).
            std::string Binding;
        };
        // What the inspector edits: a track's item (key time for transforms).
        struct Selection
        {
            RowKind Kind  = RowKind::Binding;
            size_t  Track = SIZE_MAX, Item = SIZE_MAX;
            double  Time = 0, End = 0;
            bool    Valid() const { return Track != SIZE_MAX; }
        };
        enum class Operation
        {
            Move,
            Scale,
            Duplicate,
            Copy,
            Paste,
            Delete
        };
        enum class SnapMode
        {
            Frame,
            Bar,
            Beat,
            Half,
            Quarter,
            Off
        };
        void   SetGrid(int ruler, SnapMode mode, float zoom);
        bool BakePattern(size_t track, size_t clip);
        void AddPatternClip(size_t track);
        void AddPatternTrack(const std::string& binding = {});
        void   SelectTrack(RowKind kind, size_t track, bool add = false, bool all = false);
        bool   EditSelection(Operation op, double value = 0);
        bool   KeyGrid(double from, double to, int divisions);
        double Snap(double time, bool invert = false) const;
        void   TapTempo(double now);
        size_t TapCount() const { return m_Taps.size(); }
        bool   Selected(Selection s) const;
        int    PropertyWidth(const TimelinePropertyTrack&) const;
        void   SelectRange(RowKind kind, size_t track, double from, double to);

    private:
        friend struct TimelinePanelProbe;
        using TrackID = std::pair<RowKind, size_t>;
        struct Batch
        {
            TimelineData           Data;
            std::vector<Selection> Items;
            std::vector<TrackID>   Tracks;
            std::vector<int>       Widths;
        };
        Batch                  m_Clipboard;
        std::vector<Selection> m_Items;
        std::set<TrackID>      m_Tracks;
        std::vector<Selection> ItemsOn(TrackID id) const;
        struct ItemLess
        {
            bool operator()(const Selection& a, const Selection& b) const
            {
                if (a.Kind != b.Kind)
                    return a.Kind < b.Kind;
                if (a.Track != b.Track)
                    return a.Track < b.Track;
                return a.Kind == RowKind::Transform ? a.Time < b.Time : a.Item < b.Item;
            }
        };
        std::set<Selection, ItemLess> m_Index;
        void                          Single(Selection s);
        void                          Toggle(Selection s, bool toggle);
        void                          DrawTiming();
        void                          DrawBatch();
        std::vector<double>           m_Taps;
        bool                          m_SnapEnabled = true;
        double                        m_GroupFirst = 0, m_GroupLast = 0;
        double                        MoveDelta(double first, double last, double delta) const;
        std::string                   m_PreviewError;
        int                           m_Ruler = 0, m_GridIndex = 1;
        SnapMode                      m_SnapMode = SnapMode::Frame;
        double                        m_From = 0, m_To = 1, m_MoveBy = 0;
        float                         m_ScaleBy = 1;
        ImVec2                        m_BoxStart;
        enum class DragKind
        {
            None,
            Playhead,
            Box,
            Group,
            Move,
            Start,
            End,
            BlendIn,
            BlendOut,
            FadeIn,
            FadeOut
        };

        Scene*                   GetScene() const { return m_Hierarchy.GetScene(); }
        TimelinePlayerComponent* Component() const;
        Entity                   BoundEntity(const std::string& binding) const;
        std::vector<std::string> CommonProperties(const std::vector<std::string>& members) const;
        void AddMembers(std::vector<std::string>& members, const std::string& binding = {});
        size_t m_PatternKey = 0; // Shared by the graph and the numeric key rows.
        AssetID m_EditPreset;

        TimelinePhaseCache m_GhostPhases;
        std::string m_PresetName;
        void                     Load(std::filesystem::path file = {});
        void                     CreateAsset();
        void                     Changed();
        void                     UpdatePreview();
        void WatchPreview();
        void SyncAutoBindings();
        struct Watched
        {
            TransformComponent Pose;
            std::optional<PostProcessSettings> Post;
            AssetID                                        Sprite, Output;
            std::vector<std::pair<std::string, glm::vec4>> Properties;
        };
        std::map<UUID, Watched> m_Watched;
        std::map<std::string, UUID> m_AutoBindings;
        bool m_AutoKey = false, m_AddTracks = false, m_KeyGesture = false;
        // Drops the preview without restoring the scene (Play owns it now).
        void                     DiscardPreview();
        // The time the playhead shows: the followed player's during Play.
        double                   DisplayTime() const;
        std::vector<Row>         Rows() const;

        float                    ToX(double time) const;
        double                   ToTime(float x) const;

        void        DrawToolbar(bool open);
        void        DrawRecord();
        void        StartTake(bool selection = false);
        void        BeginTake();
        void        StopTake(const char* reason = "");
        bool        TakeBusy() const { return m_Recording || m_Counting || m_Waiting; }
        std::string TakeName() const;
        std::string SourceNames() const;
        void        TakeButton(bool transport);
        void        DrawSources();
        void        DrawDetails();
        void        DrawTakes();
        void        RefreshTakes();
        struct SavedTake
        {
            std::filesystem::path       File;
            double                      Length = 0;
            std::string                 Date, Error;
            std::map<std::string, UUID> Bindings;
        };
        AssetID                         PublishedTake(const SavedTake&) const;
        bool                            InsertTake(const SavedTake&);
        std::vector<SavedTake>          m_Recent;
        std::filesystem::file_time_type m_TakesStamp {};
        std::filesystem::path           m_TakesFolder, m_LastTakeFile;
        std::string                     m_TakeBuild;
        TimelineTake                    m_Take;
        std::function<void(bool)>       m_TakeTransport;
        bool                            m_Recording = false, m_StopAfterTake = false, m_GameTake = false;
        bool                            m_Counting = false, m_Waiting = false;
        using TakeClock = std::chrono::steady_clock;
        TakeClock::time_point m_StartTime;
        double                m_Remaining = 0;
        Scene*                m_TakeScene = nullptr;
        std::string           m_TakeName, m_TakeMessage, m_Search, m_NumberName, m_ListError;
        int                   m_Number         = 1;
        UUID                  m_SelectedSource = 0;
        void                  DrawListHeader(bool open, bool readOnly, Scene* scene);
        void DrawTransport(bool open);
        void DrawRangeBar(bool open);
        std::string FollowPillLabel() const;
        float       HeaderHeight() const;
        void        RecordToolbarItem(const char* name);
        void DrawFollowPill();
        void DrawNames(const std::vector<Row>& rows, float rowHeight);
        void DrawCanvas(const std::vector<Row>& rows, float rowHeight);
        void DrawRuler(ImVec2 origin, float width);
        void DrawRow(const Row& row, ImVec2 rowStart, ImVec2 rowEnd);
        void DrawInspector();
        void DrawAddTrackMenu(const std::string& binding);
        void                  DrawScriptMenu(const std::string& binding, TimelinePropertyTrack* repair);
        void DeleteSelection();
        bool AssetCombo(const char* label, AssetType type, AssetID& id);
        void DrawAudioInspector();
        bool BusCombo(std::string& bus);
        // An AudioClip choice for a file dropped from the Content Browser.
        AssetID AudioChoice(const ImGuiPayload& payload);
        // What the editor knows of a clip without playing it: its length and peak envelope.
        const AudioClipData* AudioClipInfo(AssetID clip);
        double               AudioSourceSeconds(AssetID clip);
        const std::vector<uint8_t>&
                     WaveformColumns(const TimelineAudioClip& clip, double from, double to, size_t columns);
        AudioEngine* PreviewEngine() const { return m_Engine; }
        // Starts, follows and stops the preview's audio after the frame's edits and playhead moves.
        void UpdatePreviewAudio();
        void StopPreviewAudio();

        HierarchyPanel&                m_Hierarchy;
        AssetChoiceList                m_Choices;
        AssetManager*                  m_Assets  = nullptr;
        EditorAssetImportService*      m_Service = nullptr;
        std::function<void(bool)>      m_ViewThrough;

        Scene*                m_Scene = nullptr;
        std::vector<std::pair<UUID, Ref<TimelinePlayer>>> m_PreviousPlayers;
        UUID                  m_Owner = 0;
        struct Source
        {
            std::string                     Text;
            bool                            ReadOnly = false;
            std::filesystem::file_time_type Modified {};
        };
        Source m_Source;
        struct Location
        {
            std::filesystem::path File;
            AssetID               ID;
            double                Time, Scroll;
            float                 Rows;
            size_t                Section;
        };
        struct Visit
        {
            UUID                  Owner = 0;
            std::vector<Location> Path;
        };
        std::vector<Visit>                 m_Back, m_Forward;
        std::vector<std::filesystem::path> m_Files;
        std::vector<UUID>                  m_Selection;
        bool                               m_Pinned = false;
        std::string                                    m_Filter, m_Notice, m_FileNotice;
        std::optional<std::filesystem::file_time_type> m_CheckedChange;
        double                                         m_NoticeUntil = 0;
        void                                           Notice(std::string message);
        struct SectionDrop
        {
            double  Time     = 0;
            size_t  Track    = SIZE_MAX;
            UUID    EntityID = 0;
            AssetID Child;
        };
        std::optional<SectionDrop> m_DropMenu;
        void                       DrawSectionDrop(const std::vector<Row>& rows, float rowHeight);
        void                       BindDropped(Entity entity);
        std::string InsertSections(const std::vector<TimelineSubsequence>& sections, size_t track, bool commit);
        std::string PlaceSections(const SectionDrop&                drop,
                                  const std::vector<AssetID>&       files,
                                  std::vector<TimelineSubsequence>& sections,
                                  bool                              commit);
        void        Reload(bool refresh);
        Visit                              Current() const;
        void                               Remember();
        void                               Navigate(bool forward);
        void                               Switch(bool all, std::function<void()> action);
        void                               Start(UUID owner, AssetID id, std::filesystem::path file = {});
        void                               Push(size_t section, AssetID preset = {});
        void                               Pop();
        void                               Refresh();
        void                               Select(const std::vector<UUID>& ids);
        std::vector<Entity>                Players() const;
        AssetID                            FileID(const std::filesystem::path& file) const;
        std::filesystem::path              SourcePath(AssetID id) const;
        void                               DrawNavigation();
        void                               OpenPlayer(Entity owner, bool select);
        void                               DrawChoices(bool menu);
        bool Write(const std::filesystem::path& file, const TimelineData& data, AssetID id, Source& source);
        struct Parent
        {
            AssetID                       ID;
            size_t                        Section;
            TimelineData                  Data;
            double                        Time;
            bool                          Dirty;
            std::filesystem::path         File;
            TimelineAudioEditing::History History;
            double                        Scroll;
            float                         Rows;
            Source                        Original;
            Selection                     Selected;
        };
        struct ChildAudio
        {
            std::unique_ptr<TimelineAudioPlayer> Player;
            double                               Cursor = 0;
        };
        std::map<std::vector<size_t>, ChildAudio> m_ChildAudio;
        struct ChildPreview
        {
            std::filesystem::path           File;
            std::filesystem::file_time_type Modified;
            Ref<const TimelineAsset> Source;
        };
        mutable std::map<AssetID, ChildPreview> m_ChildPreviews;
        std::vector<Parent>                       m_Parents;
        Ref<const TimelineAsset>                  ChildAsset(AssetID, std::string* reason = nullptr) const;
        AnimationValidation                       CheckTree() const;
        std::optional<size_t>                     m_Enter;
        AssetID               m_Asset;
        std::filesystem::path                     m_File;
        std::map<UUID, std::filesystem::path>     m_PendingPlayers;
        TimelineData          m_Data;
        bool                  m_Loaded = false, m_Dirty = false;
        std::string m_BakingBinding;
        double m_BakedThrough=0;
        EditorProgress*       m_Progress = nullptr;
        std::function<bool()> m_Bake;
        uint64_t              m_BakeTask = 0;
        std::string           m_Status;

        double    m_Time = 0, m_Scroll = 0;
        float     m_Zoom = 120; // Pixels per second.
        float     m_RowScroll = 0; // Vertical scroll of the track rows, shared by the names and the canvas.
        bool      m_Playing   = false;
        float     m_CanvasX = 0, m_CanvasWidth = 0;
        float     m_ListWidth = 220.0f, m_DividerGrab = 0.0f; // List width at scale 1.
        enum class RangeDrag
        {
            None,
            Pan,
            Start,
            End
        };
        RangeDrag  m_RangeDrag = RangeDrag::None;
        float      m_RangeGrab = 0.0f;
        double     m_RangeFrom = 0, m_RangeTo = 1, m_RangeGrabScroll = 0, m_RangeGrabEnd = 0;
        Layout     m_Layout;
        std::vector<std::pair<std::string, bool>> m_ToolbarItems;
        IniSection m_Settings;
        Selection m_Selected;
        DragKind  m_Drag = DragKind::None;
        Selection m_DragTarget;
        double    m_DragOffset = 0;

        bool                               m_Previewing = false, m_VideoScrub = false, m_PlayerDirty = true, m_NeedsEvaluate = true;
        bool                               m_ViewingCamera = false;
        std::unique_ptr<TimelinePlayer>    m_Player;
        std::map<UUID, TransformComponent> m_Bases; // Bound transforms when preview started.
        int                                m_LastDrawnFrame   = -1;

        std::function<bool()>  m_PlayMode;
        bool                   m_WasPlayMode = false;
        TimelineFollow::Model  m_Follow;
        TimelineActiveSections m_Active;                  // Sections active at the followed time.
        double                 m_UserScrolledAt = -1e9;   // ImGui time of the last wheel or middle drag.
        char                               m_PropertyPath[96] = "Light.Intensity";

        TimelineAudioEditing::History        m_History;
        std::map<std::filesystem::path, AssetDocument> m_ToolDocuments;
        bool                                 m_Focused = false;
        TimelineAudioClip                    m_DragAudio;  // The dragged audio clip when its drag began.
        TimelineParticleSection              m_DragParticle; // The dragged particle section when its drag began.
        double                               m_MenuTime = 0;   // Where the track area was last right-clicked.
        std::string                          m_AudioError; // Why the last audio edit was refused.
        AudioEngine*                         m_Engine = nullptr;
        std::unique_ptr<TimelineAudioPlayer> m_Audio;
        bool                                 m_AudioDirty = true, m_AudioSeek = false, m_AudioPlaying = false;
        std::vector<AudioClipBox>            m_AudioBoxes;
        std::vector<ParticleSectionBox>      m_ParticleBoxes;
        AudioPreviewCache                    m_AudioSummaries;
        struct WaveformKey
        {
            AssetID Clip;
            double  From = 0, To = 0;
            size_t  Columns = 0;
            bool    operator<(const WaveformKey& o) const
            {
                return Clip != o.Clip ? Clip < o.Clip :
                       From != o.From ? From < o.From :
                       To != o.To     ? To < o.To :
                                        Columns < o.Columns;
            }
        };
        std::map<WaveformKey, std::vector<uint8_t>> m_Waveforms; // Computed once per clip, range and width.
    };
} // namespace Kans
