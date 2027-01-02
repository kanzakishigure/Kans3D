#pragma once
#include <imgui.h>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>
#include "KansEditorCore/Audio/AudioPreviewCache.h"
#include "KansEditorCore/Audio/AudioSpatialEditing.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "KansEditorCore/Panels/EditorPanel.h"
#include "KansEditorCore/Panels/ContentBrowser/AssetFileOperations.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include "KansEditorCore/Panels/ContentBrowser/ThumbnailCache.h"
#include "KansEditorCore/Video/VideoEditing.h"
#include "ProductImportPanel.h"
#include "UI/Widgets/FileCard.h"
#include "UI/Docking/IniSection.h"
#include "UI/Windows/ProgressPopup.h"

namespace Kans
{
    class AudioClipPreview;

    // Browses the project's asset folder: folder tree with favorites, grid or
    // list of the current folder, and a preview with asset details. File
    // operations keep asset identity (see Browser::AssetFileOperations).
    class ContentBrowserPanel : public EditorPanel
    {
    public:
        std::function<void(std::vector<std::filesystem::path>, const std::filesystem::path&)> OutsideDrop;
        using PathCallback = std::function<void(const std::filesystem::path&)>;

        struct PrefabRequest
        {
            uint64_t    Object = 0;
            std::string Name;
            bool        Linked    = false;
            size_t      Followers = 0;
        };
        std::function<PrefabRequest(uint64_t, const std::filesystem::path&)>    PrefabSelection;
        std::function<bool(uint64_t, const std::filesystem::path&, bool, bool)> SavePrefab;
        void CreatePrefab(uint64_t object, const std::filesystem::path& target);
        ContentBrowserPanel();
        void onImGuiRender() override;
        // The tooltip of an item dragged from the browser, drawn from the payload once a frame after the
        // panels, so it stays when the item that started the drag is no longer drawn.
        void DrawDragTooltip();
        // Draw the grid picture and return the colour for the card's bottom edge.
        ImU32 DrawFilePreview(const Browser::Entry& entry, ImVec2 upperLeft, ImVec2 lowerRight);

        // Non-owning; the editor unbinds before destroying the service.
        void Bind(EditorAssetImportService* service);
        // Running tasks, for the status bar's short progress text. Non-owning.
        void SetProgress(const EditorProgress* progress) { m_Progress = progress; }
        // Where the progress popup sits: the panel above its status bar, if the panel was drawn
        // this frame (not closed, collapsed or behind another tab).
        std::optional<ProgressPopupHost> GetProgressHost() const;

        // Double-clicked or opened file.
        void SetProductNames(const std::vector<EditorAssetChoice>& choices)
        {
            m_ProductNames.clear();
            m_SpriteFiles.clear();
            for (const auto& choice : choices)
            {
                m_ProductNames.emplace(choice.ID, choice.Name);
                if (choice.Type == AssetType::Sprite)
                    m_SpriteFiles.emplace(choice.ID, choice.SourcePath);
            }
        }
        Ref<Texture2D> SpriteThumbnail(AssetID id, uint32_t size);
        PathCallback   OpenSprite;
        PathCallback          CreatedAnimation;
        std::function<bool()> DrawAnimationDialog;
        bool           HasSprites(const std::filesystem::path& path) const
        {
            for (const auto& entry : m_SpriteFiles)
                if (entry.second == path)
                    return true;
            return false;
        }
        void SetOpenFileCallback(PathCallback callback) { m_OpenFile = std::move(callback); }
        // An entry of the Add menu. The new item first appears in the folder with its name open for editing; with the name
        // confirmed, Create writes the file and opens its editor. Escape leaves nothing behind.
        struct NewAsset
        {
            const char* Icon;
            std::string Label, Stem, Extension;
            // Returns why the asset could not be made; the name then stays open.
            std::function<std::string(const std::filesystem::path& folder, const std::string& stem)> Create;
            // Optional, draws what has to be chosen before the name; true when it is chosen. May set the stem.
            std::function<bool(std::string& stem)> Choose;
            // Instead of the above: a dialog of its own that asks for the name.
            PathCallback Dialog;
        };
        std::vector<NewAsset> NewAssets;
        // Creates the asset with the first free name in the current folder, without asking for one.
        void CreateHere(const std::string& extension);
        void SetCreateMusicSetFromClipsCallback(std::function<void(const std::vector<std::filesystem::path>&)> callback)
        {
            m_CreateMusicSetFromClips = std::move(callback);
        }
        void
        SetCreateAudioEventFromClipsCallback(std::function<void(const std::vector<std::filesystem::path>&)> callback)
        {
            m_CreateAudioEventFromClips = std::move(callback);
        }
        // Whether an importer takes the file.
        bool CanImport(const std::filesystem::path& file) const;
        // What a drag that carries `file` takes along: the selection it started from, or the file alone.
        std::vector<std::filesystem::path> Dragged(const std::filesystem::path& file) const;
        // "Import" / "Reimport" of source files, as one request.
        using FilesCallback = std::function<void(const std::vector<std::filesystem::path>&)>;
        void SetImportCallback(FilesCallback callback) { m_Import = std::move(callback); }
        // "Import Settings..." of a source file.
        void SetImportSettingsCallback(PathCallback callback) { m_ImportSettings = std::move(callback); }
        // Thumbnail of a .material file (null while it renders); set by the editor.
        using MaterialThumbnailProvider =
            std::function<Ref<Texture2D>(const std::filesystem::path&, uint32_t size)>;
        void SetMaterialThumbnailProvider(MaterialThumbnailProvider provider)
        {
            m_MaterialThumbnail = std::move(provider);
        }
        std::function<bool(const std::filesystem::path&)> BrokenPrefab;
        // "Create Material Instance" of a .material file.
        void SetCreateInstanceCallback(PathCallback callback) { m_CreateInstance = std::move(callback); }
        // "Create Ragdoll" of a model file (its skeleton).
        void SetCreateRagdollCallback(PathCallback callback) { m_CreateRagdoll = std::move(callback); }
        // "Create Ragdoll" of a skeleton product in the details' product list.
        void SetCreateRagdollFromSkeletonCallback(std::function<void(AssetID)> callback)
        {
            m_CreateRagdollFromSkeleton = std::move(callback);
        }
        // "Extract Materials" of an imported model.
        void SetExtractMaterialsCallback(PathCallback callback) { m_ExtractMaterials = std::move(callback); }
        void SetErrorCallback(std::function<void(const std::string&)> callback) { m_ReportError = std::move(callback); }
        // Plays imported audio files from the preview; null disables playback.
        void SetAudioPreview(AudioClipPreview* preview) { m_AudioPreview = preview; }

        Browser::AssetFileOperations& Operations() { return m_Operations; }
        void SelectDrop(const std::filesystem::path& directory, const std::vector<std::filesystem::path>& files)
        {
            Navigate(directory);
            SelectAfterChange(files);
        }
        const std::filesystem::path& GetCurrentFolder() const { return m_Current; }
        void                         UpdateThumbnails() { m_Thumbnails.Update(); }
        bool ThumbnailsPending() const { return m_Thumbnails.Pending(); }
        void OpenSource(const std::filesystem::path& path) { m_OpenFile(path); }
        // The selected files and folders (absolute paths).
        std::vector<std::filesystem::path> GetSelectedFiles() const
        {
            return {m_Selection.Items().begin(), m_Selection.Items().end()};
        }
        // Re-reads folders and sources on the next frame.
        uint64_t GetAssetListingGeneration() const { return m_Cache.Generation(); }
        void Refresh();
        // The Refresh button (and the folder menu's Refresh): re-reads the folders, rescans the sources,
        // then refreshes the published products (the callback below).
        void RefreshAll();
        // A file or folder got another path by a rename or move here.
        void SetMovedCallback(std::function<void(const std::filesystem::path&, const std::filesystem::path&)> callback)
        {
            m_Operations.Moved = std::move(callback);
        }
        void SetRefreshProductsCallback(std::function<void()> callback) { m_RefreshProducts = std::move(callback); }
        // Opens the file's folder, selects the file, scrolls to it and focuses the panel.
        void Reveal(const std::filesystem::path& file);

        // The type filter: what the Filters dropdown and its chips edit.
        Browser::Filter& GetFilter() { return m_Filter; }
        // Where last frame drew the search, Filters button and type chips (screen space).
        const std::vector<Browser::Entry>& VisibleEntries() const { return m_Visible; }
        uint64_t ListingRebuilds() const { return m_Rebuilds; }
        struct FilterRowLayout
        {
            ImVec2 RowMin {}, RowMax {};       // Every item of the row.
            ImVec2 ScopeMin {}, ScopeMax {};
            ImVec2 ButtonMin {}, ButtonMax {}; // The Filters button.
            int    Chips    = 0;               // Type chips drawn.
            int    Overflow = 0;               // Types behind the "+N" chip.
            ImVec2 OverflowMin {}, OverflowMax {}; // The "+N" chip, when drawn.
            bool   MenuOpen = false;           // The Filters dropdown was drawn.
            ImVec2 MenuMin {}, MenuMax {};     // The dropdown's window.
            ImVec2 ClearCenter {};             // Its "Clear" button.
            std::vector<ImVec2> MenuRows;      // Centres of its type rows, by kind from Model on.
        };
        const FilterRowLayout& GetFilterRowLayout() const { return m_FilterRow; }

        // View settings and favorites are saved in imgui.ini.
        void InstallSettingsHandler();
        void UninstallSettingsHandler();
        ~ContentBrowserPanel() override { UninstallSettingsHandler(); }

    private:
        enum class View
        {
            Grid,
            List
        };
    public:
        // Per-file asset state shown as a badge and in the details.
        struct SourceStatus
        {
            SourceAssetMetadata Source;
            size_t              Products = 0;
        };

        struct StartupSources
        {
            std::unordered_map<std::string, SourceStatus> Files;
            std::unordered_map<AssetID, std::string> Names;
            std::map<AssetID, std::filesystem::path> Sprites;
        };
        static StartupSources PrepareSources(Project& project, const AssetRegistry& registry,
                                             const std::vector<SourceAssetMetadata>& sources,
                                             const std::vector<EditorAssetChoice>& choices);
        void ApplySources(StartupSources sources, Ref<const AssetRegistry> registry);

    private:
        // ---- navigation and data ----
        void                         Navigate(const std::filesystem::path& directory, bool record = true);
        void                         GoBack();
        void                         GoForward();
        void                         UpdateSources(bool force);
        const SourceStatus*          StatusOf(const std::filesystem::path& file) const;
        void                         RebuildVisible();
        std::string                  FolderLabel(const std::filesystem::path& file) const;
        std::vector<std::filesystem::path> VisiblePaths() const;
        std::vector<std::filesystem::path> Targets(const std::filesystem::path& clicked) const;

        // ---- drawing ----
        void DrawToolbar();
        void DrawBreadcrumbs(float width);
        void DrawFilterRow();
        void DrawTypeFilterMenu();
        void DrawStatusBar();
        void DrawTree();
        void DrawTreeNode(const std::filesystem::path& directory, const std::string& label);
        void DrawItems();
        void DrawGrid();
        void DrawList();
        void DrawPreview();
        void DrawContextMenus();
        std::filesystem::path NavigationRoot(const std::filesystem::path& file) const;
        void SyncMounts();
        void DrawDeleteDialog();
        bool                               AskMove(const std::vector<std::filesystem::path>& items,
                                                   const std::filesystem::path&              directory,
                                                   bool                                      rename = false);
        friend struct PictureDialogProbe;
        void                               DrawPictureDialog();
        ProductImportPanel                 m_PictureSettings;
        EditorAssetImportService::PictureBatch m_Pictures;
        bool                                   m_OpenPictures = false, m_SavePictureDefaults = false;
        std::string                            m_PictureError;
        void                               DrawMoveDialog();
        std::vector<std::filesystem::path> m_MoveItems, m_RelatedFiles;
        std::filesystem::path              m_MoveDirectory;
        bool                               m_MoveForRename = false;
        void DrawExtensionDialog();
        void Rename(const std::filesystem::path& item, const std::string& name);
        void DrawIcon(const Browser::Entry& entry, ImVec2 min, ImVec2 max);
        void DrawStatusBadge(const Browser::Entry& entry, ImVec2 corner);
        void DrawRenameField(const Browser::Entry& entry, float width);
        void DrawItemTooltip(const Browser::Entry& entry);
        // Selection, context menu, drag and drop for the last drawn item.
        void HandleItem(const Browser::Entry& entry);
        void AcceptDrop(const std::filesystem::path& directory);
        void HandleKeyboard(int columns);

        // ---- audio files (ContentBrowserAudio.cpp) ----
        // The published clip of an imported audio file: its header and peak envelope.
        const AudioClipSummary* AudioClipOf(const std::filesystem::path& file);
        // A waveform tile instead of the file icon; false when the file has no imported clip.
        bool DrawAudioIcon(const Browser::Entry& entry, ImVec2 min, ImVec2 max);
        // The waveform with its playhead, transport and the clip's format.
        void DrawAudioPreview(const AudioClipSummary& clip, float width);

        // ---- video files (ContentBrowserVideo.cpp) ----
        // The published clip of an imported video file: its metadata (the stream stays on disk).
        const VideoEditing::ClipSummary* VideoClipOf(const std::filesystem::path& file);
        // A film tile with the clip's length instead of the generic file icon; false for other files.
        bool DrawVideoIcon(const Browser::Entry& entry, ImVec2 min, ImVec2 max);
        // The clip's size, rate, length, codec and colour.
        void DrawVideoPreview(const VideoEditing::ClipSummary& clip);

        // ---- actions ----
        void Open(const Browser::Entry& entry);
        // Index of m_ScrollTo in the listing, or -1; ScrolledTo scrolls to the last item and clears it.
        int  ScrollTarget() const;
        void ScrolledTo();
        // The entries of the Add menu, and the popup of an entry that needs a choice first.
        void DrawNewAssets(const std::filesystem::path& folder);
        void DrawNewAssetChoice();
        void StartNew(const NewAsset& asset, const std::filesystem::path& folder, const std::string& stem);
        std::string CreateNew(const NewAsset& asset, const std::filesystem::path& folder, std::string name);
        // The item that has no file yet: m_Renaming is its path until the name is confirmed.
        std::optional<NewAsset> m_Draft;
        std::string             m_DraftError;
        std::optional<NewAsset> m_Choosing;
        std::filesystem::path   m_ChoosingFolder;
        bool                    m_OpenChoice = false;
        void StartRename(const std::filesystem::path& item);
        void CommitRename();
        void RequestDelete(std::vector<std::filesystem::path> items);
        void Duplicate(const std::vector<std::filesystem::path>& items);
        void CopyToClipboard(const std::vector<std::filesystem::path>& items, bool cut);
        void Paste(const std::filesystem::path& directory);
        void MoveInto(const std::vector<std::filesystem::path>& items, const std::filesystem::path& directory);
        void NewFolder(const std::filesystem::path& parent);
        void ToggleFavorite(const std::filesystem::path& directory);
        bool IsFavorite(const std::filesystem::path& directory) const;
        void Report(const AssetError& error);
        void SelectAfterChange(const std::vector<std::filesystem::path>& paths);

        // ---- callbacks and services ----
        PathCallback m_OpenFile, m_ImportSettings, m_ExtractMaterials;
        FilesCallback m_Import;
        PathCallback m_CreateRagdoll;
        std::function<void(const std::vector<std::filesystem::path>&)> m_CreateAudioEventFromClips,
            m_CreateMusicSetFromClips;
        std::function<void(AssetID)> m_CreateRagdollFromSkeleton;
        MaterialThumbnailProvider m_MaterialThumbnail;
        PathCallback              m_CreateInstance;
        std::function<void(const std::string&)> m_ReportError;
        std::function<void()>                   m_RefreshProducts;
        EditorAssetImportService*                m_Service = nullptr;
        const EditorProgress*                    m_Progress = nullptr;
        ProgressPopupHost                        m_ProgressHost;
        int                                      m_ProgressHostFrame = -1;
        Browser::AssetFileOperations             m_Operations;
        Browser::DirectoryCache                  m_Cache;
        void                                     DrawSpriteRow(AssetID id);
        std::map<AssetID, std::filesystem::path> m_SpriteFiles;
        Browser::ThumbnailCache                  m_Thumbnails;

        // ---- location ----
        void                                         DrawPrefabDialog();
        void                                         AcceptObject(const std::filesystem::path& target);
        PrefabRequest                                m_PrefabRequest;
        std::filesystem::path                        m_PrefabTarget;
        bool                                         m_ReplacePrefab = false;
        std::filesystem::path              m_Root;
        std::map<std::string, std::filesystem::path> m_ServiceMounts, m_Mounts;
        std::filesystem::path              m_Current;
        std::vector<std::filesystem::path> m_Back, m_Forward;
        bool                               m_RevealCurrent = true; // Opens the tree down to the current folder.

        // ---- view ----
        View                   m_View       = View::Grid;
        float                  m_IconSize   = FileCard::DefaultIconSize;
        bool                   m_ShowPreview = true;
        float                  m_ColumnHeight = 0.0f; // Height of the folder, item and preview columns.
        Browser::SortKey       m_SortKey    = Browser::SortKey::Name;
        bool                   m_Ascending  = true;
        Browser::Filter        m_Filter;
        bool                   m_CurrentOnly = false;
        // Keep the sorted, unfiltered files across edits to the query.
        std::vector<std::filesystem::path> m_SearchRoots, m_SearchDirectories;
        std::vector<Browser::Entry> m_Library;
        std::chrono::steady_clock::time_point m_NextCheck {};
        uint64_t               m_ListedGeneration = ~uint64_t(0), m_Rebuilds = 0;
        Browser::Filter        m_ListedFilter;
        Browser::SortKey       m_ListedSort = Browser::SortKey::Name;
        bool                   m_ListedAscending = true;
        Browser::Selection     m_FolderSelection;
        FilterRowLayout        m_FilterRow;
        std::array<char, 256>  m_Search {};
        std::vector<Browser::Entry> m_Visible;
        int                    m_Columns = 1;

        // ---- selection and editing ----
        Browser::Selection                 m_Selection;
        std::filesystem::path              m_Pressed; // A selected item that may start a group drag.
        std::filesystem::path              m_Renaming;
        std::array<char, 256>              m_RenameBuffer {};
        bool                               m_RenameFocus = false;
        // Bytes to select when the rename field opens: the name without its
        // extension (the whole name for folders); -1 once applied.
        int m_RenameSelection = -1;
        std::filesystem::path                   m_ScrollTo; // Scrolled into view once it is listed (Reveal).
        bool                                    m_FocusRequested = false;
        std::vector<std::filesystem::path> m_Clipboard;
        bool                               m_ClipboardCut = false;
        std::vector<std::filesystem::path> m_DragItems;
        bool                               m_Dragging = false; // The payload in flight came from this browser.
        std::vector<std::filesystem::path> m_MenuTargets; // Items the open context menu acts on.
        std::filesystem::path              m_MenuFolder;  // Folder for background / tree menus.
        bool                               m_OpenItemMenu = false, m_OpenFolderMenu = false;
        // A name typed without the file's extension (or with another one), until it is answered.
        std::filesystem::path              m_ExtensionItem;
        std::string                        m_ExtensionName;
        std::vector<std::filesystem::path> m_DeleteTargets;
        std::optional<Browser::DeletionPreview> m_DeletePreview;
        bool                               m_OpenDeleteDialog = false;

        // ---- favorites (stored relative to the asset folder) ----
        std::vector<std::string> m_Favorites;
        std::string              m_SavedDirectory;
        IniSection               m_Settings;

        // ---- asset state ----
        std::unordered_map<std::string, SourceStatus> m_Sources; // By normalized absolute path.
        std::unordered_map<AssetID, std::string> m_ProductNames;
        Ref<const AssetRegistry>                      m_Registry;
        uint64_t                                      m_SourcesGeneration = ~uint64_t(0);
        double                                        m_SourcesTime       = 0.0;
        bool                                          m_SourcesDirty      = true;

        // ---- audio ----
        AudioClipPreview* m_AudioPreview = nullptr;
        AudioPreviewCache m_AudioClips;
        // Why the last import of a source failed (shown for HRTF data sets).
        AudioSpatialEditing::ImportFailures m_ImportFailures;
        // ---- video ----
        VideoEditing::ClipInfoCache m_VideoClips;

        // ---- preview ----
        std::filesystem::path              m_PreviewPath;
        std::string                        m_PreviewText;
        std::optional<std::vector<SourceAssetMetadata>> m_Dependents;
    };
} // namespace Kans
