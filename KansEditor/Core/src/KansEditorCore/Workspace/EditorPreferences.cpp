#include "KansEditorCore/Workspace/EditorPreferences.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Project/RecentProjects.h"
#include "KansEditorCore/Workspace/EditorVisibilityStore.h"

namespace Kans
{
    namespace
    {
        constexpr int Version = 1;

        // Reads one field; a missing or mistyped value keeps `value` (the default).
        template<class T>
        void Read(const YAML::Node& node, const char* key, T& value)
        {
            try
            {
                if (const auto field = node[key])
                    value = field.as<T>();
            }
            catch (const std::exception&)
            {}
        }
        void ReadFloat(const YAML::Node& node, const char* key, float& value, float low, float high)
        {
            float read = value;
            Read(node, key, read);
            if (std::isfinite(read))
                value = std::clamp(read, low, high);
        }
        void ReadColor(const YAML::Node& node, const char* key, glm::vec4& value)
        {
            try
            {
                const auto field = node[key];
                if (!field || !field.IsSequence() || field.size() != 4)
                    return;
                glm::vec4 read;
                for (int i = 0; i < 4; ++i)
                {
                    read[i] = field[size_t(i)].as<float>();
                    if (!std::isfinite(read[i]))
                        return;
                }
                value = glm::clamp(read, glm::vec4(0.0f), glm::vec4(1.0f));
            }
            catch (const std::exception&)
            {}
        }
        void WriteColor(YAML::Emitter& out, const char* key, const glm::vec4& value)
        {
            out << YAML::Key << key << YAML::Value << YAML::Flow << YAML::BeginSeq;
            for (int i = 0; i < 4; ++i)
                out << value[i];
            out << YAML::EndSeq;
        }

        void ReadGrid(const YAML::Node& grid, GridSettings& g)
        {
            if (!grid || !grid.IsMap())
                return;
            ReadFloat(grid, "CellSize", g.CellSize, 0.01f, 1000.0f);
            int major = int(g.MajorEvery);
            Read(grid, "MajorEvery", major);
            g.MajorEvery = uint32_t(std::clamp(major, 2, 100));
            ReadColor(grid, "MinorColor", g.MinorColor);
            ReadColor(grid, "MajorColor", g.MajorColor);
            ReadColor(grid, "XAxisColor", g.XAxisColor);
            ReadColor(grid, "YAxisColor", g.YAxisColor);
            ReadColor(grid, "ZAxisColor", g.ZAxisColor);
            ReadFloat(grid, "LineWidth", g.LineWidth, 0.5f, 4.0f);
            ReadFloat(grid, "FadeDistance", g.FadeDistance, 5.0f, 10000.0f);
        }

        void WriteGrid(YAML::Emitter& out, const GridSettings& g)
        {
            out << YAML::Key << "Grid" << YAML::Value << YAML::BeginMap;
            out << YAML::Key << "CellSize" << YAML::Value << g.CellSize;
            out << YAML::Key << "MajorEvery" << YAML::Value << g.MajorEvery;
            WriteColor(out, "MinorColor", g.MinorColor);
            WriteColor(out, "MajorColor", g.MajorColor);
            WriteColor(out, "XAxisColor", g.XAxisColor);
            WriteColor(out, "YAxisColor", g.YAxisColor);
            WriteColor(out, "ZAxisColor", g.ZAxisColor);
            out << YAML::Key << "LineWidth" << YAML::Value << g.LineWidth;
            out << YAML::Key << "FadeDistance" << YAML::Value << g.FadeDistance;
            out << YAML::EndMap;
        }

        bool SameGrid(const GridSettings& g, const GridSettings& h)
        {
            return g.Enabled == h.Enabled && g.CellSize == h.CellSize && g.MajorEvery == h.MajorEvery &&
                   g.MinorColor == h.MinorColor && g.MajorColor == h.MajorColor && g.XAxisColor == h.XAxisColor &&
                   g.YAxisColor == h.YAxisColor && g.ZAxisColor == h.ZAxisColor && g.LineWidth == h.LineWidth &&
                   g.FadeDistance == h.FadeDistance;
        }

        const char* HostName(AssetEditorHost host) { return host == AssetEditorHost::NewWindow ? "NewWindow" : "MainWindow"; }
        const char* OpenLocationName(AssetEditorOpenLocation location)
        {
            return location == AssetEditorOpenLocation::NewWindow  ? "NewWindow" :
                   location == AssetEditorOpenLocation::MainWindow ? "MainWindow" :
                                                                     "Default";
        }

        // The largest window size accepted from the file (larger values keep the default).
        constexpr uint32_t MaxResolution = 16384;
    } // namespace

    const std::vector<PlayResolutionPreset>& PlayResolutionPresets()
    {
        static const std::vector<PlayResolutionPreset> list {{"1920 x 1080", 1920, 1080},
                                                             {"1280 x 720", 1280, 720},
                                                             {"2560 x 1440", 2560, 1440},
                                                             {"1080 x 1920 (portrait)", 1080, 1920},
                                                             {"750 x 1334 (phone)", 750, 1334}};
        return list;
    }

    bool operator==(const EditorPreferences& a, const EditorPreferences& b)
    {
        return a.Mode == b.Mode && a.NewWindowResolution == b.NewWindowResolution && a.EditorTools == b.EditorTools &&
               a.Autosave == b.Autosave && a.AutosaveMinutes == b.AutosaveMinutes && a.AutosaveCopies == b.AutosaveCopies &&
               a.AutoImportAssets == b.AutoImportAssets && a.AutoBuildScripts == b.AutoBuildScripts &&
               a.ScriptEditor == b.ScriptEditor && a.ScriptCommand == b.ScriptCommand &&
               a.CentreNewWindow == b.CentreNewWindow && a.NewWindowPosition == b.NewWindowPosition &&
               a.VfxSolidBackground == b.VfxSolidBackground && a.VfxBackground == b.VfxBackground &&
               SameGrid(a.Grid, b.Grid) && a.DrawerHeights == b.DrawerHeights &&
               a.AssetEditorOpen == b.AssetEditorOpen && a.AssetEditorLastHosts == b.AssetEditorLastHosts;
    }

    AssetEditorHost ChooseAssetEditorHost(const EditorPreferences& preferences, const std::string& kind)
    {
        switch (preferences.AssetEditorOpen)
        {
            case AssetEditorOpenLocation::NewWindow:
                return AssetEditorHost::NewWindow;
            case AssetEditorOpenLocation::MainWindow:
                return AssetEditorHost::MainWindow;
            case AssetEditorOpenLocation::Default:
                break;
        }
        const auto last = preferences.AssetEditorLastHosts.find(kind);
        return last != preferences.AssetEditorLastHosts.end() ? last->second : AssetEditorHost::MainWindow;
    }

    PlayWindowPlacement PlacePlayWindow(const EditorPreferences& preferences, glm::ivec2 desktopPosition,
                                        glm::uvec2 desktopSize)
    {
        PlayWindowPlacement placement;
        const glm::uvec2    chosen = preferences.NewWindowResolution;
        // 0 x 0 (either side 0) is the desktop's resolution, as Unreal's.
        placement.Size = chosen.x == 0 || chosen.y == 0 ? desktopSize : chosen;
        if (preferences.CentreNewWindow)
            placement.Position =
                desktopPosition + (glm::ivec2(desktopSize) - glm::ivec2(placement.Size)) / 2;
        else
            placement.Position = desktopPosition + preferences.NewWindowPosition;
        return placement;
    }

    EditorPreferencesStore::EditorPreferencesStore(std::filesystem::path file) : m_File(std::move(file)) {}

    std::filesystem::path EditorPreferencesStore::DefaultStorageFile()
    {
        return RecentProjects::DefaultStorageFile().parent_path() / "editor-preferences.yaml";
    }

    void EditorPreferencesStore::Load()
    {
        m_Preferences = {};
        m_Dirty       = false;
        try
        {
            std::ifstream input(m_File);
            if (!input)
                return;
            const auto root = YAML::Load(input);
            if (!root.IsMap())
                return;
            auto& p = m_Preferences;
            Read(root,"EditorTools",p.EditorTools);
            Read(root, "Autosave", p.Autosave);
            Read(root, "AutosaveMinutes", p.AutosaveMinutes);
            Read(root, "AutosaveCopies", p.AutosaveCopies);
            p.AutosaveMinutes = std::clamp(p.AutosaveMinutes, 1, 60);
            p.AutosaveCopies = std::clamp(p.AutosaveCopies, 1, 50);
            Read(root,"AutoBuildScripts",p.AutoBuildScripts);
            Read(root, "AutoImportAssets", p.AutoImportAssets);
            Read(root,"ScriptEditor",p.ScriptEditor);
            Read(root,"ScriptCommand",p.ScriptCommand);
            if (const auto play = root["Play"]; play && play.IsMap())
            {
                std::string mode;
                Read(play, "Mode", mode);
                if (mode == "NewEditorWindow")
                    p.Mode = PlayMode::NewEditorWindow;
                glm::ivec2 size = glm::ivec2(p.NewWindowResolution);
                Read(play, "Width", size.x);
                Read(play, "Height", size.y);
                if (size.x >= 0 && size.y >= 0 && size.x <= int(MaxResolution) && size.y <= int(MaxResolution))
                    p.NewWindowResolution = glm::uvec2(size);
                Read(play, "Centre", p.CentreNewWindow);
                Read(play, "Left", p.NewWindowPosition.x);
                Read(play, "Top", p.NewWindowPosition.y);
            }
            if (const auto viewports = root["Viewports"]; viewports && viewports.IsMap())
            {
                ReadGrid(viewports["Grid"], p.Grid);
                Read(viewports, "VfxSolidBackground", p.VfxSolidBackground);
                ReadColor(viewports, "VfxBackground", p.VfxBackground);
            }
            if (const auto editors = root["AssetEditors"]; editors && editors.IsMap())
            {
                std::string location;
                Read(editors, "OpenLocation", location);
                if (location == "NewWindow")
                    p.AssetEditorOpen = AssetEditorOpenLocation::NewWindow;
                else if (location == "MainWindow")
                    p.AssetEditorOpen = AssetEditorOpenLocation::MainWindow;
                if (const auto last = editors["LastLocation"]; last && last.IsMap())
                    for (const auto& entry : last)
                    {
                        std::string kind, host;
                        try
                        {
                            kind = entry.first.as<std::string>();
                            host = entry.second.as<std::string>();
                        }
                        catch (const std::exception&)
                        {
                            continue;
                        }
                        if (!kind.empty() && (host == "NewWindow" || host == "MainWindow"))
                            p.AssetEditorLastHosts[kind] =
                                host == "NewWindow" ? AssetEditorHost::NewWindow : AssetEditorHost::MainWindow;
                    }
            }
            if (const auto drawers = root["Drawers"]; drawers && drawers.IsMap())
                for (const auto& drawer : drawers)
                {
                    std::string id;
                    float       height = 0.0f;
                    try
                    {
                        id = drawer.first.as<std::string>();
                    }
                    catch (const std::exception&)
                    {
                        continue;
                    }
                    if (!drawer.second.IsMap())
                        continue;
                    Read(drawer.second, "Height", height);
                    if (!id.empty() && std::isfinite(height) && height > 0.0f)
                        p.DrawerHeights[id] = std::clamp(height, DrawerHeightLowest, DrawerHeightHighest);
                }
        }
        catch (const std::exception&)
        {
            // An unparsable file: the defaults set above stay.
        }
    }

    void EditorPreferencesStore::Set(const EditorPreferences& preferences)
    {
        if (preferences == m_Preferences)
            return;
        m_Preferences = preferences;
        m_Dirty       = true;
    }

    bool EditorPreferencesStore::Flush()
    {
        if (!m_Dirty)
            return true;
        if (m_File.empty())
            return false;
        try
        {
            const auto&   p = m_Preferences;
            YAML::Emitter out;
            out.SetFloatPrecision(9); // Floats read back bit-exact.
            out << YAML::BeginMap << YAML::Key << "Version" << YAML::Value << Version;
            out << YAML::Key << "EditorTools" << YAML::Value << p.EditorTools;
            out << YAML::Key << "Autosave" << YAML::Value << p.Autosave;
            out << YAML::Key << "AutosaveMinutes" << YAML::Value << p.AutosaveMinutes;
            out << YAML::Key << "AutosaveCopies" << YAML::Value << p.AutosaveCopies;
            out << YAML::Key << "AutoBuildScripts" << YAML::Value << p.AutoBuildScripts;
            out << YAML::Key << "AutoImportAssets" << YAML::Value << p.AutoImportAssets;
            out << YAML::Key << "ScriptEditor" << YAML::Value << p.ScriptEditor;
            out << YAML::Key << "ScriptCommand" << YAML::Value << p.ScriptCommand;
            out << YAML::Key << "Play" << YAML::Value << YAML::BeginMap;
            out << YAML::Key << "Mode" << YAML::Value
                << (p.Mode == PlayMode::NewEditorWindow ? "NewEditorWindow" : "SelectedViewport");
            out << YAML::Key << "Width" << YAML::Value << p.NewWindowResolution.x;
            out << YAML::Key << "Height" << YAML::Value << p.NewWindowResolution.y;
            out << YAML::Key << "Centre" << YAML::Value << p.CentreNewWindow;
            out << YAML::Key << "Left" << YAML::Value << p.NewWindowPosition.x;
            out << YAML::Key << "Top" << YAML::Value << p.NewWindowPosition.y;
            out << YAML::EndMap;
            out << YAML::Key << "Viewports" << YAML::Value << YAML::BeginMap;
            WriteGrid(out, p.Grid);
            out << YAML::Key << "VfxSolidBackground" << YAML::Value << p.VfxSolidBackground;
            WriteColor(out, "VfxBackground", p.VfxBackground);
            out << YAML::EndMap;
            out << YAML::Key << "AssetEditors" << YAML::Value << YAML::BeginMap;
            out << YAML::Key << "OpenLocation" << YAML::Value << OpenLocationName(p.AssetEditorOpen);
            if (!p.AssetEditorLastHosts.empty())
            {
                out << YAML::Key << "LastLocation" << YAML::Value << YAML::BeginMap;
                for (const auto& [kind, host] : p.AssetEditorLastHosts)
                    out << YAML::Key << kind << YAML::Value << HostName(host);
                out << YAML::EndMap;
            }
            out << YAML::EndMap;
            if (!p.DrawerHeights.empty())
            {
                out << YAML::Key << "Drawers" << YAML::Value << YAML::BeginMap;
                for (const auto& [id, height] : p.DrawerHeights)
                    out << YAML::Key << id << YAML::Value << YAML::BeginMap << YAML::Key << "Height" << YAML::Value
                        << height << YAML::EndMap;
                out << YAML::EndMap;
            }
            out << YAML::EndMap;
            std::error_code ec;
            std::filesystem::create_directories(m_File.parent_path(), ec);
            if (!out.good() || !EditorVisibilityStore::WriteFile(m_File, out.c_str()))
                return false;
            m_Dirty = false;
            return true;
        }
        catch (const std::exception&)
        {
            return false;
        }
    }
} // namespace Kans
