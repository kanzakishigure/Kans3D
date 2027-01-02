#pragma once
#include <string>
#include "KansEditorCore/Panels/EnvironmentMapCache.h"

namespace Kans
{
    class PropertiesPanel;
    class Scene;
    class SceneSettingsPanel
    {
    public:
        explicit SceneSettingsPanel(PropertiesPanel& properties) : m_Properties(properties) {}
        void Draw(uint64_t assetListingGeneration = 0);
        void ResetScene() { m_MaterialCollectionConflict = false; }
        void InvalidateEnvironmentMaps() { m_EnvironmentMaps.Invalidate(); }
        // Project-relative map the editor lights scenes without environment settings with.
        void SetDefaultEnvironment(std::filesystem::path map) { m_DefaultEnvironment = std::move(map); }

    private:
        PropertiesPanel&      m_Properties;
        EnvironmentMapCache   m_EnvironmentMaps;
        std::filesystem::path m_DefaultEnvironment;
        std::string           m_Search;
        bool                  m_ModifiedOnly               = false;
        bool                  m_MaterialCollectionConflict = false;
        void                  DrawSceneSettings(Scene& scene, uint64_t assetListingGeneration);
        void                  DrawEnvironmentGroups(Scene& scene, uint64_t assetListingGeneration);
        void                  DrawPostProcess(Scene& scene);
    };
} // namespace Kans
