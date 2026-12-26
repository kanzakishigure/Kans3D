#pragma once
#include <filesystem>
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"

namespace Kans
{
    class EditorAssetImportService;

    class MaterialParameterCollectionPanel
    {
    public:
        void Bind(EditorAssetImportService* service);
        bool Open(const std::filesystem::path& file, bool discard = false);
        bool Save();
        bool IsDirty() const { return m_Dirty; }
        const std::string& GetStatus() const { return m_Status; }
        void Draw();
        const std::filesystem::path& GetFile() const { return m_File; }
        void SetFile(const std::filesystem::path& file) { m_File = file; } // Renamed or moved.
        bool HasFocus() const { return m_Focused; }

    private:
        EditorAssetImportService*   m_Service = nullptr;
        std::filesystem::path       m_File;
        MaterialParameterCollection m_Data, m_Saved;
        std::string                 m_Status;
        bool                        m_Dirty = false, m_Focused = false;
    };
} // namespace Kans
