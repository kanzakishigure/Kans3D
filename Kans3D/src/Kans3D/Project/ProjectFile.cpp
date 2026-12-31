#include "ProjectSelection.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Renderer/Camera/PictureYaml.h"
#include "ProjectYaml.h"

namespace Kans
{
    namespace fs = std::filesystem;
    std::optional<AssetError> EnsureProjectIgnoreRules(const fs::path& root)
    {
        const auto      file = root / ".gitignore";
        std::error_code ec;
        const auto      status = fs::symlink_status(file, ec);
        if (status.type() == fs::file_type::not_found)
        {
            const std::string rule    = ".kans-project.lock\n.kans-source-transaction*\n.kans-autosave/\n";
            const auto*       first   = reinterpret_cast<const std::byte*>(rule.data());
            auto              written = WriteProductFile(file, {first, first + rule.size()});
            if (auto* error = std::get_if<AssetError>(&written))
                return *error;
            return {};
        }
        if (ec || !fs::is_regular_file(status))
            return ProjectYaml::Error(AssetErrorCode::IoError, file, ec ? ec.message() : "Expected a regular file");
        std::ifstream input(file, std::ios::binary);
        std::string   line;
        bool          lock = false, journal = false, autosave = false;
        while (std::getline(input, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            lock |= line == ".kans-project.lock" || line == "/.kans-project.lock";
            journal |= line == ".kans-source-transaction*" || line == "/.kans-source-transaction*";
            autosave |= line == ".kans-autosave/" || line == "/.kans-autosave/";
        }
        if (!input.eof() || input.bad())
            return ProjectYaml::Error(AssetErrorCode::IoError, file, "Cannot read ignore rules");
        input.close();
        if (lock && journal && autosave)
            return {};
        std::ofstream output(file, std::ios::app | std::ios::binary);
        output << '\n';
        if (!lock)
            output << ".kans-project.lock\n";
        if (!journal)
            output << ".kans-source-transaction*\n";
        if (!autosave)
            output << ".kans-autosave/\n";
        output.close();
        if (!output)
            return ProjectYaml::Error(AssetErrorCode::IoError, file, "Cannot add the project lock to ignore rules");
        return {};
    }

    namespace
    {
        // Treat Windows separators/drive roots consistently even when reading a project on Linux.
        std::string ProjectPath(std::string text)
        {
            std::replace(text.begin(), text.end(), '\\', '/');
            return text;
        }

        bool RelativePath(const fs::path& path)
        {
            const auto text = ProjectPath(path.generic_u8string());
            if (text.find('\0') != std::string::npos || (!text.empty() && text.front() == '/') ||
                (text.size() >= 2 && text[1] == ':') || path.has_root_path())
                return false;
            for (const auto& component : fs::u8path(text))
                if (component == "..")
                    return false;
            return true;
        }
        std::optional<AssetError> Validate(const fs::path& file, const ProjectFile& project)
        {
            if (!IsValidAudioOcclusion(project.DefaultAudioOcclusion.Resolve()))
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid DefaultAudioOcclusion");
            if (project.MeshLod.ClusterThreshold < 1 || project.MeshLod.ClusterThreshold > 65536)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid cluster threshold");
            if (unsigned(project.MeshLod.ClusterCulling) > 2)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid cluster culling mode");
            if (project.MeshLod.ShadowBias < -3 || project.MeshLod.ShadowBias > 3)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid shadow LOD bias");
            if (!std::isfinite(project.MeshLod.Bias) || std::abs(project.MeshLod.Bias) > 4.f)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid mesh LOD bias");
            if (project.TextureStreaming.PoolMiB > 65536)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid texture pool size");
            if (!project.TextureStreaming.UploadKiB || project.TextureStreaming.UploadKiB > 65536)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid texture upload budget");
            if (!project.GameResolution.x || project.GameResolution.x > 16384)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid game resolution width");
            if (!project.GameResolution.y || project.GameResolution.y > 16384)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid game resolution height");
            if (uint32_t(project.WindowMode) > 2)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid window mode");
            if (project.Name.empty())
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Missing or empty Name");
            for (const auto& [name, enabled] : project.Plugins)
                if (!IsPluginName(name))
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Invalid plugin override " + name);
            if (project.FormatVersion > 1)
                return ProjectYaml::Error(AssetErrorCode::UnsupportedVersion, file, "Unsupported FormatVersion");
            for (const auto& row : project.AlwaysInclude)
            {
                const bool asset = row.Kind == "Asset";
                if (row.Value.empty() ||
                    (asset ? !AssetID::FromString(row.Value).IsValid() :
                             ((row.Kind != "Scene" && row.Kind != "Folder" && row.Kind != "Source") ||
                              !RelativePath(fs::u8path(row.Value)))))
                    return ProjectYaml::Error(
                        AssetErrorCode::InvalidData, file, "Invalid Always include entry " + row.Value);
            }
            if (!RelativePath(project.StartupScene) || !RelativePath(project.AssetDirectory) ||
                !RelativePath(project.CacheDirectory))
                return ProjectYaml::Error(
                    AssetErrorCode::InvalidData, file, "Project paths must be relative without '..' components");
            return std::nullopt;
        }

        // Old Hub IDs can omit the patch. Compare decimal components without converting
        // untrusted strings to integers or treating arbitrary labels as version ranges.
        using Release = std::pair<std::string_view, std::string_view>;
        std::optional<Release> ParseRelease(std::string_view text)
        {
            const auto number = [](std::string_view part) {
                return !part.empty() && (part.size() == 1 || part.front() != '0') &&
                       part.find_first_not_of("0123456789") == part.npos;
            };
            const auto first = text.find('.');
            if (first == text.npos)
                return {};
            const auto second = text.find('.', first + 1);
            Release    parts {text.substr(0, first), text.substr(first + 1, second - first - 1)};
            if (!number(parts.first) || !number(parts.second) ||
                (second != text.npos && !number(text.substr(second + 1))))
                return {};
            return parts;
        }
    } // namespace

    ProjectVersion CompareProjectVersion(const std::string& version, const std::string& engine)
    {
        if (version.empty())
            return ProjectVersion::Legacy;
        const auto saved  = ParseRelease(version);
        const auto target = ParseRelease(engine);
        if (!saved || !target)
            return ProjectVersion::Unordered;
        if (*saved == *target)
            return ProjectVersion::Compatible;
        const bool major = saved->first != target->first;
        const auto a     = major ? saved->first : saved->second;
        const auto b     = major ? target->first : target->second;
        const bool older = a.size() == b.size() ? a < b : a.size() < b.size();
        return older ? ProjectVersion::Older : ProjectVersion::Newer;
    }

    ProjectVersion CompareProjectVersion(const std::string& version)
    {
        return CompareProjectVersion(version, EngineVersion);
    }

    std::optional<AssetError> ProjectVersionProblem(const ProjectFile& project)
    {
        const auto status = CompareProjectVersion(project.SavedEngineVersion);
        if (status == ProjectVersion::Older)
            return AssetError {AssetErrorCode::UnsupportedVersion,
                               "This project uses engine " + project.SavedEngineVersion +
                                   ". Open it in the editor or run KansCLI project upgrade first."};
        if (status == ProjectVersion::Newer)
            return AssetError {AssetErrorCode::UnsupportedVersion,
                               "This project needs engine " + project.SavedEngineVersion + " or later."};
        return std::nullopt;
    }

    std::optional<AssetError>
    UpgradeProject(const fs::path& file, const std::string& expectedVersion, bool keepCopy, fs::path& copy)
    {
        copy.clear();
        try
        {
            const auto root   = fs::absolute(file).parent_path();
            auto       loaded = LoadProjectFile(file);
            if (const auto* error = std::get_if<AssetError>(&loaded))
                return *error;
            const auto& settings = std::get<ProjectFile>(loaded);
            if (settings.SavedEngineVersion != expectedVersion)
                throw std::runtime_error("The project version changed. Check it again.");
            const auto status = CompareProjectVersion(expectedVersion);
            if (status == ProjectVersion::Newer)
                return ProjectVersionProblem(settings);
            if (status == ProjectVersion::Compatible || status == ProjectVersion::Unordered)
                return std::nullopt;
            if (fs::is_symlink(file) || fs::exists(root / ".kans-source-transaction"))
                throw std::runtime_error("Resolve the project link or unfinished source transaction before upgrading.");
            auto lock = ProductStoreLock::Acquire(root / ".kans-project.lock", nullptr, true);
            if (auto* error = std::get_if<AssetError>(&lock))
                return *error;
            // Retain keys from plugins and older editors. Only the version fields change.
            const auto read = [&] {
                std::ifstream input(file, std::ios::binary);
                if (!input)
                    throw std::runtime_error("Cannot read project");
                return std::string(std::istreambuf_iterator<char>(input), {});
            };
            const auto         original = read();
            std::istringstream input(original);
            auto               current = ReadProjectSource(file, input);
            if (const auto* error = std::get_if<AssetError>(&current))
                return *error;
            if (std::get<ProjectFile>(current).SavedEngineVersion != expectedVersion)
                throw std::runtime_error("The project version changed. Check it again.");
            YAML::Node node = YAML::Load(original);
            node.remove("EngineVersion");
            node.remove("EngineBuild");
            node["EngineVersion"] = EngineVersion;
            node["EngineBuild"]   = EngineBuildId();
            YAML::Emitter out;
            out << node;
            if (keepCopy)
            {
                const auto destination =
                    root.parent_path() / fs::u8path(root.filename().u8string() + " - " +
                                                    (expectedVersion.empty() ? "original" : expectedVersion));
                if (!fs::create_directory(destination))
                    throw std::runtime_error("A copy already exists at " + destination.u8string());
                try
                {
                    for (const auto& entry : fs::recursive_directory_iterator(root))
                    {
                        WorkCancellation::Check();
                        const auto relative = entry.path().lexically_relative(root);
                        if (relative == ".kans-project.lock")
                            continue;
                        const auto target = destination / relative;
                        if (entry.is_symlink())
                            fs::copy_symlink(entry.path(), target);
                        else if (entry.is_directory())
                            fs::create_directory(target);
                        else
                            fs::copy_file(entry.path(), target);
                    }
                    WorkCancellation::Check();
                    copy = destination;
                }
                catch (...)
                {
                    fs::remove_all(destination);
                    throw;
                }
            }
            WorkCancellation::Check();
            if (read() != original)
                throw std::runtime_error("The project changed during the upgrade. Check it again.");
            return ProjectYaml::Save(file, out);
        }
        catch (const std::exception& error)
        {
            return ProjectYaml::Error(AssetErrorCode::IoError, file, error.what());
        }
    }

    bool IsValidProjectName(const std::string& name)
    {
        if (name.empty() || name.back() == '.' || name.back() == ' ' ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) {
                return c < 32 || c == 127 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos;
            }))
            return false;
        // Windows also reserves device names with an extension.
        auto stem = name.substr(0, name.find('.'));
        while (!stem.empty() && stem.back() == ' ')
            stem.pop_back();
        for (auto& c : stem)
            if (c >= 'a' && c <= 'z')
                c = char(c - 'a' + 'A');
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
            return false;
        if (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0)
        {
            const auto suffix = stem.substr(3);
            if ((suffix.size() == 1 && suffix[0] >= '1' && suffix[0] <= '9') || suffix == "\xc2\xb9" ||
                suffix == "\xc2\xb2" || suffix == "\xc2\xb3")
                return false;
        }
        return true;
    }

    static std::variant<ProjectFile, AssetError>
    DecodeProject(const fs::path& kproj, std::istream& input, ProjectRead mode, bool recovery = false);

    std::variant<ProjectFile, AssetError> ReadProject(const fs::path& file, ProjectRead mode)
    {
        std::ifstream input(file);
        return DecodeProject(file, input, mode);
    }

    std::variant<ProjectFile, AssetError> LoadCompatibleProject(const fs::path& file)
    {
        auto loaded = ReadProject(file, ProjectRead::Selection);
        if (const auto* project = std::get_if<ProjectFile>(&loaded))
            if (auto problem = ProjectVersionProblem(*project))
                return *problem;
        return loaded;
    }

    std::variant<ProjectFile, AssetError> LoadProjectFile(const fs::path& kproj)
    {
        return ReadProject(kproj, ProjectRead::Full);
    }

    std::variant<ProjectFile, AssetError> ReadProjectSource(const fs::path& kproj, std::istream& input, bool recovery)
    {
        return DecodeProject(kproj, input, ProjectRead::Full, recovery);
    }

    static std::variant<ProjectFile, AssetError>
    DecodeProject(const fs::path& kproj, std::istream& input, ProjectRead mode, bool recovery)
    {
        std::string setting = "Project";
        try
        {
            if (!input)
                return ProjectYaml::Error(AssetErrorCode::IoError, kproj, "Cannot read project file");
            const auto documents = YAML::LoadAll(input);
            if (input.bad())
                return ProjectYaml::Error(AssetErrorCode::IoError, kproj, "Cannot read project file");
            if (documents.size() != 1 || !documents.front().IsMap())
                return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Expected one project YAML mapping");
            const auto node      = documents.front();
            const auto checkKeys = [](const YAML::Node& mapping) {
                std::set<std::string> keys;
                for (const auto& pair : mapping)
                {
                    if (!pair.first.IsScalar())
                        throw std::invalid_argument("Invalid project key");
                    if (!keys.insert(pair.first.Scalar()).second)
                        throw std::invalid_argument("Duplicate setting " + pair.first.Scalar());
                }
            };
            checkKeys(node);
            if (recovery)
            {
                for (const auto& pair : node)
                {
                    setting                = pair.first.Scalar();
                    const YAML::Node value = pair.second;
                    if (value.IsMap())
                        checkKeys(value);
                    else if (value.IsSequence())
                        for (const YAML::Node row : value)
                            if (row.IsMap())
                                checkKeys(row);
                }
            }
            ProjectFile project;
            const auto  field = [&](const char* key) -> const YAML::Node {
                setting = key;
                return node[key];
            };
            // Game.kpak predates the project version field and uses EngineVersion for its numeric ABI.
            const bool package = !IsProjectFileName(kproj) && field("PackageVersion");
            if (const YAML::Node version = field(package ? "EngineRelease" : "EngineVersion"))
            {
                project.SavedEngineVersion = version.as<std::string>();
                project.HasEngineVersion   = true;
            }
            if (const YAML::Node build = field("EngineBuild"))
            {
                project.SavedEngineBuild = build.as<std::string>();
                project.HasEngineBuild   = true;
            }
            if (mode == ProjectRead::Version || (mode == ProjectRead::Selection && ProjectVersionProblem(project)))
                return project;
            project.Name = field("Name").as<std::string>();
            if (mode == ProjectRead::Summary && !project.Name.empty())
                return project;
            if (field("FormatVersion"))
                project.FormatVersion = field("FormatVersion").as<uint32_t>();
            if (project.FormatVersion > 1 && !project.Name.empty())
                return ProjectYaml::Error(AssetErrorCode::UnsupportedVersion, kproj, "Unsupported FormatVersion");
            if (field("ExportKeyId"))
            {
                project.ExportKeyId = field("ExportKeyId").as<std::string>();
                if (project.ExportKeyId.size() != 32 ||
                    project.ExportKeyId.find_first_not_of("0123456789abcdef") != std::string::npos)
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid export key ID");
            }
            if (const YAML::Node rows = field("AlwaysInclude"))
            {
                if (!rows.IsSequence())
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Always include must be a list");
                for (const YAML::Node row : rows)
                {
                    if (!row.IsMap() || row.size() != 1)
                        return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Expected one entry per row");
                    project.AlwaysInclude.push_back(
                        {row.begin()->first.as<std::string>(), row.begin()->second.as<std::string>()});
                }
            }
            if (const YAML::Node styles = field("UIStyles"))
            {
                if (recovery && !styles.IsMap())
                    throw std::invalid_argument("Expected a map of UI styles");
                for (auto entry : styles)
                {
                    const auto widget = entry.first.as<std::string>();
                    if (recovery)
                        setting = "UIStyles." + widget;
                    const auto id = AssetID::FromString(entry.second.as<std::string>());
                    if (id.IsValid())
                        project.UIStyles[widget] = id;
                    else if (recovery)
                        throw std::invalid_argument("Invalid UI style asset ID");
                }
            }
            if (const auto layout = field("AudioBusLayout"))
            {
                if (layout.IsScalar())
                    project.AudioBusLayout = AssetID::FromString(layout.Scalar());
                if (!project.AudioBusLayout.IsValid())
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj,
                                              "AudioBusLayout must be a valid asset ID.");
            }
            if (const auto hrtf = field("AudioHRTF"))
            {
                project.AudioHRTF = AssetID::FromString(hrtf.as<std::string>());
                if (!project.AudioHRTF.IsValid())
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid AudioHRTF asset ID");
            }
            if (const auto spatializer = field("DefaultAudioSpatializer"))
            {
                const auto name = spatializer.as<std::string>();
                if (name != "Panning" && name != "HRTF")
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid DefaultAudioSpatializer");
                project.DefaultAudioSpatializer = name == "HRTF" ? AudioSpatializer::HRTF : AudioSpatializer::Panning;
            }
            if (const auto occlusion = field("DefaultAudioOcclusion"))
                project.DefaultAudioOcclusion = DecodeAudioOcclusion(occlusion);
            if (const auto budget = field("MaxOcclusionRaysPerFrame"))
                project.MaxOcclusionRaysPerFrame = budget.as<uint32_t>();
            if (const auto stale = field("OcclusionStaleFrames"))
                project.OcclusionStaleFrames = stale.as<uint32_t>();
            if (field("StartupScene"))
                project.StartupScene = fs::u8path(ProjectPath(field("StartupScene").as<std::string>()));
            if (field("AssetDirectory"))
                project.AssetDirectory = fs::u8path(ProjectPath(field("AssetDirectory").as<std::string>()));
            if (field("CacheDirectory"))
                project.CacheDirectory = fs::u8path(ProjectPath(field("CacheDirectory").as<std::string>()));
            if (field("Plugins"))
            {
                if (!field("Plugins").IsMap())
                    return ProjectYaml::Error(
                        AssetErrorCode::InvalidData, kproj, "Plugins must be a name to enabled mapping");
                for (const auto& pair : field("Plugins"))
                {
                    const auto name = pair.first.as<std::string>();
                    if (!IsPluginName(name) || !project.Plugins.emplace(name, pair.second.as<bool>()).second)
                        return ProjectYaml::Error(
                            AssetErrorCode::InvalidData, kproj, "Invalid or duplicate plugin override " + name);
                }
            }
            if (const YAML::Node rendering = field("Rendering"))
            {
                if (recovery && !rendering.IsMap())
                    throw std::invalid_argument("Expected rendering settings");
                setting = "Cluster culling";
                if (auto mode = rendering["ClusterCulling"])
                {
                    const auto value = mode.as<std::string>();
                    project.MeshLod.ClusterCulling = ClusterMode(3);
                    for (int i = 0; i < 3; ++i)
                        if (value == ClusterModes[i])
                            project.MeshLod.ClusterCulling = ClusterMode(i);
                }
                setting = "Cluster threshold";
                if (auto threshold = rendering["ClusterThreshold"])
                    project.MeshLod.ClusterThreshold = threshold.as<int>();
                setting = "Shadow map budget";
                if (auto budget = rendering["MaxShadowedSpotLights"])
                {
                    const int count = budget.as<int>();
                    if (recovery && (count < 0 || count > 32))
                        throw std::invalid_argument("Invalid shadow map budget");
                    project.MeshLod.MaxShadowedSpotLights = std::clamp(count, 0, 32);
                }
                setting = "Half rate spot shadows";
                if (auto halfRate = rendering["HalfRateSpotShadows"])
                    project.MeshLod.HalfRateSpotShadows = halfRate.as<bool>();
            }
            if (const YAML::Node picture = field("Picture"))
                project.Picture = DecodePicture(picture, recovery);
            if (const YAML::Node layers = field("SortingLayers"))
            {
                if (recovery && !layers.IsSequence())
                    throw std::invalid_argument("Expected a list of sorting layers");
                auto& settings = project.Sorting;
                settings.Layers.clear();
                for (const YAML::Node entry : layers)
                {
                    setting         = "Sorting layer ID";
                    const auto id   = entry["ID"].as<uint32_t>();
                    setting         = "Sorting layer name";
                    const auto name = entry["Name"].as<std::string>();
                    if (name.empty() || settings.Find(name) || (!id) != (name == "Default") ||
                        std::any_of(settings.Layers.begin(), settings.Layers.end(), [id](const SortingLayer& layer) {
                            return layer.ID == id;
                        }))
                        return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid sorting layer");
                    settings.Layers.push_back({id, name});
                }
                if (!settings.Find("Default"))
                    settings.Layers.insert(settings.Layers.begin(), {0, "Default"});
            }
            if (const YAML::Node plane = field("Plane2D"))
            {
                const auto name = plane.as<std::string>("XY");
                if (recovery && (!plane.IsScalar() || (name != "XY" && name != "XZ")))
                    throw std::invalid_argument("Expected XY or XZ");
                project.Sorting.PlaneXZ = name == "XZ";
            }
            if (const YAML::Node pixels = field("PixelsPerUnit"))
            {
                const float units = recovery ? pixels.as<float>() : pixels.as<float>(100);
                if (units > 0 && std::isfinite(units))
                    project.Sorting.PixelsPerUnit = units;
                else if (recovery)
                    throw std::invalid_argument("Pixels per unit must be positive and finite");
            }
            if (const YAML::Node axis = field("SortingAxis"))
            {
                if (recovery && (!axis.IsSequence() || axis.size() != 4))
                    throw std::invalid_argument("Expected sorting mode and three axis values");
                setting              = "Sorting mode";
                project.Sorting.Mode = SortingMode(axis[0].as<int>());
                if (recovery && unsigned(project.Sorting.Mode) > unsigned(SortingMode::Axis))
                    throw std::invalid_argument("Invalid sorting mode");
                setting = "Sorting axis";
                for (int i = 0; i < 3; ++i)
                    project.Sorting.Axis[i] = axis[i + 1].as<float>();
                if (recovery &&
                    (glm::any(glm::isnan(project.Sorting.Axis)) || glm::any(glm::isinf(project.Sorting.Axis))))
                    throw std::invalid_argument("Invalid sorting axis");
            }
            if (const YAML::Node layers = field("RenderLayers"))
            {
                if (recovery && !layers.IsSequence())
                    throw std::invalid_argument("Expected a list of render layers");
                uint32_t seen  = 0;
                unsigned index = 0;
                for (const YAML::Node entry : layers)
                {
                    setting       = "RenderLayers.Slot";
                    unsigned slot = entry["Slot"].as<unsigned>();
                    if (slot >= 32)
                        throw std::invalid_argument("Slot must be between 0 and 31");
                    if (seen & (1u << slot))
                        throw std::invalid_argument("Duplicate render layer Slot " + std::to_string(slot));
                    setting   = "RenderLayers.Name";
                    auto name = entry["Name"].as<std::string>();
                    if ((!slot && name != "Default") || (slot && project.RenderLayers.Find(name)))
                        throw std::invalid_argument("Invalid render layer name for slot " + std::to_string(slot));
                    seen |= 1u << slot;
                    project.RenderLayers.Order[index++] = slot;
                    project.RenderLayers.Names[slot]    = name;
                }
                for (unsigned i = 0; i < 32; ++i)
                    if (!(seen & (1u << i)))
                        project.RenderLayers.Order[index++] = i;
            }
            if (field("MeshLodBias"))
                project.MeshLod.Bias = field("MeshLodBias").as<float>();
            if (field("ShadowLodBias"))
                project.MeshLod.ShadowBias = field("ShadowLodBias").as<int>();
            if (field("TexturePoolMiB"))
                project.TextureStreaming.PoolMiB = field("TexturePoolMiB").as<uint32_t>();
            if (field("TextureUploadKiB"))
                project.TextureStreaming.UploadKiB = field("TextureUploadKiB").as<uint32_t>();
            if (const YAML::Node background = field("RunInBackground"))
                project.RunInBackground = background.as<bool>();
            if (const auto resolution = field("GameResolution"))
            {
                if (!resolution.IsSequence() || resolution.size() != 2)
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "GameResolution must be [width, height]");
                setting                  = "Game resolution width";
                project.GameResolution.x = resolution[0].as<uint32_t>();
                setting                  = "Game resolution height";
                project.GameResolution.y = resolution[1].as<uint32_t>();
            }
            if (const auto mode = field("WindowMode"))
            {
                const auto name  = mode.as<std::string>();
                const auto found = std::find(std::begin(GameWindowModeNames), std::end(GameWindowModeNames), name);
                if (found == std::end(GameWindowModeNames))
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid WindowMode");
                project.WindowMode = GameWindowMode(found - std::begin(GameWindowModeNames));
            }
            if (const YAML::Node physics = field("Physics2D"))
            {
                auto& p = project.Physics2D;
                setting = "2D XZ plane";
                p.XZ    = recovery && physics["XZ"] ? physics["XZ"].as<bool>() : physics["XZ"].as<bool>(false);
                setting = "2D gravity";
                if (recovery && (!physics["Gravity"].IsSequence() || physics["Gravity"].size() != 2))
                    throw std::invalid_argument("Expected two values for 2D gravity");
                p.Gravity = {physics["Gravity"][0].as<float>(), physics["Gravity"][1].as<float>()};
                setting           = "2D collision layers";
                p.CollisionMatrix = physics["Layers"].as<std::array<uint32_t, 32>>();
                if (!std::isfinite(p.Gravity.x) || !std::isfinite(p.Gravity.y))
                    return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, "Invalid 2D gravity");
            }
            if (const YAML::Node settings = field("PhysicsSettings"))
            {
                if (recovery && !settings.IsMap())
                    throw std::invalid_argument("Expected physics settings");
                PhysicsYaml::Decode(settings, project.Physics);
            }
            if (auto error = Validate(kproj, project))
                return *error;
            return project;
        }
        catch (const YAML::BadFile& e)
        {
            return ProjectYaml::Error(AssetErrorCode::IoError, kproj, e.what());
        }
        catch (const std::exception& e)
        {
            return ProjectYaml::Error(
                AssetErrorCode::InvalidData, kproj, recovery ? setting + ": " + e.what() : e.what());
        }
    }

    bool IsProjectFileName(const fs::path& path)
    {
        auto extension = path.extension().u8string();
        for (auto& c : extension)
            if (c >= 'A' && c <= 'Z')
                c = char(c - 'A' + 'a');
        return extension == ".kproj";
    }

    static void EncodeProject(YAML::Emitter& out, const ProjectFile& project, TemplateVersion version)
    {
        out.SetFloatPrecision(std::numeric_limits<float>::max_digits10);
        out.SetDoublePrecision(std::numeric_limits<double>::max_digits10);
        out << YAML::BeginMap << YAML::Key << "PhysicsSettings" << YAML::Value << PhysicsYaml::Encode(project.Physics)
            << YAML::Key << "Name" << YAML::Value << project.Name << YAML::Key << "FormatVersion" << YAML::Value
            << project.FormatVersion;
        const auto& saved    = project.SavedEngineVersion;
        const bool  labelled = (project.HasEngineVersion || !saved.empty()) &&
                              (!ParseRelease(saved) || saved.find('.') == saved.rfind('.'));
        if (version == TemplateVersion::Preserve || labelled)
        {
            if (project.HasEngineVersion || !saved.empty())
                out << YAML::Key << "EngineVersion" << YAML::Value << saved;
            if (project.HasEngineBuild || !project.SavedEngineBuild.empty())
                out << YAML::Key << "EngineBuild" << YAML::Value << project.SavedEngineBuild;
        }
        else
            out << YAML::Key << "EngineVersion" << YAML::Value << EngineVersion << YAML::Key << "EngineBuild"
                << YAML::Value << EngineBuildId();
        out << YAML::Key << "StartupScene" << YAML::Value << project.StartupScene.generic_u8string() << YAML::Key
            << "AssetDirectory" << YAML::Value << project.AssetDirectory.generic_u8string() << YAML::Key
            << "CacheDirectory" << YAML::Value << project.CacheDirectory.generic_u8string();
        if (!project.ExportKeyId.empty())
            out << YAML::Key << "ExportKeyId" << YAML::Value << project.ExportKeyId;
        if (!project.AlwaysInclude.empty())
        {
            out << YAML::Key << "AlwaysInclude" << YAML::Value << YAML::BeginSeq;
            for (const auto& row : project.AlwaysInclude)
                out << YAML::BeginMap << YAML::Key << row.Kind << YAML::Value << row.Value << YAML::EndMap;
            out << YAML::EndSeq;
        }
        if (project.MeshLod.ClusterCulling != ClusterMode::Auto || project.MeshLod.ClusterThreshold != 4 ||
            project.MeshLod.MaxShadowedSpotLights != 8 || project.MeshLod.HalfRateSpotShadows)
            out << YAML::Key << "Rendering" << YAML::Value << YAML::BeginMap
                << YAML::Key << "ClusterCulling" << YAML::Value << ClusterModes[int(project.MeshLod.ClusterCulling)]
                << YAML::Key << "ClusterThreshold" << YAML::Value << project.MeshLod.ClusterThreshold
                << YAML::Key << "MaxShadowedSpotLights" << YAML::Value << std::clamp(project.MeshLod.MaxShadowedSpotLights, 0, 32)
                << YAML::Key << "HalfRateSpotShadows" << YAML::Value << project.MeshLod.HalfRateSpotShadows << YAML::EndMap;
        if (project.Picture != PictureSettings {})
            out << YAML::Key << "Picture" << YAML::Value << EncodePicture(project.Picture);
        if (project.Sorting.Layers.size() > 1)
        {
            out << YAML::Key << "SortingLayers" << YAML::Value << YAML::BeginSeq;
            for (const auto& layer : project.Sorting.Layers)
                out << YAML::BeginMap << YAML::Key << "ID" << YAML::Value << layer.ID << YAML::Key << "Name"
                    << YAML::Value << layer.Name << YAML::EndMap;
            out << YAML::EndSeq;
        }
        if (!(project.Physics2D == PhysicsSettings2D{}))
        {
            const auto& p = project.Physics2D;
            YAML::Node physics;
            physics["XZ"] = p.XZ;
            physics["Gravity"] = std::array<float, 2>{p.Gravity.x, p.Gravity.y};
            physics["Layers"] = p.CollisionMatrix;
            out << YAML::Key << "Physics2D" << YAML::Value << physics;
        }
        if (project.Sorting.PlaneXZ)
            out << YAML::Key << "Plane2D" << YAML::Value << "XZ";
        if (project.Sorting.PixelsPerUnit != 100)
            out << YAML::Key << "PixelsPerUnit" << YAML::Value << project.Sorting.PixelsPerUnit;
        if (project.Sorting.Mode != SortingMode::Distance || project.Sorting.Axis != glm::vec3(0, 1, 0))
            out << YAML::Key << "SortingAxis" << YAML::Value << YAML::Flow << YAML::BeginSeq
                << int(project.Sorting.Mode) << project.Sorting.Axis.x << project.Sorting.Axis.y
                << project.Sorting.Axis.z << YAML::EndSeq;
        if (project.RenderLayers.Known() != 1 || project.RenderLayers.Order != RenderLayerSettings {}.Order)
        {
            out << YAML::Key << "RenderLayers" << YAML::Value << YAML::BeginSeq;
            // Unnamed slots also occupy editable positions in the display order.
            for (unsigned slot : project.RenderLayers.Order)
                out << YAML::BeginMap << YAML::Key << "Slot" << YAML::Value << slot << YAML::Key << "Name"
                    << YAML::Value << project.RenderLayers.Names[slot] << YAML::EndMap;
            out << YAML::EndSeq;
        }
        if (project.MeshLod.Bias != 0.f)
            out << YAML::Key << "MeshLodBias" << YAML::Value << project.MeshLod.Bias;
        if (project.MeshLod.ShadowBias != 1)
            out << YAML::Key << "ShadowLodBias" << YAML::Value << project.MeshLod.ShadowBias;
        if (project.TextureStreaming.PoolMiB)
            out << YAML::Key << "TexturePoolMiB" << YAML::Value << project.TextureStreaming.PoolMiB;
        if (project.TextureStreaming.UploadKiB != TextureStreamingSettings {}.UploadKiB)
            out << YAML::Key << "TextureUploadKiB" << YAML::Value << project.TextureStreaming.UploadKiB;
        if (project.GameResolution != ProjectFile {}.GameResolution)
            out << YAML::Key << "GameResolution" << YAML::Value << YAML::Flow << YAML::BeginSeq
                << project.GameResolution.x << project.GameResolution.y << YAML::EndSeq;
        if (!project.RunInBackground)
            out << YAML::Key << "RunInBackground" << YAML::Value << false;
        if (project.WindowMode != GameWindowMode::Windowed)
            out << YAML::Key << "WindowMode" << YAML::Value << GameWindowModeNames[size_t(project.WindowMode)];
        if (!project.UIStyles.empty())
        {
            out << YAML::Key << "UIStyles" << YAML::Value << YAML::BeginMap;
            for (const auto& [type, id] : project.UIStyles)
                if (id.IsValid())
                    out << YAML::Key << type << YAML::Value << id.ToString();
            out << YAML::EndMap;
        }
        if (project.AudioBusLayout.IsValid())
            out << YAML::Key << "AudioBusLayout" << YAML::Value << project.AudioBusLayout.ToString();
        if (project.AudioHRTF.IsValid())
            out << YAML::Key << "AudioHRTF" << YAML::Value << project.AudioHRTF.ToString();
        if (project.DefaultAudioSpatializer == AudioSpatializer::HRTF)
            out << YAML::Key << "DefaultAudioSpatializer" << YAML::Value << "HRTF";
        if (project.DefaultAudioOcclusion != AudioOcclusionOverrides {})
            out << YAML::Key << "DefaultAudioOcclusion" << YAML::Value
                << EncodeAudioOcclusion(project.DefaultAudioOcclusion);
        if (project.MaxOcclusionRaysPerFrame != DefaultMaxOcclusionRaysPerFrame)
            out << YAML::Key << "MaxOcclusionRaysPerFrame" << YAML::Value << project.MaxOcclusionRaysPerFrame;
        if (project.OcclusionStaleFrames != DefaultOcclusionStaleFrames)
            out << YAML::Key << "OcclusionStaleFrames" << YAML::Value << project.OcclusionStaleFrames;
        if (!project.Plugins.empty())
        {
            out << YAML::Key << "Plugins" << YAML::Value << YAML::BeginMap;
            for (const auto& [name, enabled] : project.Plugins)
                out << YAML::Key << name << YAML::Value << enabled;
            out << YAML::EndMap;
        }
        out << YAML::EndMap;
    }

    std::string ProjectSourceText(const ProjectFile& project, TemplateVersion version)
    {
        YAML::Emitter out;
        EncodeProject(out, project, version);
        if (!out.good())
            throw std::runtime_error(out.GetLastError());
        return out.c_str();
    }

    std::optional<AssetError>
    SaveProjectFile(const fs::path& kproj, const ProjectFile& project, ProjectFileMode mode, TemplateVersion version)
    {
        if (auto error = Validate(kproj, project))
            return error;
        if (version == TemplateVersion::CurrentEngine)
            if (auto error = ProjectVersionProblem(project))
                return error;
        std::error_code ec;
        if (mode == ProjectFileMode::Save && fs::is_regular_file(kproj, ec))
        {
            const auto existing = LoadProjectFile(kproj);
            if (const auto* error = std::get_if<AssetError>(&existing))
                return *error;
            if (version == TemplateVersion::CurrentEngine)
                if (auto error = ProjectVersionProblem(std::get<ProjectFile>(existing)))
                    return error;
        }
        try
        {
            PhysicsYaml::Encode(project.Physics);
        }
        catch (const std::exception& e)
        {
            return ProjectYaml::Error(AssetErrorCode::InvalidData, kproj, e.what());
        }
        YAML::Emitter out;
        EncodeProject(out, project, version);
        if (mode == ProjectFileMode::Create)
            if (auto error = EnsureProjectIgnoreRules(kproj.parent_path()))
                return error;
        return ProjectYaml::Save(kproj, out, mode == ProjectFileMode::Create);
    }

    std::variant<fs::path, AssetError> FindProjectFile(const fs::path& directory)
    {
        try
        {
            fs::path found;
            for (const auto& entry : fs::directory_iterator(directory))
                if (IsProjectFileName(entry.path()) && entry.is_regular_file())
                {
                    if (!found.empty())
                        return ProjectYaml::Error(AssetErrorCode::InvalidData, directory, "Multiple .kproj files");
                    found = entry.path();
                }
            if (found.empty())
                return ProjectYaml::Error(AssetErrorCode::NotFound, directory, "No .kproj file");
            return found;
        }
        catch (const fs::filesystem_error& e)
        {
            return ProjectYaml::Error(AssetErrorCode::IoError, directory, e.what());
        }
    }

    std::optional<AssetError> ProjectAncestorProblem(const fs::path& root)
    {
        std::error_code error;
        const auto      resolved = fs::weakly_canonical(root, error);
        if (error)
            return ProjectYaml::Error(AssetErrorCode::IoError, root, error.message());
        for (auto parent = resolved.parent_path(); !parent.empty(); parent = parent.parent_path())
        {
            if (fs::is_directory(parent, error))
            {
                const auto  found   = FindProjectFile(parent);
                const auto* failure = std::get_if<AssetError>(&found);
                if (!failure || failure->Code == AssetErrorCode::InvalidData)
                    return ProjectYaml::Error(AssetErrorCode::InvalidArgument,
                                              root,
                                              "This folder is inside the project at " + parent.generic_u8string());
            }
            if (parent == parent.parent_path())
                break;
        }
        return std::nullopt;
    }

    ProjectConfig MakeProjectConfig(const fs::path& root, const ProjectFile& project)
    {
        ProjectConfig config;
        for (const auto& row : project.AlwaysInclude)
            if (row.Kind == "Folder")
                config.ScriptFolders.push_back(fs::absolute(root / fs::u8path(row.Value)).lexically_normal());
        config.Plugins        = project.Plugins;
        config.UIStyles = project.UIStyles;
        config.AudioBusLayout = project.AudioBusLayout;
        config.AudioHRTF               = project.AudioHRTF;
        config.DefaultAudioSpatializer = project.DefaultAudioSpatializer;
        config.DefaultAudioOcclusion    = project.DefaultAudioOcclusion;
        config.MaxOcclusionRaysPerFrame = project.MaxOcclusionRaysPerFrame;
        config.OcclusionStaleFrames     = project.OcclusionStaleFrames;
        config.Physics        = project.Physics;
        config.Physics2D      = project.Physics2D;
        config.MeshLod                  = project.MeshLod;
        config.RenderLayers             = project.RenderLayers;
        config.Picture                  = project.Picture;
        config.Sorting                  = project.Sorting;
        config.TextureStreaming         = project.TextureStreaming;
        config.Name           = project.Name;
        config.RootDirectory  = fs::absolute(root).lexically_normal();
        config.AssetDirectory = project.AssetDirectory;
        config.CacheDirectory = project.CacheDirectory;
        return config;
    }

    std::variant<fs::path, AssetError> CreateProjectFromTemplate(const fs::path&    templateDir,
                                                                 const fs::path&    parentDir,
                                                                 const std::string& name,
                                                                 TemplateVersion    version)
    {
        const auto target = parentDir / fs::u8path(name);
        if (!IsValidProjectName(name))
            return ProjectYaml::Error(AssetErrorCode::InvalidArgument, target, "Invalid project name");
        bool created = false;
        try
        {
            auto found = FindProjectFile(templateDir);
            if (auto* error = std::get_if<AssetError>(&found))
                return *error;
            const auto original = std::get<fs::path>(found);
            auto       loaded   = LoadProjectFile(original);
            if (auto* error = std::get_if<AssetError>(&loaded))
                return *error;
            auto       project         = std::get<ProjectFile>(loaded);
            if (version == TemplateVersion::CurrentEngine)
                if (auto error = ProjectVersionProblem(project))
                    return *error;
            const auto sourceRoot      = fs::canonical(templateDir);
            const auto destinationRoot = fs::weakly_canonical(fs::absolute(target));
            if (auto error = ProjectAncestorProblem(destinationRoot))
                return *error;
            // Copying a template into itself would recursively copy the new destination forever.
            auto relative = destinationRoot.lexically_relative(sourceRoot);
            if (!relative.empty() && *relative.begin() != "..")
                return ProjectYaml::Error(AssetErrorCode::InvalidArgument, target, "Target is inside the template");
            if (fs::exists(target) && (!fs::is_directory(target) || fs::is_symlink(target) || !fs::is_empty(target)))
                return ProjectYaml::Error(
                    AssetErrorCode::InvalidArgument, target, "Target already exists and is not empty");
            if (!fs::exists(target))
            {
                // Do not claim ownership if another caller won the race to create this directory.
                created = fs::create_directory(target);
                if (!created)
                    return ProjectYaml::Error(AssetErrorCode::IoError, target, "Could not create target directory");
            }
            auto cache = project.CacheDirectory.lexically_normal();
            if (cache.filename().empty())
                cache = cache.parent_path();
            for (fs::recursive_directory_iterator it(sourceRoot), end; it != end; ++it)
            {
                const auto local = it->path().lexically_relative(sourceRoot);
                if (local == ".kans-project.lock")
                    continue;
                if (it->is_directory() && (local == cache || local == ".kans-autosave" || local == "Scripts/bin" || local == "Scripts/obj"))
                {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->is_symlink())
                    fs::copy_symlink(it->path(), target / local);
                else if (it->is_directory())
                    fs::create_directory(target / local);
                else
                    fs::copy_file(it->path(), target / local);
            }
            const auto renamed = target / fs::u8path(name + ".kproj");
            const auto copied  = target / original.filename();
            if (copied != renamed)
                fs::rename(copied, renamed);
            project.Name = name;
            project.ExportKeyId.clear();
            auto error   = EnsureProjectIgnoreRules(target);
            if (!error)
                error = SaveProjectFile(renamed, project, ProjectFileMode::Save, version);
            if (error)
            {
                if (created)
                {
                    std::error_code ec;
                    fs::remove_all(target, ec);
                }
                return *error;
            }
            return renamed;
        }
        catch (const fs::filesystem_error& e)
        {
            if (created)
            {
                std::error_code ec;
                fs::remove_all(target, ec);
            }
            return ProjectYaml::Error(AssetErrorCode::IoError, target, e.what());
        }
    }
} // namespace Kans
