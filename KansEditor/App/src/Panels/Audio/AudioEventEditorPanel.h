#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "KansEditorCore/Audio/AudioEventEditing.h"
#include "KansEditorCore/Audio/AudioEventPreview.h"
#include "KansEditorCore/Audio/AudioPreviewCache.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "Components/ComponentEditors.h"

namespace Kans
{
    class AssetDocuments;
    class EditorAssetImportService;

    // The AudioEvent editor: the open .audioevent's entries (clip, weight, volume and pitch offsets,
    // share of a Random pick, waveform, play and remove; drag to reorder, drop clips to add) and its
    // Selection, Variation, Limits and Output groups. Every edit goes into the panel's own undo
    // history (a drag is one step); ValidateAudioEvent's reason shows at the top and an invalid event
    // is never saved. Save writes the source and rebuilds it, so hot reload applies it. Trigger and
    // auto-trigger audition the edited event through AudioEventPreview, separate from scene audio.
    // In the editor each open file is a document of the Audio Event editor kind (AudioEventEditorWindow): its panels
    // are Entries and Details, its audition is on the kind's toolbar (DrawToolbarExtras).
    class AudioEventEditorPanel
    {
        friend class EditorLayer;
        AssetDocuments* m_Sources = nullptr;

    public:
        // The inner panels (AssetEditorWindow::InnerPanel IDs).
        static constexpr const char* EntriesPanel = "AudioEvent.Entries";
        static constexpr const char* DetailsPanel = "AudioEvent.Details";

        virtual ~AudioEventEditorPanel() = default;
        // The project's import service (may be null), the editor's engine and asset manager (may be null).
        void Bind(EditorAssetImportService* service, AudioEngine* engine, AssetManager* assets);
        // The published assets; the AudioClips are offered for entries, the Audio Attenuations for Output.
        void SetAssetChoices(const std::vector<EditorAssetChoice>& choices);
        // Peaks of a clip for its row's waveform; without one, the import service's clip previews.
        void SetWaveformSource(std::function<const std::vector<uint8_t>*(AssetID)> source)
        {
            m_Waveforms = std::move(source);
        }
        // True while the scene plays: the audition is off (the scene's audio takes over).
        void SetPlayModeQuery(std::function<bool()> query) { m_PlayMode = std::move(query); }
        // Runs before this panel's audition starts to play (Trigger, Auto, an entry's play): the editor stops the
        // others, so one audition plays at a time.
        void SetAuditionStarting(std::function<void()> starting) { m_AuditionStarting = std::move(starting); }
        // Paths other documents use: a new event's first Save picks none of them.
        void SetPathTaken(std::function<bool(const std::filesystem::path&)> taken) { m_Taken = std::move(taken); }

        // Loads a .audioevent; false (with the reason in the status) when it cannot be read. Another file's audition
        // starts over; nothing is saved.
        bool Open(const std::filesystem::path& file);
        // A new event to be saved as `directory`/NewAudioEvent.audioevent once it has a clip.
        void OpenNew(const std::filesystem::path& directory, const std::string& stem = "NewAudioEvent");
        // Writes the file when the event is valid; false (with the reason in the status) otherwise. An edit in
        // progress ends first and is written.
        bool Save();
        // Reads the file again (dropping an edit in progress) and clears the history; a new event becomes empty again.
        // A file that cannot be read keeps the working copy and its history (the status says why).
        void Revert();
        // Stops the audition (its tab hidden or closed, Play started, another audition started).
        void StopPreview() { m_Preview.Stop(); }
        // The document leaves the editor (its tab closed): the edit in progress is dropped, the audition stops and the
        // preview lets go of the engine at once (the document itself is freed later).
        void Close();
        // An entry of this panel is being dragged to another row: an edit in progress (unsaved; Save, Undo, Redo,
        // Revert and closing cancel it before the entries change).
        bool IsReordering() const;

        // The toolbar's row, the audition, the entries and the groups in one column (the screenshot tests draw it).
        void Draw();
        // One of the inner panels (EntriesPanel, DetailsPanel).
        void DrawPanel(const std::string& panel);
        // The audition (Trigger, Auto, the interval, the last pick) and the status, on the toolbar's row.
        void DrawToolbarExtras();
        // Once a frame after the panels: the frame's edits are committed; an edit ends (one undo step) when its control
        // lets go or another control takes over.
        void Update();
        // An edit in progress ends first: Undo takes it back as one step.
        bool Undo();
        bool Redo();

        bool                                    IsOpen() const { return m_Opened; }
        // A new event not written yet (OpenNew until its first Save).
        bool                                    IsNew() const { return m_Opened && m_File.empty(); }
        AudioEventEditing::EventDocument&       GetDocument() { return m_Document; }
        const AudioEventEditing::EventDocument& GetDocument() const { return m_Document; }
        AudioEventPreview&                      GetPreview() { return m_Preview; }
        const std::filesystem::path&            GetFile() const { return m_File; }
        void SetFile(const std::filesystem::path& file) { m_File = file; } // Renamed or moved.
        const std::filesystem::path&            GetNewDirectory() const { return m_NewDirectory; }
        const std::string&                      GetStatus() const { return m_Status; }
        // Volume range, pitch range, start offset: the refused value's reason, if any.
        const std::string& GetRangeError(size_t range) const { return m_Ranges[range].GetError(); }
        // The last frame this panel was shown in (its audition on a toolbar row, its panels in an OS window that is not
        // minimized); -1 when never, or when a panel drew in a minimized window since. The editor stops the audition
        // of a document not shown in a frame.
        int ShownFrame() const { return m_ShownFrame; }

        // Where the last frame drew each control (screen space), for tooltips and UI tests.
        struct EntryBoxes
        {
            ImRect Row, Grip, Clip, Waveform, Weight, Volume, Pitch, Share, Play, Remove;
            float  ShownShare   = -1; // The percentage drawn; -1 when the mode does not pick by weight.
            size_t WaveformBars = 0;
        };
        struct Boxes
        {
            ImRect                  Validation, Save, Undo, Redo, Trigger, Auto, Interval, LastPick, Entries, Add;
            ImRect                  AttenuationAsset, ReverbZoneSend, LfeSend;
            ImRect                  Ranges[3][2]; // Volume, pitch, start offset; min and max.
            std::vector<EntryBoxes> Rows;
            // The Spatializer and Occlusion rows of this document's Details (never the shared ones of the inspector).
            ComponentEditors::AudioSpatialBoxes Spatial;
        };
        const Boxes& GetBoxes() const { return m_Boxes; }

    private:
        void DrawHeader();
        void DrawAudition();
        void DrawValidation();
        void DrawEntries();
        void DrawDetails();
        void DrawSelection();
        void DrawVariation();
        void DrawLimits();
        void DrawOutput();
        // The Spatializer and Occlusion groups of a spatial event (ComponentEditors' shared rows).
        void DrawSpatializer();
        bool RangeRow(const char* label, size_t index, AudioEventRange stored, const char* format, float speed);
        // Changes a copy of the event, committed at the end of the frame (rows keep reading the event
        // as it was); a continuous edit (a field held) joins the gesture.
        void                        Edit(const std::function<void(AudioEventData&)>& change);
        void                        CommitPending();
        // Ends the edit in progress: with `keep` the frame's change is committed, else dropped; the gesture closes (the
        // next change is a step of its own) and the control holding it lets go without writing its value back.
        void                        EndEdit(bool keep);
        // Ctrl+S while a value is typed in this panel's window (the editors' shortcuts wait while text is typed).
        void                        SaveWhileTyping();
        // Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z while a value is typed in this panel's window: this document's Undo and Redo,
        // before the field (drawn after) takes the key for its own text.
        void                        UndoWhileTyping();
        // Before an audition plays: the others stop.
        void                        StartingAudition();
        // Once a frame: the audition's voices and auto-trigger (stopped in Play).
        void                        TickAudition();
        AssetID                     ClipAt(const std::filesystem::path& file) const;
        const EditorAssetChoice*    FindClip(AssetID clip) const;
        const std::vector<uint8_t>* PeaksOf(AssetID clip);
        bool                        ClipCombo(const char* id, AssetID& clip, const char* none);
        // The Output group's attenuation asset: the published Audio Attenuations (also by drop).
        bool AttenuationCombo(const char* id, AssetID& asset);

        EditorAssetImportService*                           m_Service = nullptr;
        AudioEngine*                                        m_Engine  = nullptr;
        std::vector<EditorAssetChoice>                      m_Clips, m_Attenuations;
        std::function<const std::vector<uint8_t>*(AssetID)> m_Waveforms;
        std::function<bool()>                               m_PlayMode;
        std::function<void()>                               m_AuditionStarting;
        std::function<bool(const std::filesystem::path&)>   m_Taken;
        AudioPreviewCache                                   m_PeakCache;
        AudioEventEditing::EventDocument                    m_Document;
        AudioEventPreview                                   m_Preview;
        AudioEventEditing::RangeField                       m_Ranges[3];
        std::optional<AudioEventData>                       m_Pending;
        bool                                                m_PendingContinuous = false;
        bool                                                m_PendingFromHolder = false; // Made by the gesture's control.
        std::filesystem::path                               m_File, m_NewDirectory;
        std::string                                         m_NewStem;
        bool                                                m_Opened = false;
        ImGuiID                                             m_EditHolder = 0; // The control holding the open gesture.
        int                                                 m_ShownFrame = -1, m_PreviewFrame = -1;
        std::string                                         m_Status;
        Boxes                                               m_Boxes;
    };
} // namespace Kans
