#pragma once
#include <filesystem>
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "KansEditorCore/Assets/AssetDocuments.h"

namespace Kans
{
    class EditorAssetImportService;

    class MaterialParameterCollectionPanel
    {
        friend class EditorLayer;
    public:
        void Bind(EditorAssetImportService* service);
        bool Open(const std::filesystem::path& file, bool discard = false);
        bool Save();
        bool IsDirty() const { return m_Dirty; }
        const std::string& GetStatus() const { return m_Status; }
        void Draw();
        const std::filesystem::path& GetFile() const { return m_File; }
        AssetDocument*               ToolDocument(const std::filesystem::path& file, bool editing);
        void                         RefreshPanel(const std::filesystem::path& file);
        void                         FileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
        std::vector<std::filesystem::path> UnsavedDrafts() const;
        bool HasFocus() const { return m_Focused; }

    private:
        EditorAssetImportService*   m_Service = nullptr;
        std::filesystem::path       m_File;
        std::map<std::filesystem::path, AssetDocument> m_Documents;
        MaterialParameterCollection                    m_Data;
        std::string                 m_Status;
        bool                        m_Dirty = false, m_Focused = false;
    };
} // namespace Kans
