#pragma once
#include <filesystem>
#include <string>
#include "Kans3D/Physics/PhysicsSettings.h"
#include "Components/ComponentEditors.h"

namespace Kans
{
    class AssetDocuments;
    class EditorAssetImportService;

    // Edits a .physmat file: friction, bounciness and their combine modes, and the acoustic material
    // (a Steam Audio preset or custom absorption, transmission and scattering). Saving writes the
    // YAML and rebuilds the asset; colliders using it (also while playing) pick up the change.
    class PhysicsMaterialPanel
    {
        friend class EditorLayer;
        AssetDocuments* m_Sources = nullptr;

    public:
        void Bind(EditorAssetImportService* service) { m_Service = service; }
        // Loads `file`; false (with the reason in the status) when it cannot be read.
        bool Open(const std::filesystem::path& file, bool discard = false);
        void Draw();
        bool Save();
        bool IsDirty() const { return m_Dirty; }
        void ApplySnapshot(const PhysicsMaterialValues& values, bool dirty)
        {
            m_Values = values;
            if (!dirty)
                m_Saved = values;
            m_Dirty = dirty;
        }
        // Ctrl+S saves the material instead of the scene while the panel has focus.
        bool                         HasFocus() const { return m_Focused; }
        const std::filesystem::path& GetFile() const { return m_File; }
        void SetFile(const std::filesystem::path& file) { m_File = file; } // Renamed or moved.
        const PhysicsMaterialValues& GetValues() const { return m_Values; }
        const std::string&           GetStatus() const { return m_Status; }
        // Where the Acoustics rows were drawn in the last frame, for UI tests.
        const ComponentEditors::AcousticBoxes& GetAcousticBoxes() const { return m_Acoustic; }

    private:
        EditorAssetImportService* m_Service = nullptr;
        std::filesystem::path     m_File;
        PhysicsMaterialValues     m_Values, m_Saved;
        bool                      m_Dirty = false, m_Focused = false;
        std::string               m_Status;
        ComponentEditors::AcousticBoxes m_Acoustic;
    };
} // namespace Kans
