#pragma once
#include <filesystem>
#include <vector>
#include "KansEditorCore/Assets/EditorAssetChoice.h"
#include "Kans3D/Asset/Runtime/RenderTexture.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
namespace Kans
{
    class AssetDocuments;
    class EditorAssetImportService;
    class Scene;
    class RenderTexturePanel
    {
        friend class EditorLayer;
        AssetDocuments* m_Sources = nullptr;

    public:
        void Bind(EditorAssetImportService* service) { m_Service = service; }
        void SetAssetChoices(const std::vector<EditorAssetChoice>& choices)
        {
            m_Materials.clear();
            for (const auto& choice : choices)
                if (choice.Type == AssetType::Material)
                    m_Materials.push_back(choice);
        }
        void SetResources(std::shared_ptr<RenderAssetCache> cache) { m_Cache = std::move(cache); }
        bool Open(const std::filesystem::path&, bool discard = false);
        void Draw(const Scene* scene = nullptr);
        bool Save();
        bool IsDirty() const { return m_Dirty; }
        void ApplySnapshot(const RenderTextureSpecification& values, bool dirty)
        {
            m_Values = values;
            m_Dirty = dirty;
        }
        const std::string& GetStatus() const { return m_Status; }
        bool HasFocus() const { return m_Focused; }
        const std::filesystem::path&      GetFile() const { return m_File; }
        void SetFile(const std::filesystem::path& file) { m_File = file; } // Renamed or moved.
        const RenderTextureSpecification& GetValues() const { return m_Values; }
        // The open file's published Texture (invalid until it is imported or without a project).
        AssetID TextureID() const;

    private:
        std::vector<EditorAssetChoice>    m_Materials;
        EditorAssetImportService*         m_Service = nullptr;
        std::shared_ptr<RenderAssetCache> m_Cache;
        std::filesystem::path             m_File;
        RenderTextureSpecification        m_Values;
        std::string                       m_Status;
        bool                              m_Dirty = false, m_Focused = false;
    };
} // namespace Kans
