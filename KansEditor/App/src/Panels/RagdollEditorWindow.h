#pragma once
#include <algorithm>
#include <memory>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "RagdollEditorPanel.h"
#include "Kans3D/Scene/Entity.h"
#include "UI/AssetEditorWindow.h"

namespace Kans
{
    // The Ragdoll editor: an asset editor (AssetEditorWindow) with a document per open `.ragdoll` (RagdollEditorPanel),
    // shown as a major tab of the main window or a tab of its own window, and per new ragdoll being generated. Its
    // inner layout: the Skeleton tree on the left, the Viewport in the centre (it does not close), Details on the
    // right. The editor's bindings reach every document, open or opened later. Each document renders its preview
    // through a renderer of its own (RagdollPreviewRenderer, freed with the document): only the document whose
    // Viewport panel draws renders, and its simulation advances only then.
    class RagdollEditorWindow
    {
    public:
        RagdollEditorWindow();

        void SetAssetManager(AssetManager* assets);
        void SetAssetChoices(std::vector<EditorAssetChoice> choices);
        void SetReadOnly(std::function<bool(const std::filesystem::path&)> readOnly);
        // After a save (and after Create writes a new file): rebuild the file.
        void SetSavedCallback(std::function<void(const std::filesystem::path&)> saved);
        // Renders a document's preview scene with that document's renderer (0: no image).
        using RenderPreview = std::function<uintptr_t(RagdollPreviewRenderer&, const Ref<Scene>&, const EditorCamera&, glm::uvec2,
                                                      const std::vector<GizmoDraw>&)>;
        void SetPreviewRenderer(RenderPreview render);
        // Runs on each new document after the editor's bindings (before it reads its file).
        void SetConfigure(std::function<void(RagdollEditorPanel&)> configure) { m_Configure = std::move(configure); }

        // Opens the file in a tab, previewing `source` (or focuses its tab when it is open, in either host, keeping the
        // source it has). A file that cannot be read opens a tab that says why (LastError too); one open already that
        // could not be read is read again.
        RagdollEditorPanel* Open(const std::filesystem::path& file, std::optional<RagdollEditing::PreviewSource> source = {});
        // The same without making its tab the active one or bringing its host to the front; null (and no tab) when it
        // cannot be read.
        RagdollEditorPanel* OpenInBackground(const std::filesystem::path&                 file,
                                             std::optional<RagdollEditing::PreviewSource> source = {});
        // A new ragdoll of `source`'s skeleton in a tab of its own, named after `stem`: Create (in its Details) writes
        // "<stem>.ragdoll" in `directory`, the tab becomes that file's document and `created` gets the file. Closed
        // before Create, it asks nothing and writes nothing. Null (LastError says why) when it cannot start.
        RagdollEditorPanel* BeginCreate(const std::filesystem::path&                      directory,
                                        const std::string&                                stem,
                                        const RagdollEditing::PreviewSource&              source,
                                        Ref<const MeshAsset>                              mesh,
                                        std::function<void(const std::filesystem::path&)> created);
        const std::string&  LastError() const { return m_LastError; }
        RagdollEditorPanel* Find(const std::filesystem::path& file) const;
        // Each open document, in either host.
        std::vector<RagdollEditorPanel*> Documents() const;
        // The documents' preview renderers still alive (each document owns one until it is freed).
        size_t LiveRenderers() const
        {
            return size_t(std::count_if(m_Renderers.begin(), m_Renderers.end(), [](const auto& r) { return !r.expired(); }));
        }

        void                     Draw() { m_Window.Draw(); }
        bool                     HasFocus() const { return m_Window.HasFocus(); }
        AssetEditorWindow&       Window() { return m_Window; }
        const AssetEditorWindow& Window() const { return m_Window; }

        static AssetEditorWindow::Config WindowConfig();
        // What a character previews: its Animator's skeleton, its prefab's model and the controller pose matching
        // follows; none without an Animator skeleton.
        static std::optional<RagdollEditing::PreviewSource> SourceOf(Entity character);

    private:
        // The editor's bindings and the document's own preview renderer, then Configure.
        std::unique_ptr<RagdollEditorPanel> Make();
        void                                Apply(RagdollEditorPanel& document) const;
        RagdollEditorPanel* Open(const std::filesystem::path& file, std::optional<RagdollEditing::PreviewSource> source, bool focus);

        AssetEditorWindow                                 m_Window;
        AssetManager*                                     m_Assets = nullptr;
        std::vector<EditorAssetChoice>                    m_Choices;
        std::function<bool(const std::filesystem::path&)> m_ReadOnly;
        std::function<void(const std::filesystem::path&)> m_Saved;
        RenderPreview                                     m_Render;
        std::vector<std::weak_ptr<RagdollPreviewRenderer>> m_Renderers;
        std::function<void(RagdollEditorPanel&)>          m_Configure;
        std::string                                       m_LastError;
    };
} // namespace Kans
