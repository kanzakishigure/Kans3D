#include "kspch.h"
#include "Project.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/UI/UIAsset.h"
#include <fstream>
#include <future>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/AssetScanner.h"
#include "Kans3D/Asset/Importer/Build/ImportWorkers.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/SourceAssetDatabaseSerializer.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/UI/Import/UIImporter.h"
#include "ExportCache.h"
#include "ProjectFile.h"
#include "SourceTransaction.h"

namespace Kans
{
    namespace
    {
        namespace fs = std::filesystem;

        fs::path Sidecar(const fs::path& file)
        {
            auto sidecar = file;
            sidecar += ".kmeta";
            return sidecar;
        }

        bool Exists(const fs::path& path)
        {
            std::error_code error;
            return fs::symlink_status(path, error).type() != fs::file_type::not_found;
        }

        // Both the project and the product store must be locked before reclaiming work.
        void CleanImportStages(const fs::path& work, std::vector<AssetError>& warnings)
        {
            std::error_code error;
            const auto      status = fs::symlink_status(work, error);
            if (status.type() == fs::file_type::not_found)
                return;
            if (fs::is_directory(status))
                for (fs::directory_iterator it(work, error), end; !error && it != end; it.increment(error))
                {
                    const auto name = it->path().filename().u8string();
                    if (name.size() != 22 || name.rfind("stage-", 0) != 0)
                        continue;
                    const auto id = SourceAssetID::FromString(name.substr(6));
                    if (!id.IsValid() || id.ToString() != name.substr(6))
                        continue;
                    std::error_code cleanup;
                    if (fs::is_directory(it->symlink_status(cleanup)))
                        fs::remove_all(it->path(), cleanup);
                    if (cleanup)
                        warnings.emplace_back(AssetErrorCode::IoError,
                                              it->path().u8string() + ": " + cleanup.message());
                }
            if (error)
                warnings.emplace_back(AssetErrorCode::IoError, work.u8string() + ": " + error.message());
        }

        // The Product a source is referenced by when another source names its file.
        AssetID PrimaryProduct(SourceAssetID source, const LocalIDMap& ids)
        {
            for (const auto& [key, local] : ids)
                if (key.size() > 5 && key.compare(key.size() - 5, 5, ":root") == 0)
                    return {source, local};
            return {};
        }
    } // namespace

    struct Project::BuildSession
    {
        BuildSession(const ImporterRegistry& importers, const AssetBuildOptions& options) :
            Importers(importers), Options(options)
        {}

        const ImporterRegistry&                   Importers;
        DigestUpdates                             UpdatedFiles;
        SourcePublications*                       Pictures = nullptr;
        std::set<SourceAssetID>                   Selected;
        AssetBuildOptions                         Options;
        std::map<SourceAssetID, AssetBuildResult> Done;
        std::set<SourceAssetID>                   Active;
        std::vector<AssetBuildResult>             Order;
        std::vector<SourceAssetID>                Stack, BuildOrder;
        std::map<SourceAssetID, AssetError>       Failed;
        std::set<SourceAssetID>                   Tracked, Completed;
        // Published reverse graph for dependent propagation and batch builds.
        std::map<SourceAssetID, std::vector<SourceAssetID>> Dependents;
        // Descendant -> failed ancestor; never rebuild against its stale Product.
        std::map<SourceAssetID, SourceAssetID> Blocked;

        struct Prepared
        {
            AssetBuildInputs Inputs;
            ImportInputs     Found;
        };
        using Discovery = std::variant<Prepared, AssetError>;
        std::map<SourceAssetID, Discovery> Pending;
        struct Picture
        {
            SourcePublications                         Publications;
            DigestUpdates                              Updates;
            std::variant<AssetBuildResult, AssetError> Result;
        };
        std::map<SourceAssetID, Picture> ReadyPictures;

        std::optional<ImportInputs> CachedModel(Project& project, AssetBuildInputs inputs) const
        {
            const auto id     = inputs.Source.sourceAssetID;
            const auto source = project.m_ProductStore->FindSource(id);
            if (!source)
                return {};
            const auto target = source->Targets.find(Options.Target);
            if (target == source->Targets.end())
                return {};
            const auto& build = target->second;
            if (Options.TrackInput && !build.Bindings)
                return {};
            auto path = [&](SourceAssetID input) {
                const auto metadata = project.m_SourceAssetDatabase.FindByID(input);
                return metadata.Exists ? project.SourceFile(metadata) : fs::path {};
            };
            const auto registry     = project.m_ProductStore->Snapshot();
            inputs.PreviousLocalIDs = inputs.Source.LocalIDs;
            inputs.PreviousLocalIDs.insert(source->LocalIDs.begin(), source->LocalIDs.end());
            auto& digests = Options.TrackInput ? ExportCache::For(project).Digests : project.m_Digests;
            if (!CurrentModelBuild(inputs, build, path, Options, *registry, digests))
                return {};
            ImportInputs found;
            for (auto product : build.ProductInputs)
                if (registry->Find(product, Options.Target)->Metadata.Type == AssetType::Material)
                    found.OptionalProducts.emplace(product, AssetType::Material);

            // Replay discovery through the normal graph so texture edits, failures and
            // settings suggestions still reach the producer before the final build check.
            for (const auto& entry : inputs.SourceInputs)
                found.SourceFiles.push_back(entry.first);
            for (const auto& [file, product] : inputs.ProductsBySource)
            {
                found.ProductSources.push_back(file);
                found.OptionalProductSources.insert(file);
                if (!build.Bindings)
                    continue;
                const auto relative = file.lexically_relative(inputs.SourceFile.parent_path()).generic_u8string();
                const auto hint     = build.Bindings->TextureSettings.find(relative);
                if (hint != build.Bindings->TextureSettings.end())
                    found.ProductSourceSettings.emplace(file, hint->second);
            }
            return found;
        }

        Discovery Discover(Project& project, SourceAssetID id, const SourceAssetMetadata* edited = nullptr) const
        {
            auto metadata = edited ? *edited : project.m_SourceAssetDatabase.FindByID(id);
            if (auto failure = project.m_ScanFailures.find(metadata.Path.ToString());
                failure != project.m_ScanFailures.end())
                return failure->second;
            if (!metadata.IsValid() || !metadata.Exists)
                return AssetError {AssetErrorCode::NotFound,
                                   "Source " + (metadata.IsValid() ? metadata.Path.ToString() + " " : std::string()) +
                                       id.ToString() + " is unknown or Missing"};
            const auto file     = project.SourceFile(metadata);
            if (Options.TrackInput)
                Options.TrackInput(file);
            auto       selected = Importers.Resolve(file, metadata.Import.Importer);
            if (auto* error = std::get_if<AssetError>(&selected))
                return AssetError {error->Code, metadata.Path.ToString() + ": " + error->Message};

            AssetBuildInputs inputs;
            inputs.Source             = metadata;
            inputs.SourceFile         = file;
            inputs.AssetRoot          = project.m_Config.AssetDirectory;
            inputs.ShaderIncludeRoots = project.m_ShaderRoots;
            for (const auto& [prefix, directory] : project.m_ContentMounts)
                if (metadata.Path.ToString().rfind(prefix + "/", 0) == 0)
                    inputs.AssetRoot = directory;
            inputs.Importer = std::get<RegisteredImporter>(std::move(selected));
            if (inputs.Importer.Name == "ModelImporter" && !Options.Force)
                if (auto cached = CachedModel(project, inputs))
                    return Prepared {std::move(inputs), std::move(*cached)};
            ImportContext discovery;
            discovery.SourceID           = id;
            discovery.SourceFile         = file;
            discovery.AssetRoot          = inputs.AssetRoot;
            discovery.ShaderIncludeRoots = project.m_ShaderRoots;
            discovery.Target             = Options.Target;
            discovery.Settings           = metadata.Import.Settings;
            const auto* ui               = dynamic_cast<const UIImporter*>(inputs.Importer.Importer.get());
            // Resolve product edges again even when the importer has no new source text to parse.
            auto* cache =
                Options.TrackInput && inputs.Importer.Name != "ModelImporter" ? &ExportCache::For(project) : nullptr;
            // A newly created companion has no prior digest to invalidate an empty discovery.
            if (inputs.Importer.Name == "TextureImporter" && discovery.Settings.count("sprites"))
                cache = nullptr;
            const auto& importer   = *inputs.Importer.Importer;
            auto        nestedPath = [&](SourceAssetID source) {
                auto child = project.m_SourceAssetDatabase.FindByID(source);
                return child.IsValid() && child.Exists ? project.SourceFile(child) : fs::path {};
            };
            auto current = [&](const ExportCache::Discovery& old) {
                if (old.ID != id || old.Importer != inputs.Importer.Name || old.Settings != discovery.Settings ||
                    old.Version != importer.GetVersion() || old.Environment != importer.GetEnvironmentFingerprint() ||
                    old.Root != discovery.AssetRoot || old.ShaderRoots != discovery.ShaderIncludeRoots ||
                    old.Digest != cache->Digests.Describe(file).Digest)
                    return false;
                for (const auto& [child, path] : old.Nested)
                    if (nestedPath(child) != path)
                        return false;
                for (const auto& [path, digest] : old.Files)
                {
                    auto result = cache->Digests.Digest(path);
                    auto value  = std::get_if<std::string>(&result);
                    if (!value || *value != digest)
                        return false;
                    Options.TrackInput(path);
                }
                return true;
            };
            if (cache)
            {
                auto it = cache->Discoveries.find(file);
                if (it != cache->Discoveries.end() && current(it->second))
                    return Prepared {std::move(inputs), it->second.Inputs};
            }
            std::map<SourceAssetID, fs::path> nested;
            auto                              resolve = [&](SourceAssetID source) {
                auto path = nestedPath(source);
                if (Options.TrackInput && !path.empty())
                {
                    Options.TrackInput(path);
                    nested[source] = path;
                }
                return path;
            };
            auto discovered = ui ? ui->DiscoverInputs(discovery, resolve) : importer.DiscoverInputs(discovery);
            if (auto* error = std::get_if<AssetError>(&discovered))
                return AssetError {error->Code, metadata.Path.ToString() + ": " + error->Message};
            auto found = std::get<ImportInputs>(std::move(discovered));
            if (cache && found.ProductSources.empty() && found.Warnings.empty())
            {
                ExportCache::Discovery entry {id,
                                              cache->Digests.Describe(file).Digest,
                                              inputs.Importer.Name,
                                              importer.GetEnvironmentFingerprint(),
                                              importer.GetVersion(),
                                              discovery.Settings,
                                              found,
                                              std::move(nested),
                                              {},
                                              discovery.ShaderIncludeRoots,
                                              discovery.AssetRoot};
                for (const auto& [child, path] : entry.Nested)
                    entry.Files[path] = cache->Digests.Describe(path).Digest;
                for (const auto& path : found.SourceFiles)
                {
                    if (std::holds_alternative<AssetError>(project.FindSourceByFile(path)))
                        return Prepared {std::move(inputs), std::move(found)};
                    Options.TrackInput(path);
                    entry.Files[path] = cache->Digests.Describe(path).Digest;
                }
                for (const auto& [path, source] : found.BuiltinSourceFiles)
                {
                    Options.TrackInput(path);
                    entry.Files[path] = cache->Digests.Describe(path).Digest;
                }
                cache->Discoveries.insert_or_assign(file, std::move(entry));
            }
            return Prepared {std::move(inputs), std::move(found)};
        }

        // A later consumer can suggest import settings for an earlier root. Discover
        // the graph before publishing any source and reuse the results in BuildSource.
        void Prepare(Project& project, const std::set<SourceAssetID>& roots)
        {
            std::vector<SourceAssetID> queue(roots.begin(), roots.end());
            for (size_t index = 0; index < queue.size(); ++index)
            {
                if (Options.CancelRequested && Options.CancelRequested())
                    return;
                const auto id = queue[index];
                // Deferred batch roots already have discovery data. Walk their edges once to
                // apply texture usage hints to companions outside the selection.
                if (Done.count(id) || (index >= roots.size() && Pending.count(id)))
                    continue;
                try
                {
                    if (!Pending.count(id))
                        Pending.emplace(id, Discover(project, id));
                }
                catch (const std::exception& error)
                {
                    Pending.emplace(id, AssetError {AssetErrorCode::IoError, error.what()});
                }
                auto* prepared = std::get_if<Prepared>(&Pending.at(id));
                if (!prepared)
                    continue;
                const auto& found = prepared->Found;
                for (const auto& input : found.ProductSources)
                {
                    auto resolved = project.FindSourceByFile(input);
                    if (auto* source = std::get_if<SourceAssetID>(&resolved))
                    {
                        const auto producer = *source;
                        queue.push_back(producer);
                        auto settings = found.ProductSourceSettings.find(input);
                        if (settings == found.ProductSourceSettings.end() || settings->second.empty() ||
                            producer == id || Done.count(producer))
                            continue;
                        const auto current = project.m_SourceAssetDatabase.FindByID(producer);
                        if (current.Import.Importer.empty() && current.Import.Settings.empty())
                        {
                            auto configured = project.SetSourceImportConfiguration(producer, {"", settings->second});
                            if (auto* error = std::get_if<AssetError>(&configured))
                                project.m_AssetWarnings.push_back(*error);
                            else
                                Pending.erase(producer);
                        }
                    }
                    // Resolution errors are reported at the owning edge, respecting optional inputs.
                }
                for (auto product : found.Products)
                    queue.push_back(product.GetSourceID());
                for (const auto& product : found.ProductsWithDependencies)
                    queue.push_back(product.first.GetSourceID());
                for (const auto& product : found.OptionalProducts)
                    queue.push_back(product.first.GetSourceID());
            }
        }

        AssetError DependencyError(SourceAssetID source, const SourceAssetDatabase& database) const
        {
            const auto ancestor = Blocked.at(source);
            return {AssetErrorCode::InvalidData,
                    "dependency " + database.FindByID(ancestor).Path.ToString() +
                        " failed: " + Failed.at(ancestor).Message};
        }
    };

    Project::~Project() = default;

    std::variant<std::unique_ptr<Project>, AssetError> Project::Open(const ProjectConfig&      config,
                                                                     const ProjectOpenOptions& options)
    {
        auto opened = OpenFiles(config, options);
        if (auto* project = std::get_if<Scope<Project>>(&opened))
        {
            try
            {
                (*project)->StartPlugins(options);
            }
            catch (const std::exception& error)
            {
                return AssetError {AssetErrorCode::IoError, std::string("Cannot open project: ") + error.what()};
            }
        }
        return opened;
    }

    void Project::StartPlugins(const ProjectOpenOptions& options)
    {
        auto modules = CompiledRuntimePluginModules();
        modules.insert(modules.end(), options.EditorModules.begin(), options.EditorModules.end());
        if (auto error = m_PluginHost.Start(m_Plugins, modules, options.Editor, nullptr, options.AllowProjectBinaries))
        {
            m_PluginStartupError = error->Message;
            m_AssetWarnings.push_back(*error);
        }
    }

    std::variant<std::unique_ptr<Project>, AssetError> Project::OpenFiles(const ProjectConfig&      config,
                                                                          const ProjectOpenOptions& options)
    {
        KANS_PROFILE_SCOPE("Open project");
        if (config.Name.empty() || !config.RootDirectory.is_absolute() || config.AssetDirectory.empty() ||
            config.CacheDirectory.empty() ||
            (!options.SourceAssetCachePath.empty() && !options.SourceAssetCachePath.is_absolute()))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid project configuration"};
        try
        {
            auto  project           = std::unique_ptr<Project>(new Project());
            auto& resolved          = project->m_Config;
            resolved                = config;
            resolved.RootDirectory  = ResolvePath(config.RootDirectory);
            resolved.AssetDirectory = ResolvePath(resolved.RootDirectory / config.AssetDirectory);
            resolved.CacheDirectory = ResolvePath(resolved.RootDirectory / config.CacheDirectory);
            if (!fs::is_directory(resolved.AssetDirectory) ||
                RelativePathWithin(resolved.AssetDirectory, resolved.RootDirectory).empty())
                return AssetError {AssetErrorCode::InvalidArgument, "Asset directory must be within the project root"};
            if (!RelativePathWithin(resolved.CacheDirectory, resolved.AssetDirectory).empty() ||
                !RelativePathWithin(resolved.AssetDirectory, resolved.CacheDirectory).empty())
                return AssetError {AssetErrorCode::InvalidArgument, "Cache and asset directories must not overlap"};
            project->m_SourceAssetCachePath = ResolvePath(
                options.SourceAssetCachePath.empty() ? resolved.CacheDirectory / "SourceAssetDatabase.cache.yaml" :
                                                       options.SourceAssetCachePath);
            if (!RelativePathWithin(project->m_SourceAssetCachePath, resolved.AssetDirectory).empty())
                return AssetError {AssetErrorCode::InvalidArgument,
                                   "Source asset cache must be outside the asset directory"};
            const auto manifest = FindProjectFile(resolved.RootDirectory);
            if (const auto* file = std::get_if<fs::path>(&manifest))
            {
                auto loaded = LoadProjectFile(*file);
                if (const auto* error = std::get_if<AssetError>(&loaded))
                    return *error;
                if (auto error = ProjectVersionProblem(std::get<ProjectFile>(loaded)))
                    return *error;
            }
            else if (std::get<AssetError>(manifest).Code != AssetErrorCode::NotFound)
                return std::get<AssetError>(manifest);
            bool inUse;
            auto lock = ProductStoreLock::Acquire(resolved.RootDirectory / ".kans-project.lock", &inUse);
            if (auto* error = std::get_if<AssetError>(&lock))
                return AssetError {error->Code,
                                   (inUse ? "Project is in use by another process: " :
                                            "Cannot write the project lock. Check that the project folder is writable: ") +
                                       error->Message};
            project->m_Lock = std::get<Scope<ProductStoreLock>>(std::move(lock));
            project->m_RecoveryNotice = RecoverSourceTransaction(resolved.RootDirectory);
            if (auto warning = EnsureProjectIgnoreRules(resolved.RootDirectory))
                project->m_AssetWarnings.push_back(std::move(*warning));
            fs::create_directories(resolved.CacheDirectory);

            project->DiscoverPluginMounts();
            auto cached = SourceAssetDatabaseSerializer::Load(project->m_SourceAssetCachePath, resolved.AssetDirectory);
            if (auto* error = std::get_if<AssetError>(&cached))
            {
                if (error->Code != AssetErrorCode::NotFound)
                    project->m_AssetWarnings.push_back(std::move(*error));
            }
            else
                project->m_SourceAssetDatabase = std::get<SourceAssetDatabase>(std::move(cached));

            auto store = ProductStore::Open(project->GetProductDirectory());
            if (auto* error = std::get_if<AssetError>(&store))
                return std::move(*error);
            project->m_ProductStore = std::get<Scope<ProductStore>>(std::move(store));
            CleanImportStages(resolved.CacheDirectory / "ImportWork", project->m_AssetWarnings);
            for (const auto& warning : project->m_ProductStore->GetWarnings())
                project->m_AssetWarnings.push_back(warning);

            auto scan = [&, cancel = WorkCancellation::Flag()] {
                std::optional<WorkCancellation> scope;
                if (cancel)
                    scope.emplace(*cancel);
                return project->ScanAssets(options.ScanProgress);
            };
            auto task = std::async(options.ProcessEvents ? std::launch::async : std::launch::deferred, scan);
            if (options.ProcessEvents)
                while (task.wait_for(std::chrono::milliseconds(16)) == std::future_status::timeout)
                    options.ProcessEvents();
            auto scanned = task.get();
            if (auto* error = std::get_if<AssetError>(&scanned))
                return std::move(*error);
            return project;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError, std::string("Cannot open project: ") + error.what()};
        }
    }

    std::variant<std::monostate, AssetError> Project::RefreshAssets()
    {
        m_AssetWarnings.clear();
        DiscoverPluginMounts();
        return ScanAssets();
    }

    void Project::DiscoverPluginMounts()
    {
        m_Plugins = DiscoverPlugins(EnginePluginDirectory(), m_Config.RootDirectory / "Plugins", m_Config.Plugins);
        m_ContentMounts.clear();
        m_ShaderRoots.clear();
        for (const auto& diagnostic : m_Plugins.Diagnostics)
            m_AssetWarnings.push_back({AssetErrorCode::InvalidData, diagnostic});
        for (const auto& [name, plugin] : m_Plugins.Plugins)
        {
            for (const auto& error : plugin.Errors)
                m_AssetWarnings.push_back({AssetErrorCode::InvalidData, name + ": " + error});
            if (!plugin.Enabled)
                continue;
            if (!plugin.Manifest.Content.empty() && fs::is_directory(plugin.Directory / plugin.Manifest.Content))
                m_ContentMounts.emplace("Plugins/" + name, fs::canonical(plugin.Directory / plugin.Manifest.Content));
            if (!plugin.Manifest.Shaders.empty() && fs::is_directory(plugin.Directory / plugin.Manifest.Shaders))
                m_ShaderRoots.emplace(name, fs::canonical(plugin.Directory / plugin.Manifest.Shaders));
        }
    }

    std::variant<std::monostate, AssetError> Project::ScanAssets(AssetScanProgress* progress)
    {
        KANS_PROFILE_SCOPE("Scan project source assets");
        std::vector<fs::path> excluded;
        auto                  recovered = RecoverInterruptedMove(excluded);
        if (auto* error = std::get_if<AssetError>(&recovered))
            m_AssetWarnings.push_back(*error);
        auto scanned = AssetScanner::Scan(m_Config.AssetDirectory, false, excluded, progress);
        if (auto* error = std::get_if<AssetError>(&scanned))
            return std::move(*error);
        auto& scan = std::get<AssetScanResult>(scanned);
        // Unreadable or conflicting files are skipped; the rest of the project stays usable.
        m_ScanFailures.clear();
        auto recordFailures = [&](const AssetScanResult& result, const std::string& prefix) {
            if (!result.CreationFailures.empty())
            {
                auto warning = result.CreationFailures.front().second;
                warning.Message += " (skipped " + std::to_string(result.CreationFailures.size()) +
                                   " files. Check folder write permissions and free disk space.)";
                m_AssetWarnings.push_back(std::move(warning));
                for (const auto& [path, error] : result.CreationFailures)
                    m_ScanFailures.emplace(prefix + path.ToString(), error);
            }
            for (size_t i = 0; i < result.Errors.size(); ++i)
            {
                m_AssetWarnings.push_back(result.Errors[i]);
                m_ScanFailures.emplace(prefix + result.Skipped.at(i).ToString(), result.Errors[i]);
            }
        };
        recordFailures(scan, "");

        // Reconcile by identity: a source that disappeared stays registered as
        // Missing so references to it can be restored when it comes back.
        auto candidate = std::move(scan.Database);
        for (const auto& source : candidate.GetAllSources())
            if (source.Path.ToString().rfind("Plugins/", 0) == 0)
            {
                auto removed = candidate.UnregisterSource(source.sourceAssetID);
                if (const auto* error = std::get_if<AssetError>(&removed))
                    return *error;
                m_AssetWarnings.push_back(
                    {AssetErrorCode::InvalidData,
                     source.Path.ToString() + ": Plugins/ is reserved for mounted plugin content"});
            }
        for (const auto& [prefix, directory] : m_ContentMounts)
        {
            const auto name    = prefix.substr(8);
            auto mounted = AssetScanner::Scan(directory, !m_Plugins.Plugins.at(name).ProjectOwned, excluded, progress);
            if (const auto* error = std::get_if<AssetError>(&mounted))
            {
                m_AssetWarnings.push_back(*error);
                continue;
            }
            auto& content = std::get<AssetScanResult>(mounted);
            recordFailures(content, prefix + "/");
            for (auto source : content.Database.GetAllSources())
            {
                source.Path     = AssetPath(fs::u8path(prefix) / source.Path.GetPath());
                auto registered = candidate.RegisterSource(source);
                if (const auto* error = std::get_if<AssetError>(&registered))
                    m_AssetWarnings.push_back(*error);
            }
        }
        for (auto previous : m_SourceAssetDatabase.GetAllSources())
        {
            if (candidate.Contains(previous.sourceAssetID))
                continue;
            // A file that could not be read this time keeps its previous record.
            if (m_ScanFailures.count(previous.Path.ToString()))
            {
                auto kept = candidate.RegisterSource(previous);
                if (auto* error = std::get_if<AssetError>(&kept))
                    m_AssetWarnings.push_back(std::move(*error));
                continue;
            }
            if (candidate.Contains(previous.Path))
            {
                // A different file now occupies the path; the new identity wins.
                m_AssetWarnings.push_back({AssetErrorCode::DuplicatePath,
                                           previous.Path.ToString() + ": replaced by a file with a new identity; " +
                                               "references to the old source are now unresolved"});
                continue;
            }
            previous.Exists  = false;
            previous.Missing = true;
            auto registered  = candidate.RegisterSource(previous);
            if (auto* error = std::get_if<AssetError>(&registered))
                m_AssetWarnings.push_back(std::move(*error));
        }
        for (const auto& source : candidate.GetAllSources())
            if (!source.Exists &&
                (source.Path.ToString().rfind("Plugins/", 0) == 0 || source.Path.GetPath().extension() == ".katlas"))
            {
                auto removed = m_ProductStore->RemoveSource(source.sourceAssetID);
                if (const auto* error = std::get_if<AssetError>(&removed))
                    m_AssetWarnings.push_back(*error);
            }
        m_SourceAssetDatabase = std::move(candidate);
        auto saved            = SaveSourceCache();
        if (auto* error = std::get_if<AssetError>(&saved))
            m_AssetWarnings.push_back(std::move(*error));
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> Project::SaveAssetCache() const { return SaveSourceCache(); }

    std::variant<std::monostate, AssetError> Project::SaveSourceCache() const
    {
        return SourceAssetDatabaseSerializer::Save(
            m_SourceAssetCachePath, m_Config.AssetDirectory, m_SourceAssetDatabase);
    }

    fs::path Project::SourceFile(const SourceAssetMetadata& metadata) const { return ResolveSourcePath(metadata.Path); }

    fs::path Project::ResolveSourcePath(const AssetPath& path) const
    {
        for (const auto& [prefix, directory] : m_ContentMounts)
        {
            const auto text = path.ToString();
            if (text == prefix)
                return directory;
            if (text.rfind(prefix + "/", 0) == 0)
                return directory / fs::u8path(text.substr(prefix.size() + 1));
        }
        return (m_Config.AssetDirectory / path.GetPath()).lexically_normal();
    }
    bool Project::IsReadOnly(const AssetPath& path) const
    {
        const auto text = path.ToString();
        if (text.rfind("Plugins/", 0) != 0)
            return false;
        const auto end   = text.find('/', 8);
        const auto found = m_Plugins.Plugins.find(text.substr(8, end - 8));
        return found == m_Plugins.Plugins.end() || !found->second.ProjectOwned;
    }
    std::variant<std::vector<AssetBuildGraphResult>, AssetError>
    Project::BuildPluginContent(const AssetBuildOptions& options)
    {
        std::vector<AssetBuildGraphResult> results;
        auto                               registry = m_PluginHost.CreateImporters();
        if (const auto* error = std::get_if<AssetError>(&registry))
            return *error;
        const auto&                importers = std::get<ImporterRegistry>(registry);
        std::vector<SourceAssetID> sources;
        for (const auto& source : m_SourceAssetDatabase.GetAllSources())
            if (source.Exists && source.Path.ToString().rfind("Plugins/", 0) == 0 &&
                importers.Supports(SourceFile(source)))
                sources.push_back(source.sourceAssetID);
        for (auto& built : BuildAssets(sources, options, importers))
        {
            if (const auto* error = std::get_if<AssetError>(&built))
                return *error;
            results.push_back(std::get<AssetBuildGraphResult>(std::move(built)));
        }
        return results;
    }

    std::variant<Ref<const AssetRegistry>, AssetError> Project::Cook(const fs::path&          output,
                                                                     const AssetBuildOptions& options)
    {
        auto plugins = BuildPluginContent(options);
        if (const auto* error = std::get_if<AssetError>(&plugins))
            return *error;
        auto published = BuildPublishedAssets(options);
        if (const auto* error = std::get_if<AssetError>(&published))
            return *error;
        for (const auto& path : std::get<AssetBuildGraphResult>(published).MissingSources)
            CORE_WARN("Cook: the source {} is missing and is left out", path);
        for (const auto& warning : std::get<AssetBuildGraphResult>(published).Root.Warnings)
            if (warning.rfind("Source build failed:", 0) == 0 || warning.rfind("Skipped dependent ", 0) == 0)
                return AssetError {AssetErrorCode::InvalidData, warning};
        try
        {
            std::vector<ProductRecord> records;
            for (auto record : GetRuntimeAssetRegistry()->GetAllProducts())
            {
                if (record.Target != options.Target)
                    continue;
                auto bytes = ReadRegisteredProduct(GetProductDirectory(), record);
                if (const auto* error = std::get_if<AssetError>(&bytes))
                    return *error;
                const auto file = output / record.Location.RelativeFile.GetPath();
                fs::create_directories(file.parent_path());
                auto saved = WriteProductFile(file, std::get<std::vector<std::byte>>(bytes));
                if (const auto* error = std::get_if<AssetError>(&saved))
                    return *error;
                record.Location.Generation.reset();
                records.push_back(std::move(record));
            }
            auto registry = AssetRegistry::FromProducts(records);
            if (const auto* error = std::get_if<AssetError>(&registry))
                return *error;
            auto snapshot = CreateRef<AssetRegistry>(std::get<AssetRegistry>(std::move(registry)));
            auto encoded  = EncodeAssetRegistry(*snapshot);
            if (const auto* error = std::get_if<AssetError>(&encoded))
                return *error;
            const auto&            text = std::get<std::string>(encoded);
            std::vector<std::byte> bytes(text.size());
            std::transform(text.begin(), text.end(), bytes.begin(), [](char c) {
                return std::byte(static_cast<unsigned char>(c));
            });
            fs::create_directories(output);
            auto written = WriteProductFile(output / "AssetRegistry.yaml", bytes);
            if (const auto* error = std::get_if<AssetError>(&written))
                return *error;
            return Ref<const AssetRegistry>(snapshot);
        }
        catch (const fs::filesystem_error& e)
        {
            return AssetError {AssetErrorCode::IoError, e.what()};
        }
    }

    std::variant<SourceAssetID, AssetError> Project::FindSourceByFile(const fs::path& file) const
    {
        AssetPath logical(file.lexically_normal().lexically_relative(m_Config.AssetDirectory));
        for (const auto& [prefix, directory] : m_ContentMounts)
        {
            const AssetPath local(file.lexically_normal().lexically_relative(directory));
            if (local.IsValid())
            {
                logical = AssetPath(fs::u8path(prefix) / local.GetPath());
                break;
            }
        }
        const auto      id       = logical.IsValid() ? m_SourceAssetDatabase.FindIDByPath(logical) : SourceAssetID {};
        const auto      metadata = m_SourceAssetDatabase.FindByID(id);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound,
                               "Input file is not a source in the asset directory: " + file.u8string()};
        return id;
    }

    std::variant<std::monostate, AssetError> Project::SaveSidecar(const SourceAssetMetadata& metadata)
    {
        if (IsReadOnly(metadata.Path))
            return m_SourceAssetDatabase.UpdateSource(metadata);
        if (auto failure = m_ScanFailures.find(metadata.Path.ToString()); failure != m_ScanFailures.end())
            return failure->second;
        const auto loaded = SourceAssetMetaSerializer::Load(Sidecar(SourceFile(metadata)), metadata.Path);
        if (const auto* error = std::get_if<AssetError>(&loaded))
            return *error;
        const auto& current  = std::get<SourceAssetMetadata>(loaded);
        const auto  previous = m_SourceAssetDatabase.FindByID(metadata.sourceAssetID);
        if (current.sourceAssetID != metadata.sourceAssetID)
            return AssetError {AssetErrorCode::DuplicateID, "Source sidecar identity changed; refresh first"};
        if (current.Import.Settings != previous.Import.Settings ||
            current.Import.Importer != previous.Import.Importer || current.SpriteRecords != previous.SpriteRecords ||
            current.LocalIDs != previous.LocalIDs)
            return AssetError {AssetErrorCode::InvalidData,
                               metadata.Path.ToString() + ": Settings changed. Refresh first."};
        auto saved = SourceAssetMetaSerializer::Save(Sidecar(SourceFile(metadata)), metadata);
        if (auto* error = std::get_if<AssetError>(&saved))
            return std::move(*error);
        auto updated = m_SourceAssetDatabase.UpdateSource(metadata);
        if (auto* error = std::get_if<AssetError>(&updated))
            return std::move(*error);
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError>
    Project::SetSourceImportConfiguration(SourceAssetID                    id,
                                          const SourceImportConfiguration& configuration,
                                          const std::string*               restoreSprites)
    {
        if (!id.IsValid() || !configuration.IsValid())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid source import configuration"};
        auto metadata = m_SourceAssetDatabase.FindByID(id);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound, "Source is unknown or Missing"};
        // The sidecar is authoritative; refuse to overwrite one that now names another source.
        if (IsReadOnly(metadata.Path))
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Plugin content is read-only: " + metadata.Path.ToString()};
        if (restoreSprites)
        {
            // Undo restores the original matches. Keep names and reserve IDs created since then.
            auto restored = ReadSpriteRecords(*restoreSprites);
            if (auto* error = std::get_if<AssetError>(&restored))
                return *error;
            auto current = ReadSpriteRecords(metadata.SpriteRecords);
            if (auto* error = std::get_if<AssetError>(&current))
                return *error;
            auto&                        rows = std::get<std::vector<SpriteRegion>>(restored);
            std::unordered_set<uint64_t> known;
            for (const auto& row : rows)
                known.insert(row.Local);
            for (auto& row : std::get<std::vector<SpriteRegion>>(current))
                if (!known.count(row.Local))
                {
                    row.Removed = true;
                    rows.push_back(std::move(row));
                }
            if (!rows.empty())
            {
                metadata.LocalIDs.emplace("texture:root", 1);
                std::unordered_set<uint64_t> reserved;
                for (const auto& entry : metadata.LocalIDs)
                    reserved.insert(entry.second);
                for (const auto& row : rows)
                {
                    auto [it, added] = metadata.LocalIDs.emplace("sprite:" + std::to_string(row.Local), row.Local);
                    if (it->second != row.Local || (added && !reserved.insert(row.Local).second))
                        return AssetError {AssetErrorCode::DuplicateID, "Frame ID already in use: " + row.Name};
                }
            }
            metadata.SpriteRecords = WriteSpriteRecords(rows);
        }
        metadata.Import      = configuration;
        metadata.MetaVersion = 3;
        auto saved           = SaveSidecar(metadata);
        if (auto* error = std::get_if<AssetError>(&saved))
            return std::move(*error);
        auto cached = SaveSourceCache();
        if (auto* error = std::get_if<AssetError>(&cached))
            m_AssetWarnings.push_back(std::move(*error));
        return std::monostate {};
    }

    std::variant<AssetBuildGraphResult, AssetError> Project::BuildAsset(SourceAssetID            id,
                                                                        const AssetBuildOptions& options)
    {
        auto importers = m_PluginHost.CreateImporters();
        if (auto* error = std::get_if<AssetError>(&importers))
            return std::move(*error);
        return BuildAsset(id, options, std::get<ImporterRegistry>(importers));
    }

    std::variant<AssetBuildGraphResult, AssetError>
    Project::BuildAsset(SourceAssetID id, const AssetBuildOptions& options, const ImporterRegistry& importers)
    {
        auto results = BuildAssets({id}, options, importers);
        return std::move(results.front());
    }

    std::vector<Project::BuildOutcome> Project::BuildAssets(const std::vector<SourceAssetID>& sources,
                                                            const AssetBuildOptions&          options,
                                                            const ImporterRegistry&           importers,
                                                            BuildReport*                      report,
                                                            const SourceImportConfiguration*  pictures,
                                                            bool                              batchExistingSettings)
    {
        BuildSession session {importers, options};
        session.Selected.insert(sources.begin(), sources.end());
        session.Tracked = session.Selected;
        // Snapshot reverse edges before any publication can change them. A selected
        // source can first be reached recursively while building another root.
        std::vector<std::vector<SourceAssetID>> additional;
        if (options.RebuildDependents)
        {
            if (sources.size() > 1)
                session.Dependents = m_ProductStore->DependentsBySource(options.Target);
            for (auto source : sources)
            {
                // Assign shared dependents to the first root that reaches them.
                auto& pending = additional.emplace_back();
                pending.push_back(source);
                for (size_t index = 0; index < pending.size(); ++index)
                {
                    auto& dependents = session.Dependents[pending[index]];
                    if (sources.size() == 1)
                        dependents = m_ProductStore->FindDependents(pending[index], options.Target);
                    for (auto dependent : dependents)
                        if (session.Tracked.insert(dependent).second)
                            pending.push_back(dependent);
                }
            }
        }

        const bool pictureBatch = pictures || batchExistingSettings;
        if (!pictureBatch)
            session.Prepare(*this, session.Tracked);
        else if (batchExistingSettings)
        {
            // On first checkout a companion can precede its sheet by several worker groups.
            // Resolve usage hints before publishing any otherwise unconfigured pictures.
            std::set<SourceAssetID> sheets;
            for (auto source : sources)
                if (m_SourceAssetDatabase.FindByID(source).Import.Settings.count("sprites"))
                    sheets.insert(source);
            session.Prepare(*this, sheets);
        }
        std::vector<BuildOutcome> results;
        results.reserve(sources.size());
        SourcePublications publications;
        if (pictureBatch)
            session.Pictures = &publications;
        // Only independent pictures can be built against the batch snapshot. Publish them
        // before following companion edges, including edges across worker groups.
        std::set<SourceAssetID>                      dependentPictures;
        std::map<SourceAssetID, SourceAssetMetadata> edits;
        auto                                         preparePictures = [&](size_t first) {
            struct Job
            {
                AssetBuildInputs*      Inputs;
                BuildSession::Picture* Output;
            };
            std::vector<Job> jobs;
            for (size_t i = first; i < sources.size() && i - first < ImportWorkerCount; ++i)
            {
                const auto id       = sources[i];
                auto       metadata = m_SourceAssetDatabase.FindByID(id);
                auto       importer = importers.Resolve(metadata.Path.GetPath());
                auto* resolved = std::get_if<RegisteredImporter>(&importer);
                if (!resolved || resolved->Name != "TextureImporter" || !metadata.Exists || IsReadOnly(metadata.Path))
                {
                    session.Pending.emplace(id,
                                            AssetError {AssetErrorCode::InvalidArgument,
                                                        "Expected an editable picture: " + metadata.Path.ToString()});
                    continue;
                }
                if (pictures)
                {
                    auto settings = *pictures;
                    for (const auto& [key, value] : metadata.Import.Settings)
                        if (key.rfind("sprite_edit.", 0) == 0)
                            settings.Settings[key] = value;
                    metadata.Import = std::move(settings);
                    edits.emplace(id, metadata);
                }
                try
                {
                    auto entry = session.Pending.find(id);
                    if (entry == session.Pending.end())
                        entry = session.Pending.emplace(id, session.Discover(*this, id, &metadata)).first;
                    auto* prepared = std::get_if<BuildSession::Prepared>(&entry->second);
                    if (!prepared || prepared->Inputs.Importer.Name != "TextureImporter" ||
                        session.ReadyPictures.count(id))
                        continue;
                    if (!prepared->Found.ProductSources.empty())
                    {
                        dependentPictures.insert(id);
                        continue;
                    }
                    auto& inputs            = prepared->Inputs;
                    inputs.PreviousLocalIDs = metadata.LocalIDs;
                    if (const auto stored = m_ProductStore->FindSource(id))
                        inputs.PreviousLocalIDs.insert(stored->LocalIDs.begin(), stored->LocalIDs.end());
                    jobs.push_back({&inputs, &session.ReadyPictures[id]});
                }
                catch (const std::exception& error)
                {
                    session.Pending.insert_or_assign(id, AssetError {AssetErrorCode::IoError, error.what()});
                }
            }
            auto       workerOptions = options;
            std::mutex progress;
            if (options.Progress)
                workerOptions.Progress = [&](PublicationPhase phase) {
                    std::lock_guard lock(progress);
                    return options.Progress(phase);
                };
            auto build = [&](size_t index) {
                auto [inputs, output] = jobs[index];
                try
                {
                    output->Result = AssetBuildService::Build(*inputs,
                                                              workerOptions,
                                                              *m_ProductStore,
                                                              m_Digests,
                                                              m_Config.CacheDirectory / "ImportWork",
                                                              &output->Updates,
                                                              &output->Publications);
                }
                catch (const std::exception& error)
                {
                    output->Result = AssetError {AssetErrorCode::IoError, error.what()};
                }
            };
            RunImportJobs(jobs.size(), &build, [](void* data, size_t i) { (*static_cast<decltype(build)*>(data))(i); });
        };
        auto buildRoot = [&](SourceAssetID source) -> BuildOutcome {
            session.Order.clear();
            auto built = BuildSource(source, session);
            if (const auto* error = std::get_if<AssetError>(&built))
                return *error;
            AssetBuildGraphResult result;
            result.Root = std::get<AssetBuildResult>(std::move(built));
            if (!session.Order.empty())
                session.Order.pop_back();
            result.Dependencies = std::move(session.Order);
            return result;
        };
        for (size_t index = 0; index < sources.size(); ++index)
        {
            const auto source = sources[index];
            if (pictureBatch && !(options.CancelRequested && options.CancelRequested()))
            {
                if (index % ImportWorkerCount == 0)
                    preparePictures(index);
                auto edit = edits.extract(source);
                if (!edit.empty())
                {
                    auto& metadata = edit.mapped();
                    auto  ready    = session.ReadyPictures.find(source);
                    if (ready != session.ReadyPictures.end())
                        if (auto* built = std::get_if<AssetBuildResult>(&ready->second.Result))
                        {
                            metadata.LocalIDs      = built->LocalIDs;
                            metadata.SpriteRecords = built->SpriteRecords;
                            metadata.MetaVersion   = 3;
                        }
                    auto saved = SaveSidecar(metadata);
                    if (auto* error = std::get_if<AssetError>(&saved))
                        session.Pending.insert_or_assign(source, *error);
                    else if (auto* prepared = std::get_if<BuildSession::Prepared>(&session.Pending.at(source)))
                        prepared->Inputs.Source = std::move(metadata);
                }
            }
            // Reserve the selected position even when the graph must wait for later workers.
            if (dependentPictures.count(source))
                results.emplace_back(AssetBuildGraphResult {});
            else
                results.emplace_back(buildRoot(source));
        }

        session.Pictures = nullptr;
        if (!publications.empty())
        {
            auto published = m_ProductStore->PublishSources(std::move(publications));
            if (auto* error = std::get_if<AssetError>(&published))
            {
                for (auto& result : results)
                    if (std::holds_alternative<AssetBuildGraphResult>(result))
                        result = *error;
                return results;
            }
            if (options.Progress)
                options.Progress(PublicationPhase::Committed);
        }
        if (!dependentPictures.empty())
        {
            if (!batchExistingSettings)
                session.Prepare(*this, dependentPictures);
            for (size_t i = 0; i < sources.size(); ++i)
                if (dependentPictures.count(sources[i]))
                    results[i] = buildRoot(sources[i]);
        }
        for (size_t i = 0; i < additional.size(); ++i)
        {
            const auto& pending = additional[i];
            session.Order.clear();
            for (size_t index = 1; index < pending.size(); ++index)
            {
                const auto source = pending[index];
                auto       built  = BuildSource(source, session);
                if (const auto* error = std::get_if<AssetError>(&built))
                {
                    if (error->Code == AssetErrorCode::Cancelled)
                    {
                        results[i] = *error;
                        break;
                    }
                    auto* result = std::get_if<AssetBuildGraphResult>(&results[i]);
                    if (!result)
                        continue;
                    const auto path = m_SourceAssetDatabase.FindByID(source).Path.ToString();
                    const auto label =
                        session.Blocked.count(source) ? "Skipped dependent " : "Dependent build failed: ";
                    result->Root.Warnings.push_back(label + path + ": " + error->Message);
                }
            }
            if (auto* graph = std::get_if<AssetBuildGraphResult>(&results[i]))
                graph->Dependents = std::move(session.Order);
        }
        const auto registry = GetRuntimeAssetRegistry();
        for (auto& built : results)
            if (auto* graph = std::get_if<AssetBuildGraphResult>(&built))
            {
                graph->Root.Registry = registry;
                for (auto& dependency : graph->Dependencies)
                    dependency.Registry = registry;
                for (auto& dependent : graph->Dependents)
                    dependent.Registry = registry;
            }
        if (!session.Done.empty())
        {
            if (auto error = m_ProductStore->RefreshDigests(options.Target, session.UpdatedFiles))
                m_AssetWarnings.push_back(*error);
            auto cached = SaveSourceCache();
            if (auto* error = std::get_if<AssetError>(&cached))
                m_AssetWarnings.push_back(std::move(*error));
        }
        if (report)
        {
            report->Built.clear();
            report->Dependents.clear();
            for (const auto& pending : additional)
                report->Dependents.insert(report->Dependents.end(), pending.begin() + 1, pending.end());
            report->Failed = std::move(session.Failed);
            report->Blocked.clear();
            for (auto id : session.BuildOrder)
            {
                auto& result    = session.Done.at(id);
                result.Registry = registry;
                report->Built.push_back(std::move(result));
            }
            for (auto [id, ancestor] : session.Blocked)
                if (session.Tracked.count(id) && !session.Done.count(id))
                {
                    report->Failed.erase(id);
                    report->Blocked.emplace(id, ancestor);
                }
        }
        return results;
    }

    std::variant<AssetBuildGraphResult, AssetError> Project::BuildPublishedAssets(
        const AssetBuildOptions& options, bool importNewPictures, const std::vector<SourceAssetID>* sceneSources)
    {
        if (!IsProductTarget(options.Target))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid build target"};
        auto importers = m_PluginHost.CreateImporters();
        if (auto* error = std::get_if<AssetError>(&importers))
            return *error;
        BuildSession session {std::get<ImporterRegistry>(importers), options};
        if (options.CancelRequested && options.CancelRequested())
            return AssetError {AssetErrorCode::Cancelled, "Published source check cancelled"};
        // Snapshot the roots before publishing anything. Dependencies discovered
        // during the session are still built recursively, with shared memoization.
        std::set<SourceAssetID> sources, missing;
        if (sceneSources)
            sources.insert(sceneSources->begin(), sceneSources->end());
        else
            for (const auto& record : GetRuntimeAssetRegistry()->GetAllProducts())
                if (record.Target == options.Target)
                    sources.insert(record.Metadata.assetID.GetSourceID());
        AssetBuildGraphResult result;
        // Files deleted while the project was closed: what they produced goes first, so that nothing keeps
        // using it and nothing waits for it. A source that still names one of them fails on its own.
        for (auto it = sources.begin(); it != sources.end();)
        {
            const auto metadata = m_SourceAssetDatabase.FindByID(*it);
            if (metadata.IsValid() && metadata.Exists)
            {
                ++it;
                continue;
            }
            auto removed = m_ProductStore->RemoveSource(*it);
            if (auto* error = std::get_if<AssetError>(&removed))
                return std::move(*error);
            result.MissingSources.push_back(metadata.IsValid() ? metadata.Path.ToString() : it->ToString());
            result.Root.Warnings.push_back("Missing source: " + result.MissingSources.back() +
                                           "; its products were removed");
            missing.insert(*it);
            it = sources.erase(it);
        }
        session.Selected = sources;
        session.Tracked = sources;
        // Preserve last-good dependent publications when a published dependency
        // fails, just as RebuildDependents does for a single-root session.
        session.Dependents = m_ProductStore->DependentsBySource(options.Target);
        // Only a published root can block its consumers. An old edge to a missing optional
        // input must still allow rediscovery (e.g. falling back to an embedded material).
        for (auto it = session.Dependents.begin(); it != session.Dependents.end();)
            if (!sources.count(it->first))
                it = session.Dependents.erase(it);
            else
                ++it;
        session.Prepare(*this, session.Tracked);
        result.Root.Disposition = AssetBuildDisposition::UpToDate;
        for (auto source : sources)
        {
            if (options.CancelRequested && options.CancelRequested())
                return AssetError {AssetErrorCode::Cancelled, "Published source check cancelled"};
            auto built = BuildSource(source, session);
            if (auto* error = std::get_if<AssetError>(&built); error && error->Code == AssetErrorCode::Cancelled)
                return *error;
        }
        for (const auto& [source, error] : session.Failed)
        {
            if (missing.count(source))
                continue; // Reported above.
            const auto metadata = m_SourceAssetDatabase.FindByID(source);
            const auto path     = metadata.IsValid() ? metadata.Path.ToString() : source.ToString();
            result.Root.Warnings.push_back("Source build failed: " + path + ": " + error.Message);
        }
        for (const auto& [source, ancestor] : session.Blocked)
            if (sources.count(source) && !session.Done.count(source) && !session.Failed.count(source))
                result.Root.Warnings.push_back(
                    "Skipped dependent " + m_SourceAssetDatabase.FindByID(source).Path.ToString() + ": dependency " +
                    m_SourceAssetDatabase.FindByID(ancestor).Path.ToString() +
                    " failed: " + session.Failed.at(ancestor).Message);
        // A first checkout has no published roots. Batch independent pictures using their own
        // settings, so each new picture doesn't cause a full catalog rewrite and registry rebuild.
        if (importNewPictures)
        {
            std::vector<SourceAssetID> pictures;
            const auto&                registry = std::get<ImporterRegistry>(importers);
            for (const auto& source : m_SourceAssetDatabase.GetAllSources())
            {
                const auto id = source.sourceAssetID;
                if (!source.Exists || session.Tracked.count(id) || IsReadOnly(source.Path) ||
                    m_ScanFailures.count(source.Path.ToString()))
                    continue;
                auto resolved = registry.Resolve(source.Path.GetPath(), source.Import.Importer);
                if (auto* type = std::get_if<RegisteredImporter>(&resolved); type && type->Name == "TextureImporter")
                    pictures.push_back(id);
            }
            if (!pictures.empty())
            {
                auto batch = options;
                if (options.SourceProgress)
                    batch.SourceProgress = [&](AssetSourceProgress progress) {
                        progress.Completed += session.Completed.size();
                        progress.Total += session.Tracked.size();
                        options.SourceProgress(progress);
                    };
                auto outcomes = BuildAssets(pictures, batch, registry, nullptr, nullptr, true);
                for (auto& outcome : outcomes)
                {
                    if (auto* error = std::get_if<AssetError>(&outcome))
                    {
                        if (error->Code == AssetErrorCode::Cancelled || error->Code == AssetErrorCode::IoError)
                            return *error;
                        result.Root.Warnings.push_back(error->Message);
                    }
                    else
                        session.Order.push_back(std::move(std::get<AssetBuildGraphResult>(outcome).Root));
                }
            }
        }
        result.CheckedSources = std::move(session.Order);
        result.Root.Registry  = GetRuntimeAssetRegistry();
        for (auto& checked : result.CheckedSources)
        {
            checked.Registry = result.Root.Registry;
            if (checked.Disposition == AssetBuildDisposition::Published)
                result.Root.Disposition = AssetBuildDisposition::Published;
            result.Root.Warnings.insert(result.Root.Warnings.end(), checked.Warnings.begin(), checked.Warnings.end());
        }
        if (auto error = m_ProductStore->RefreshDigests(options.Target, session.UpdatedFiles))
            m_AssetWarnings.push_back(*error);
        auto cached          = SaveSourceCache();
        if (auto* error = std::get_if<AssetError>(&cached))
            m_AssetWarnings.push_back(*error);
        return result;
    }

    std::variant<AssetBuildResult, AssetError> Project::BuildSource(SourceAssetID id, BuildSession& session)
    {
        if (session.Options.CancelRequested && session.Options.CancelRequested())
            return AssetError {AssetErrorCode::Cancelled, "Source build cancelled"};
        if (const auto done = session.Done.find(id); done != session.Done.end())
            return done->second;
        if (const auto failed = session.Failed.find(id); failed != session.Failed.end())
            return failed->second;
        const bool nested = session.Active.count(id) != 0;
        session.Tracked.insert(id);
        const auto report = [&](bool finished, std::optional<AssetError> error = {}) {
            if (!nested && session.Options.SourceProgress)
                session.Options.SourceProgress({id,
                                                m_SourceAssetDatabase.FindByID(id).Path.ToString(),
                                                session.Completed.size(),
                                                session.Tracked.size(),
                                                finished,
                                                std::move(error)});
        };
        if (session.Blocked.count(id))
        {
            const auto error = session.DependencyError(id, m_SourceAssetDatabase);
            if (session.Completed.insert(id).second)
                report(true, error);
            return error;
        }
        report(false);
        auto built = [&]() -> std::variant<AssetBuildResult, AssetError> {
            try
            {
                return BuildSourceOnce(id, session);
            }
            catch (const std::exception& error)
            {
                return AssetError {AssetErrorCode::IoError, error.what()};
            }
        }();
        if (const auto* error = std::get_if<AssetError>(&built); error && error->Code != AssetErrorCode::Cancelled)
        {
            session.Failed.emplace(id, *error);
            std::vector<SourceAssetID> pending {id};
            std::set<SourceAssetID>    visited {id};
            for (size_t index = 0; index < pending.size(); ++index)
                if (const auto found = session.Dependents.find(pending[index]); found != session.Dependents.end())
                    for (SourceAssetID dependent : found->second)
                        if (visited.insert(dependent).second)
                        {
                            session.Blocked.emplace(dependent, id);
                            pending.push_back(dependent);
                        }
        }
        if (!nested)
        {
            const auto error = std::get_if<AssetError>(&built);
            if (!error || error->Code != AssetErrorCode::Cancelled)
                session.Completed.insert(id);
            report(true, error ? std::optional<AssetError>(*error) : std::nullopt);
        }
        return built;
    }

    std::variant<AssetBuildResult, AssetError> Project::BuildSourceOnce(SourceAssetID id, BuildSession& session)
    {
        if (session.Active.count(id))
        {
            std::string chain;
            for (auto source : session.Stack)
                chain += m_SourceAssetDatabase.FindByID(source).Path.ToString() + " (" + source.ToString() + ") -> ";
            chain += m_SourceAssetDatabase.FindByID(id).Path.ToString() + " (" + id.ToString() + ")";
            return AssetError {AssetErrorCode::InvalidData, "Source dependency cycle: " + chain};
        }
        auto pending   = session.Pending.extract(id);
        auto discovery = pending.empty() ? session.Discover(*this, id) : std::move(pending.mapped());
        if (auto* error = std::get_if<AssetError>(&discovery))
            return *error;
        auto [inputs, found] = std::get<BuildSession::Prepared>(std::move(discovery));
        auto metadata        = inputs.Source;
        // Identity from the sidecar, plus any allocated by a build whose sidecar
        // write did not complete.
        inputs.PreviousLocalIDs = metadata.LocalIDs;
        if (const auto stored = m_ProductStore->FindSource(id))
            inputs.PreviousLocalIDs.insert(stored->LocalIDs.begin(), stored->LocalIDs.end());

        session.Active.insert(id);
        session.Stack.push_back(id);
        struct ActiveGuard
        {
            std::set<SourceAssetID>& Active;
            SourceAssetID            ID;
            std::vector<SourceAssetID>& Stack;
            ~ActiveGuard()
            {
                Active.erase(ID);
                Stack.pop_back();
            }
        } guard {session.Active, id, session.Stack};
        inputs.SourceInputs.insert(found.BuiltinSourceFiles.begin(), found.BuiltinSourceFiles.end());
        for (const auto& input : found.SourceFiles)
        {
            auto source = FindSourceByFile(input);
            if (auto* error = std::get_if<AssetError>(&source))
                return std::move(*error);
            inputs.SourceInputs.emplace(input.lexically_normal(), std::get<SourceAssetID>(source));
        }
        for (const auto& input : found.ProductSources)
        {
            const auto resolve = [&]() -> std::variant<AssetID, AssetError> {
                auto source = FindSourceByFile(input);
                if (auto* error = std::get_if<AssetError>(&source))
                    return std::move(*error);
                const auto producer = std::get<SourceAssetID>(source);
                auto built = BuildSource(producer, session);
                if (auto* error = std::get_if<AssetError>(&built))
                    return std::move(*error);
                const auto primary = PrimaryProduct(producer, std::get<AssetBuildResult>(built).LocalIDs);
                if (!primary.IsValid())
                    return AssetError {AssetErrorCode::NotFound,
                                       input.u8string() + " produced no referenceable Product"};
                return primary;
            };
            auto resolved = resolve();
            if (auto* error = std::get_if<AssetError>(&resolved))
            {
                if (!found.OptionalProductSources.count(input) || error->Code == AssetErrorCode::Cancelled)
                    return std::move(*error);
                found.Warnings.push_back("Optional Product source " + input.u8string() +
                                         " is unavailable: " + error->Message + "; leaving reference unassigned");
                // Do not use an older published Product after a failed rebuild.
                inputs.ProductsBySource.emplace(input.lexically_normal(), AssetID {});
                continue;
            }
            const auto primary = std::get<AssetID>(resolved);
            if (inputs.Importer.Name == "SpriteAtlasImporter")
                inputs.AddAtlasPicture(m_SourceAssetDatabase.FindByID(primary.GetSourceID()), input, primary);
            else
                inputs.ProductsBySource.emplace(input.lexically_normal(), primary);
            if (std::find(inputs.ProductInputs.begin(), inputs.ProductInputs.end(), primary) ==
                inputs.ProductInputs.end())
                inputs.ProductInputs.push_back(primary);
        }
        for (AssetID product : found.Products)
        {
            auto built = BuildSource(product.GetSourceID(), session);
            if (auto* error = std::get_if<AssetError>(&built))
                return std::move(*error);
            if (!m_ProductStore->Snapshot()->Find(product, session.Options.Target))
                return AssetError {AssetErrorCode::NotFound,
                                   "Referenced Product " + product.ToString() + " is not produced by its source"};
            if (std::find(inputs.ProductInputs.begin(), inputs.ProductInputs.end(), product) ==
                inputs.ProductInputs.end())
                inputs.ProductInputs.push_back(product);
        }

        for (const auto& [product, type] : found.ProductsWithDependencies)
        {
            const auto label = type == AssetType::Material ? "Material parent " : "Required Product ";
            auto       built = BuildSource(product.GetSourceID(), session);
            if (const auto* error = std::get_if<AssetError>(&built))
                return AssetError {
                    error->Code, metadata.Path.ToString() + ": " + label + product.ToString() + ": " + error->Message};
            const auto registry = m_ProductStore->Snapshot();
            const auto record   = registry->Find(product, session.Options.Target);
            // Exposed UI asset overrides request a closure before their target property type is known.
            const bool spritePicture =
                record && type == AssetType::Texture && record->Metadata.Type == AssetType::Sprite &&
                (inputs.Importer.Name == "UIImporter" || inputs.Importer.Name == "UIStyleImporter");
            if (!record || (type != AssetType::None && record->Metadata.Type != type && !spritePicture))
                return AssetError {AssetErrorCode::InvalidData,
                                   metadata.Path.ToString() + ": " + label + product.ToString() +
                                       " is unpublished or has the wrong Product type"};
            std::vector<AssetID> pending {product};
            std::set<AssetID>    visited;
            for (size_t index = 0; index < pending.size(); ++index)
            {
                const auto input = pending[index];
                if (!visited.insert(input).second)
                    continue;
                const auto dependency = registry->Find(input, session.Options.Target);
                if (!dependency)
                    return AssetError {AssetErrorCode::NotFound,
                                       std::string("Required dependency of ") + label + product.ToString() +
                                           " is unpublished: " + input.ToString()};
                if (std::find(inputs.ProductInputs.begin(), inputs.ProductInputs.end(), input) ==
                    inputs.ProductInputs.end())
                    inputs.ProductInputs.push_back(input);
                pending.insert(
                    pending.end(), dependency->Metadata.Dependencies.begin(), dependency->Metadata.Dependencies.end());
            }
        }

        for (const auto& [product, type] : found.OptionalProducts)
        {
            auto built = BuildSource(product.GetSourceID(), session);
            if (const auto* error = std::get_if<AssetError>(&built); error && error->Code == AssetErrorCode::Cancelled)
                return *error;
            const auto record = m_ProductStore->Snapshot()->Find(product, session.Options.Target);
            if (std::holds_alternative<AssetError>(built) || !record || record->Metadata.Type != type)
            {
                if (type == AssetType::Sprite)
                    found.Warnings.push_back("Missing sprite " + product.ToString());
                else
                    found.Warnings.push_back(type == AssetType::UIStyle ?
                                                 "UIStyle " + product.ToString() +
                                                     " unavailable or invalid, using fallback" :
                                                 "Material remap " + product.ToString() +
                                                     " is unavailable or not a Material; using embedded material");
                continue;
            }
            if (std::find(inputs.ProductInputs.begin(), inputs.ProductInputs.end(), product) ==
                inputs.ProductInputs.end())
                inputs.ProductInputs.push_back(product);
        }

        // A recursive input can fail while this source is active. In particular,
        // optional model remaps must not publish a fallback for a blocked branch.
        if (session.Blocked.count(id))
            return session.DependencyError(id, m_SourceAssetDatabase);
        if (session.Options.SourceProgress)
            session.Options.SourceProgress(
                {id, metadata.Path.ToString(), session.Completed.size(), session.Tracked.size(), false, {}});
        auto options           = session.Options;
        options.Force          = options.Force && session.Selected.count(id);
        options.VerifyProducts = options.TrackInput || (options.VerifyProducts && session.Selected.count(id));
        if (options.TrackInput)
            for (const auto& [file, source] : inputs.SourceInputs)
                options.TrackInput(file);
        if (inputs.Importer.Name == "ModelImporter")
        {
            auto& bindings    = inputs.Bindings.emplace();
            bindings.Complete = found.Warnings.empty();
            for (const auto& [file, settings] : found.ProductSourceSettings)
                bindings.TextureSettings.emplace(
                    file.lexically_relative(inputs.SourceFile.parent_path()).generic_u8string(), settings);
        }
        auto picture = session.ReadyPictures.extract(id);
        if (!picture.empty())
        {
            session.Pictures->merge(picture.mapped().Publications);
            session.UpdatedFiles.merge(picture.mapped().Updates);
        }
        auto built = !picture.empty() ?
                         std::move(picture.mapped().Result) :
                         AssetBuildService::Build(inputs,
                                                  options,
                                                  *m_ProductStore,
                                                  options.TrackInput ? ExportCache::For(*this).Digests : m_Digests,
                                                  m_Config.CacheDirectory / "ImportWork",
                                                  &session.UpdatedFiles,
                                                  session.Pictures);
        if (auto* error = std::get_if<AssetError>(&built))
            return AssetError {error->Code, metadata.Path.ToString() + ": " + error->Message};
        auto& result = std::get<AssetBuildResult>(built);
        result.Warnings.insert(result.Warnings.end(), found.Warnings.begin(), found.Warnings.end());
        for (auto& warning : result.Warnings)
        {
            warning = metadata.Path.ToString() + ": " + warning;
            m_AssetWarnings.push_back({AssetErrorCode::NotFound, warning});
        }
        // A lone texture root is deterministic even for pre-v3 sidecars. Its product
        // already records the ID. Only persist mappings that need to survive a rebuild.
        const bool implicitRoot = inputs.Importer.Name == "TextureImporter" && metadata.LocalIDs.empty() &&
                                  result.LocalIDs.size() == 1 && result.LocalIDs.begin()->first == "texture:root" &&
                                  result.LocalIDs.begin()->second == 1;
        if ((!implicitRoot && result.LocalIDs != metadata.LocalIDs) || result.SpriteRecords != metadata.SpriteRecords)
        {
            metadata.SpriteRecords = result.SpriteRecords;
            metadata.LocalIDs    = result.LocalIDs;
            metadata.MetaVersion = 3;
            auto saved           = SaveSidecar(metadata);
            if (auto* error = std::get_if<AssetError>(&saved))
            {
                if (session.Pictures)
                    session.Pictures->erase(id);
                return *error;
            }
        }
        // The coordinator attaches the final snapshot after the last publication.
        result.Registry.reset();
        session.BuildOrder.push_back(id);
        session.Done.emplace(id, result);
        session.Order.push_back(result);
        return result;
    }

    Ref<IAssetProvider> Project::CreateAssetProvider()
    {
        class Provider final : public IAssetProvider
        {
        public:
            explicit Provider(Project& project) : Owner(project) {}
            std::variant<std::vector<std::byte>, AssetError> Read(const ProductRecord& record) const override
            {
                // A copied ProductRecord leases its immutable generation. Only
                // repairs need serialization, so the loader workers can read and
                // verify different products concurrently.
                // Mesh aliases and their geometry must come from the same snapshot.
                if (record.Metadata.Type == AssetType::StaticMesh)
                {
                    auto mesh = ReadRegisteredProduct(Owner.GetProductDirectory(), record);
                    if (const auto* failure = std::get_if<AssetError>(&mesh);
                        failure && failure->Code == AssetErrorCode::DamagedProduct)
                        return Repair(record, failure);
                    return mesh;
                }

                const auto current = Owner.GetRuntimeAssetRegistry()->Find(record.Metadata.assetID, record.Target);
                if (!current)
                    return AssetError {AssetErrorCode::NotFound, "Project product is no longer published"};

                auto data = ReadRegisteredProduct(Owner.GetProductDirectory(), *current);
                if (const auto* failure = std::get_if<AssetError>(&data);
                    failure && failure->Code == AssetErrorCode::DamagedProduct)
                    return Repair(*current, failure);
                if (current->Metadata.Type == AssetType::Texture)
                    if (const auto* bytes = std::get_if<std::vector<std::byte>>(&data);
                        bytes && TextureProductNeedsReimport(bytes->data(), bytes->size()) &&
                        Owner.GetSourceAssetDatabase().FindByID(record.Metadata.assetID.GetSourceID()).Exists)
                        return RebuildStale(*current);
                return data;
            }
            std::variant<std::vector<std::byte>, AssetError> RebuildStale(const ProductRecord& record) const override
            {
                return Repair(record, nullptr);
            }

        private:
            std::variant<std::vector<std::byte>, AssetError> Repair(const ProductRecord& record,
                                                                    const AssetError*    failure) const
            {
                std::lock_guard<std::mutex> lock(Mutex);
                // Another material may already have repaired this dependency while we decoded it.
                const auto current = Owner.GetRuntimeAssetRegistry()->Find(record.Metadata.assetID, record.Target);
                if (!current)
                    return AssetError {AssetErrorCode::NotFound, "Project product is no longer published"};
                if (current->Location.RelativeFile != record.Location.RelativeFile)
                {
                    if (record.Metadata.Type == AssetType::StaticMesh && !SameProductContent(record, *current))
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Mesh changed during repair; refresh the registry"};
                    return ReadRegisteredProduct(Owner.GetProductDirectory(), *current);
                }
                if (failure)
                {
                    const auto failed = Failures.find(record.Location.RelativeFile);
                    if (failed != Failures.end())
                        return failed->second;
                    if (Log::GetCoreLogger())
                        CORE_WARN("Rebuilding a damaged product. {}", failure->Message);
                }
                AssetBuildOptions options;
                options.Target = record.Target;
                options.Force  = true;
                auto built     = Owner.BuildAsset(record.Metadata.assetID.GetSourceID(), options);
                if (auto* error = std::get_if<AssetError>(&built))
                {
                    if (failure)
                    {
                        error->Message = failure->Message + ": " + error->Message;
                        Failures.emplace(record.Location.RelativeFile, *error);
                    }
                    return *error;
                }
                const auto fresh = Owner.GetRuntimeAssetRegistry()->Find(record.Metadata.assetID, options.Target);
                if (!fresh)
                    return AssetError {AssetErrorCode::NotFound, "Rebuilt source no longer produces requested asset"};
                if (record.Metadata.Type == AssetType::StaticMesh && !SameProductContent(record, *fresh))
                    return AssetError {AssetErrorCode::InvalidData, "Mesh changed during repair; refresh the registry"};
                return ReadRegisteredProduct(Owner.GetProductDirectory(), *fresh);
            }

            Project&           Owner;
            mutable std::mutex Mutex;
            mutable std::unordered_map<AssetPath, AssetError> Failures;
        };
        return CreateRef<Provider>(*this);
    }

    Ref<const AssetRegistry> Project::GetRuntimeAssetRegistry() const { return m_ProductStore->Snapshot(); }

    // ---- Source file operations -----------------------------------------------

    std::variant<std::monostate, AssetError> Project::MoveSourceAsset(SourceAssetID id, const AssetPath& destination)
    {
        const auto metadata = m_SourceAssetDatabase.FindByID(id);
        if (!metadata.IsValid() || !metadata.Exists)
            return AssetError {AssetErrorCode::NotFound, "Source is unknown or Missing"};
        if (!destination.IsValid() || !AssetScanner::IsDiscoverablePath(destination))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid move destination"};
        if (destination == metadata.Path)
            return std::monostate {};
        if (IsReadOnly(metadata.Path))
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Plugin content is read-only: " + metadata.Path.ToString()};
        const auto      from = SourceFile(metadata);
        if (IsReadOnly(destination))
            return AssetError {AssetErrorCode::InvalidArgument, "Plugin destination is read-only"};
        const auto      to = ResolveSourcePath(destination);
        std::error_code error;
        if (!fs::is_directory(to.parent_path(), error))
            return AssetError {AssetErrorCode::NotFound, "Move destination directory does not exist"};
        if (Exists(to) || Exists(Sidecar(to)) || m_SourceAssetDatabase.Contains(destination))
            return AssetError {AssetErrorCode::DuplicatePath, "Move destination already exists"};

        // The journal lets Open finish a move interrupted between the two renames.
        const auto journal = m_Config.CacheDirectory / "source-move.yaml";
        {
            YAML::Emitter out;
            out << YAML::BeginMap << YAML::Key << "from" << YAML::Value << metadata.Path.ToString() << YAML::Key << "to"
                << YAML::Value << destination.ToString() << YAML::Key << "id" << YAML::Value << id.ToString()
                << YAML::EndMap;
            const std::string      text = out.c_str();
            std::vector<std::byte> bytes(text.size());
            std::memcpy(bytes.data(), text.data(), text.size());
            auto written = WriteProductFile(journal, bytes);
            if (auto* failure = std::get_if<AssetError>(&written))
                return std::move(*failure);
        }
        RenameWithRetry(from, to, error);
        if (!error)
        {
            RenameWithRetry(Sidecar(from), Sidecar(to), error);
            if (error)
            {
                std::error_code rollback;
                RenameWithRetry(to, from, rollback);
                if (rollback)
                    return AssetError {AssetErrorCode::IoError,
                                       "Cannot restore " + from.u8string() + ": " + rollback.message() +
                                           ". The move will be retried."};
            }
        }
        std::error_code cleanup;
        fs::remove(journal, cleanup);
        if (cleanup)
            m_AssetWarnings.emplace_back(AssetErrorCode::IoError, journal.u8string() + ": " + cleanup.message());
        if (error)
            return AssetError {AssetErrorCode::IoError, "Cannot move source: " + error.message()};

        auto changed = m_SourceAssetDatabase.ChangeSourcePath(id, destination);
        if (auto* failure = std::get_if<AssetError>(&changed))
            return std::move(*failure);
        auto cached = SaveSourceCache();
        if (auto* failure = std::get_if<AssetError>(&cached))
            m_AssetWarnings.push_back(std::move(*failure));
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> Project::RecoverInterruptedMove(std::vector<fs::path>& excluded)
    {
        const auto journal = m_Config.CacheDirectory / "source-move.yaml";
        if (!Exists(journal))
            return std::monostate {};
        try
        {
            std::ifstream input(journal);
            const auto    node = YAML::Load(input);
            input.close();
            const AssetPath fromPath(fs::u8path(node["from"].as<std::string>()));
            const AssetPath toPath(fs::u8path(node["to"].as<std::string>()));
            if (!fromPath.IsValid() || !toPath.IsValid())
                throw std::runtime_error("Invalid source paths in " + journal.u8string());
            const auto from  = ResolveSourcePath(fromPath);
            const auto to    = ResolveSourcePath(toPath);
            excluded         = {from, to};
            const bool moved = Exists(to);
            if (!moved && !Exists(from) && !Exists(Sidecar(from)) && !Exists(Sidecar(to)))
            {
                fs::remove(journal);
                excluded.clear();
                return AssetError {AssetErrorCode::NotFound,
                                   "Cleared interrupted move. The source and metadata are gone from both " +
                                       fromPath.ToString() + " and " + toPath.ToString()};
            }
            if (moved == Exists(from) || Exists(Sidecar(from)) == Exists(Sidecar(to)) ||
                (!moved && !Exists(Sidecar(from))) || IsReadOnly(fromPath) || IsReadOnly(toPath))
                throw std::runtime_error("Check the source and .kmeta files for " + fromPath.ToString() + " and " +
                                         toPath.ToString());
            const bool atDestination = Exists(Sidecar(to));
            const auto loaded =
                SourceAssetMetaSerializer::Load(Sidecar(atDestination ? to : from), atDestination ? toPath : fromPath);
            if (const auto* error = std::get_if<AssetError>(&loaded))
                throw std::runtime_error(error->Message);
            const auto expected = node["id"] ? SourceAssetID::FromString(node["id"].as<std::string>()) :
                                               m_SourceAssetDatabase.FindIDByPath(fromPath);
            if (expected.IsValid() && expected != std::get<SourceAssetMetadata>(loaded).sourceAssetID)
                throw std::runtime_error("The source ID changed for " + fromPath.ToString());
            if (moved && !atDestination)
            {
                std::error_code error;
                RenameWithRetry(Sidecar(from), Sidecar(to), error);
                if (error)
                    throw fs::filesystem_error("Recover source settings", Sidecar(from), Sidecar(to), error);
            }
            excluded.clear();
            fs::remove(journal);
            return std::monostate {};
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError,
                               std::string("Cannot recover an interrupted source move: ") + error.what()};
        }
    }

    std::variant<SourceAssetDeletionPlan, AssetError> Project::PlanSourceAssetDeletion(SourceAssetID id) const
    {
        SourceAssetDeletionPlan plan;
        plan.Source = m_SourceAssetDatabase.FindByID(id);
        if (!plan.Source.IsValid())
            return AssetError {AssetErrorCode::NotFound, "Source is unknown"};
        for (SourceAssetID dependent : m_ProductStore->FindDependents(id))
            if (dependent != id)
                plan.Dependents.push_back(m_SourceAssetDatabase.FindByID(dependent));
        return plan;
    }

    std::variant<Ref<const AssetRegistry>, AssetError> Project::DeleteSourceAsset(SourceAssetID id)
    {
        const auto metadata = m_SourceAssetDatabase.FindByID(id);
        if (!metadata.IsValid())
            return AssetError {AssetErrorCode::NotFound, "Source is unknown"};
        // Unpublish first: if deleting the files then fails, the source is rebuilt on demand.
        auto removed = m_ProductStore->RemoveSource(id);
        if (auto* error = std::get_if<AssetError>(&removed))
            return std::move(*error);
        if (IsReadOnly(metadata.Path))
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Plugin content is read-only: " + metadata.Path.ToString()};
        const auto      file = SourceFile(metadata);
        std::error_code error;
        fs::remove(file, error);
        if (!error)
            fs::remove(Sidecar(file), error);
        if (error)
            return AssetError {AssetErrorCode::IoError,
                               "Products were removed but the source file could not be: " + error.message()};
        auto unregistered = m_SourceAssetDatabase.UnregisterSource(id);
        if (auto* failure = std::get_if<AssetError>(&unregistered))
            return std::move(*failure);
        auto cached = SaveSourceCache();
        if (auto* failure = std::get_if<AssetError>(&cached))
            m_AssetWarnings.push_back(std::move(*failure));
        return removed;
    }
} // namespace Kans
