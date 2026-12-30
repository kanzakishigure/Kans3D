#include "KansEditorCore/Workspace/EditorViewState.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Core/FileSystem/FileSystem.h"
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
        template<class Enum>
        void ReadEnum(const YAML::Node& node, const char* key, Enum& value, int count)
        {
            int read = int(value);
            Read(node, key, read);
            if (read >= 0 && read < count)
                value = Enum(read);
        }
        template<class T, int N>
        bool ReadVector(const YAML::Node& node, const char* key, glm::vec<N, T>& value)
        {
            try
            {
                const auto field = node[key];
                if (!field || !field.IsSequence() || field.size() != size_t(N))
                    return false;
                glm::vec<N, T> read;
                for (int i = 0; i < N; ++i)
                    read[i] = field[size_t(i)].template as<T>();
                for (int i = 0; i < N; ++i)
                    if (!std::isfinite(read[i]))
                        return false;
                value = read;
                return true;
            }
            catch (const std::exception&)
            {
                return false;
            }
        }
        template<int N>
        void Write(YAML::Emitter& out, const char* key, const glm::vec<N, float>& value)
        {
            out << YAML::Key << key << YAML::Value << YAML::Flow << YAML::BeginSeq;
            for (int i = 0; i < N; ++i)
                out << value[i];
            out << YAML::EndSeq;
        }

        ViewportOptions ReadOptions(const YAML::Node& node)
        {
            ViewportOptions o;
            if (!node || !node.IsMap())
                return o;
            Read(node, "AmbientOcclusionBuffer", o.AmbientOcclusionBuffer);
            Read(node, "BentNormalsBuffer", o.BentNormalsBuffer);
            int reflection = o.ReflectionDebug;
            Read(node, "ReflectionDebug", reflection);
            if (reflection >= 0 && reflection <= 3)
                o.ReflectionDebug = reflection;
            ReadEnum(node, "ViewMode", o.ViewMode, int(SceneViewMode::IndirectDiffuse) + 1);
            Read(node, "ShowIcons", o.ShowIcons);
            Read(node, "ShowProbes", o.ShowProbes);
            Read(node, "ShowVolumes", o.ShowVolumes);
            Read(node, "ShowVolumeSamples", o.ShowVolumeSamples);
            Read(node, "ShowCameraProbes", o.ShowCameraProbes);
            Read(node, "ShowTake", o.ShowTake);
            Read(node, "ShowStats", o.ShowStats);
            ReadFloat(node, "GizmoSize", o.GizmoSize, 60.0f, 220.0f);
            Read(node, "RPicksScaleTool", o.RPicksScaleTool);
            Read(node, "Grid", o.Grid);
            Read(node, "Outline", o.Outline);
            Read(node, "Stencil", o.Stencil);
            Read(node, "DebugNormals", o.DebugNormals);
            uint32_t physics = o.PhysicsView;
            Read(node, "PhysicsView", physics);
            o.PhysicsView = physics & 0x1FFu; // The PhysicsDebugFlags bits.
            Read(node, "ShowAllAudio", o.ShowAllAudio);
            Read(node, "ShowOcclusionRays", o.ShowOcclusionRays);
            Read(node, "EditorCameraInPlay", o.EditorCameraInPlay);
            Read(node, "GameView", o.GameView);
            int tool = o.Tool;
            Read(node, "Tool", tool);
            if (tool >= 0 && tool <= 4)
                o.Tool = uint8_t(tool);
            ReadEnum(node, "Orientation", o.Orientation, 3);
            ReadEnum(node, "Pivot", o.Pivot, 2);
            Read(node, "PlanePixelCells", o.SnapPlane.PixelCells);
            Read(node, "PlanePixels", o.SnapPlane.Pixels);
            Read(node, "PlaneGrid", o.SnapPlane.Grid);
            Read(node, "PlaneNeighbours", o.SnapPlane.Neighbours);
            Read(node, "PlaneEnclose", o.SnapPlane.Enclose);
            Read(node, "Snap", o.Snap);
            ReadFloat(node, "SnapMove", o.SnapMove, 0.01f, 360.0f);
            ReadFloat(node, "SnapRotate", o.SnapRotate, 0.01f, 360.0f);
            ReadFloat(node, "SnapScale", o.SnapScale, 0.01f, 360.0f);
            return o;
        }

        void WriteOptions(YAML::Emitter& out, const ViewportOptions& o)
        {
            out << YAML::Key << "Viewport" << YAML::Value << YAML::BeginMap;
            out << YAML::Key << "AmbientOcclusionBuffer" << YAML::Value << o.AmbientOcclusionBuffer;
            out << YAML::Key << "BentNormalsBuffer" << YAML::Value << o.BentNormalsBuffer;
            out << YAML::Key << "ReflectionDebug" << YAML::Value << o.ReflectionDebug;
            out << YAML::Key << "ViewMode" << YAML::Value << int(o.ViewMode);
            out << YAML::Key << "ShowIcons" << YAML::Value << o.ShowIcons;
            out << YAML::Key << "ShowProbes" << YAML::Value << o.ShowProbes;
            out << YAML::Key << "ShowVolumes" << YAML::Value << o.ShowVolumes;
            out << YAML::Key << "ShowVolumeSamples" << YAML::Value << o.ShowVolumeSamples;
            out << YAML::Key << "ShowCameraProbes" << YAML::Value << o.ShowCameraProbes;
            out << YAML::Key << "ShowTake" << YAML::Value << o.ShowTake;
            out << YAML::Key << "ShowStats" << YAML::Value << o.ShowStats;
            out << YAML::Key << "GizmoSize" << YAML::Value << o.GizmoSize;
            out << YAML::Key << "RPicksScaleTool" << YAML::Value << o.RPicksScaleTool;
            out << YAML::Key << "Grid" << YAML::Value << o.Grid;
            out << YAML::Key << "Outline" << YAML::Value << o.Outline;
            out << YAML::Key << "Stencil" << YAML::Value << o.Stencil;
            out << YAML::Key << "DebugNormals" << YAML::Value << o.DebugNormals;
            out << YAML::Key << "PhysicsView" << YAML::Value << o.PhysicsView;
            out << YAML::Key << "ShowAllAudio" << YAML::Value << o.ShowAllAudio;
            out << YAML::Key << "ShowOcclusionRays" << YAML::Value << o.ShowOcclusionRays;
            out << YAML::Key << "EditorCameraInPlay" << YAML::Value << o.EditorCameraInPlay;
            out << YAML::Key << "GameView" << YAML::Value << o.GameView;
            out << YAML::Key << "Tool" << YAML::Value << int(o.Tool);
            out << YAML::Key << "Orientation" << YAML::Value << int(o.Orientation);
            out << YAML::Key << "Pivot" << YAML::Value << int(o.Pivot);
            out << YAML::Key << "PlanePixelCells" << YAML::Value << o.SnapPlane.PixelCells;
            out << YAML::Key << "PlanePixels" << YAML::Value << o.SnapPlane.Pixels;
            out << YAML::Key << "PlaneGrid" << YAML::Value << o.SnapPlane.Grid;
            out << YAML::Key << "PlaneNeighbours" << YAML::Value << o.SnapPlane.Neighbours;
            out << YAML::Key << "PlaneEnclose" << YAML::Value << o.SnapPlane.Enclose;
            out << YAML::Key << "Snap" << YAML::Value << o.Snap;
            out << YAML::Key << "SnapMove" << YAML::Value << o.SnapMove;
            out << YAML::Key << "SnapRotate" << YAML::Value << o.SnapRotate;
            out << YAML::Key << "SnapScale" << YAML::Value << o.SnapScale;
            out << YAML::EndMap;
        }

        // A camera entry, or nothing when its position or angles cannot be read.
        std::optional<EditorViewCamera> ReadCamera(const YAML::Node& node, bool nested = false)
        {
            if (!node || !node.IsMap())
                return std::nullopt;
            EditorViewCamera camera;
            auto&            c        = camera.Camera;
            const float      unset    = std::numeric_limits<float>::quiet_NaN();
            float            distance = unset, yaw = unset, pitch = unset;
            Read(node, "Distance", distance);
            Read(node, "Yaw", yaw);
            Read(node, "Pitch", pitch);
            if (!ReadVector(node, "Focus", c.Focus) || !std::isfinite(distance) || !std::isfinite(yaw) ||
                !std::isfinite(pitch))
                return std::nullopt;
            c.Distance = distance;
            c.Yaw      = yaw;
            c.Pitch    = pitch;
            ReadFloat(node, "FlySpeed", c.FlySpeed, EditorCamera::MinFlySpeed, EditorCamera::MaxFlySpeed);
            Read(node, "Orthographic", c.Orthographic);
            Read(node, "View", camera.View);
            if (!nested)
                if (auto saved = ReadCamera(node["ReturnCamera"], true))
                {
                    camera.ReturnCamera = saved->Camera;
                    camera.ReturnView   = saved->View;
                    Read(node, "UnlitSprites", camera.UnlitSprites);
                }
            return camera;
        }
    } // namespace

    bool operator==(const EditorViewCamera& a, const EditorViewCamera& b)
    {
        const auto& x = a.Camera;
        const auto& y = b.Camera;
        if (a.ReturnCamera.has_value() != b.ReturnCamera.has_value() || a.UnlitSprites != b.UnlitSprites ||
            (a.ReturnCamera &&
             EditorViewCamera {*a.ReturnCamera, a.ReturnView} != EditorViewCamera {*b.ReturnCamera, b.ReturnView}))
            return false;
        return x.Focus == y.Focus && x.Distance == y.Distance && x.Yaw == y.Yaw && x.Pitch == y.Pitch &&
               x.FlySpeed == y.FlySpeed && x.Orthographic == y.Orthographic && a.View == b.View;
    }

    bool operator==(const ViewportOptions& a, const ViewportOptions& b)
    {
        return a.ShowCameraProbes == b.ShowCameraProbes && a.BentNormalsBuffer == b.BentNormalsBuffer &&
               a.AmbientOcclusionBuffer == b.AmbientOcclusionBuffer && a.ReflectionDebug == b.ReflectionDebug &&
               a.ViewMode == b.ViewMode && a.ShowIcons == b.ShowIcons && a.ShowProbes == b.ShowProbes &&
               a.ShowVolumes == b.ShowVolumes && a.ShowVolumeSamples == b.ShowVolumeSamples &&
               a.ShowTake == b.ShowTake && a.ShowStats == b.ShowStats && a.GizmoSize == b.GizmoSize &&
               a.RPicksScaleTool == b.RPicksScaleTool && a.Grid == b.Grid && a.Outline == b.Outline &&
               a.Stencil == b.Stencil && a.DebugNormals == b.DebugNormals && a.PhysicsView == b.PhysicsView &&
               a.ShowAllAudio == b.ShowAllAudio && a.ShowOcclusionRays == b.ShowOcclusionRays &&
               a.EditorCameraInPlay == b.EditorCameraInPlay && a.GameView == b.GameView && a.Tool == b.Tool &&
               a.Orientation == b.Orientation && a.Pivot == b.Pivot && a.Snap == b.Snap && a.SnapMove == b.SnapMove &&
               a.SnapPlane.PixelCells == b.SnapPlane.PixelCells && a.SnapPlane.Pixels == b.SnapPlane.Pixels &&
               a.SnapPlane.Grid == b.SnapPlane.Grid && a.SnapPlane.Neighbours == b.SnapPlane.Neighbours &&
               a.SnapPlane.Enclose == b.SnapPlane.Enclose && a.SnapRotate == b.SnapRotate && a.SnapScale == b.SnapScale;
    }

    EditorViewStateStore::EditorViewStateStore(std::filesystem::path file) : m_File(std::move(file)) {}

    std::filesystem::path EditorViewStateStore::File() const
    {
        if (!m_File.empty())
            return m_File;
        const auto& root = KansFileSystem::GetProjectRoot();
        return root.empty() ? std::filesystem::path {} : root / "Cache/Editor/ViewState.yaml";
    }

    void EditorViewStateStore::Load()
    {
        m_Options = {};
        m_Cameras.clear();
        m_Recorders.clear();
        m_Dirty = false;
        try
        {
            std::ifstream input(File());
            if (!input)
                return;
            const auto root = YAML::Load(input);
            if (!root.IsMap())
                return;
            // Newer files are read field by field too: what this version knows still applies.
            m_Options = ReadOptions(root["Viewport"]);
            if (auto entries = root["Recorders"]; entries && entries.IsMap())
                for (auto entry : entries)
                {
                    if (!entry.first.IsScalar() || !entry.second.IsMap())
                        continue;
                    auto  node = entry.second;
                    auto& r    = m_Recorders[EditorVisibilityStore::NormalizeKey(entry.first.Scalar())];
                    Read(node, "Name", r.Name);
                    Read(node, "Rate", r.Rate);
                    r.Rate = std::clamp(r.Rate, 1, 240);
                    Read(node, "StartPlay", r.StartPlay);
                    Read(node, "RuntimeSpawns", r.RuntimeSpawns);
                    Read(node, "IncludeSpawned", r.Options.IncludeSpawned);
                    Read(node, "SpawnTransform", r.Options.SpawnTransform);
                    Read(node, "SpawnActive", r.Options.SpawnActive);
                    ReadFloat(node, "Countdown", r.Options.Countdown, 0, 60);
                    ReadFloat(node, "Position", r.Options.Position, 0, 100);
                    ReadFloat(node, "Degrees", r.Options.Degrees, 0, 180);
                    ReadFloat(node, "Percent", r.Options.Percent, 0, 100);
                    ReadFloat(node, "TeleportDistance", r.Options.TeleportDistance, 0, 10000);
                    if (auto sources = node["Sources"]; sources && sources.IsSequence())
                        for (auto item : sources)
                        {
                            uint64_t id = 0;
                            Read(item, "Entity", id);
                            if (!id)
                                continue;
                            auto& source  = r.Sources.emplace_back();
                            source.Target = id;
                            Read(item, "Enabled", source.Enabled);
                            Read(item, "Transform", source.Transform);
                            Read(item, "Active", source.Active);
                            Read(item, "Properties", source.Properties);
                            Read(item, "CustomPath", source.CustomPath);
                        }
                }
            if (const auto cameras = root["Cameras"]; cameras && cameras.IsMap())
                for (const auto& entry : cameras)
                {
                    std::string key;
                    try
                    {
                        key = EditorVisibilityStore::NormalizeKey(entry.first.as<std::string>());
                    }
                    catch (const std::exception&)
                    {
                        continue;
                    }
                    if (auto camera = ReadCamera(entry.second); camera && !key.empty())
                        m_Cameras[key] = std::move(*camera);
                }
        }
        catch (const std::exception&)
        {
            // An unparsable file: the defaults set above stay.
        }
    }

    std::optional<EditorViewCamera> EditorViewStateStore::BindScene(std::string key)
    {
        m_Key = EditorVisibilityStore::NormalizeKey(std::move(key));
        return Camera(m_Key);
    }

    std::optional<EditorViewCamera> EditorViewStateStore::Camera(const std::string& key) const
    {
        const auto found = m_Cameras.find(EditorVisibilityStore::NormalizeKey(key));
        if (found == m_Cameras.end())
            return std::nullopt;
        return found->second;
    }

    void EditorViewStateStore::RenameScene(std::string key)
    {
        key = EditorVisibilityStore::NormalizeKey(std::move(key));
        if (key.empty() || key == m_Key)
            return;
        if (const auto found = m_Cameras.find(m_Key); found != m_Cameras.end())
        {
            m_Cameras[key] = found->second;
            m_Dirty        = true;
        }
        if (auto found = m_Recorders.find(m_Key); found != m_Recorders.end())
        {
            m_Recorders[key] = found->second;
            m_Dirty          = true;
        }
        m_Key = std::move(key);
    }

    TakeSettings EditorViewStateStore::Recorder() const
    {
        auto at = m_Recorders.find(m_Key);
        return at == m_Recorders.end() ? TakeSettings {} : at->second;
    }

    void EditorViewStateStore::Track(const EditorViewCamera& camera,
                                     const ViewportOptions&  options,
                                     bool                    playing,
                                     double                  seconds,
                                     const TakeSettings*     recorder)
    {
        bool changed = false;
        if (recorder && !m_Key.empty() && m_Recorders[m_Key].Fields() != recorder->Fields())
        {
            m_Recorders[m_Key] = *recorder;
            changed            = true;
        }
        if (options != m_Options)
        {
            m_Options = options;
            changed   = true;
        }
        if (!playing && !m_Key.empty())
        {
            const auto found = m_Cameras.find(m_Key);
            if (found == m_Cameras.end() || found->second != camera)
            {
                m_Cameras[m_Key] = camera;
                changed          = true;
            }
        }
        if (changed)
        {
            m_Dirty      = true;
            m_LastChange = seconds;
        }
        else if (m_Dirty && seconds - m_LastChange >= DebounceSeconds && !Save())
            m_LastChange = seconds; // Retried a debounce later, not every frame.
    }

    bool EditorViewStateStore::Flush() { return !m_Dirty || Save(); }

    bool EditorViewStateStore::Save()
    {
        const auto file = File();
        if (file.empty())
            return false;
        try
        {
            YAML::Emitter out;
            out.SetFloatPrecision(9); // Floats read back bit-exact.
            out << YAML::BeginMap << YAML::Key << "Version" << YAML::Value << Version;
            WriteOptions(out, m_Options);
            out << YAML::Key << "Recorders" << YAML::Value << YAML::BeginMap;
            for (const auto& [key, r] : m_Recorders)
            {
                out << YAML::Key << key << YAML::Value << YAML::BeginMap;
                out << YAML::Key << "Name" << YAML::Value << r.Name;
                out << YAML::Key << "Rate" << YAML::Value << r.Rate;
                out << YAML::Key << "StartPlay" << YAML::Value << r.StartPlay;
                out << YAML::Key << "RuntimeSpawns" << YAML::Value << r.RuntimeSpawns;
                out << YAML::Key << "IncludeSpawned" << YAML::Value << r.Options.IncludeSpawned;
                out << YAML::Key << "SpawnTransform" << YAML::Value << r.Options.SpawnTransform;
                out << YAML::Key << "SpawnActive" << YAML::Value << r.Options.SpawnActive;
                out << YAML::Key << "Countdown" << YAML::Value << r.Options.Countdown;
                out << YAML::Key << "Position" << YAML::Value << r.Options.Position;
                out << YAML::Key << "Degrees" << YAML::Value << r.Options.Degrees;
                out << YAML::Key << "Percent" << YAML::Value << r.Options.Percent;
                out << YAML::Key << "TeleportDistance" << YAML::Value << r.Options.TeleportDistance;
                out << YAML::Key << "Sources" << YAML::Value << YAML::BeginSeq;
                for (const auto& source : r.Sources)
                    out << YAML::BeginMap << YAML::Key << "Entity" << YAML::Value << uint64_t(source.Target)
                        << YAML::Key << "Enabled" << YAML::Value << source.Enabled << YAML::Key << "Transform"
                        << YAML::Value << source.Transform << YAML::Key << "Active" << YAML::Value << source.Active
                        << YAML::Key << "Properties" << YAML::Value << source.Properties << YAML::Key << "CustomPath"
                        << YAML::Value << source.CustomPath << YAML::EndMap;
                out << YAML::EndSeq << YAML::EndMap;
            }
            out << YAML::EndMap;
            out << YAML::Key << "Cameras" << YAML::Value << YAML::BeginMap;
            for (const auto& [key, camera] : m_Cameras)
            {
                out << YAML::Key << key << YAML::Value << YAML::BeginMap;
                auto writeCamera = [&](const EditorCamera::State& c, const std::string& name) {
                    Write(out, "Focus", c.Focus);
                    out << YAML::Key << "Distance" << YAML::Value << c.Distance;
                    out << YAML::Key << "Yaw" << YAML::Value << c.Yaw;
                    out << YAML::Key << "Pitch" << YAML::Value << c.Pitch;
                    out << YAML::Key << "FlySpeed" << YAML::Value << c.FlySpeed;
                    out << YAML::Key << "Orthographic" << YAML::Value << c.Orthographic;
                    out << YAML::Key << "View" << YAML::Value << name;
                };
                writeCamera(camera.Camera, camera.View);
                if (camera.ReturnCamera)
                {
                    out << YAML::Key << "ReturnCamera" << YAML::Value << YAML::BeginMap;
                    writeCamera(*camera.ReturnCamera, camera.ReturnView);
                    out << YAML::EndMap << YAML::Key << "UnlitSprites" << YAML::Value << camera.UnlitSprites;
                }
                out << YAML::EndMap;
            }
            out << YAML::EndMap << YAML::EndMap;
            if (!out.good() || !EditorVisibilityStore::WriteFile(file, out.c_str()))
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
