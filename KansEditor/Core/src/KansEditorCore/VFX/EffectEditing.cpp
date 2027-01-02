#include <chrono>
#include <fstream>
#include <regex>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/VFX/Import/VfxImporter.h"
#include "Kans3D/VFX/VfxGpu.h"
#include "KansEditorCore/Assets/AssetFields.h"
#include "KansEditorCore/Panels/VfxPreview.h"
#include "KansEditorCore/Scene/SceneQueries.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "VfxModuleCheck.h"

namespace Kans::SourceEditing
{
    namespace
    {
        using AssetFields::Check;
        namespace fs = std::filesystem;

        YAML::Node Load(const fs::path& file)
        {
            std::ifstream input(file, std::ios::binary);
            Check(bool(input), "Cannot read " + file.u8string());
            return YAML::Load(input);
        }

        template<Kind K>
        YAML::Node Canonical(const YAML::Node& node)
        {
            if constexpr (K == Kind::VfxSystem)
                return Vfx::EncodeSystem(Vfx::DecodeSystem(node));
            if constexpr (K == Kind::VfxEmitter)
                return Vfx::EncodeEmitter(Vfx::DecodeEmitter(node));
            return Vfx::EncodeModule(Vfx::DecodeModule(node));
        }

        template<Kind K>
        YAML::Node Create(const Access& access, const J& args)
        {
            const auto source = args.value("source", "");
            if constexpr (K == Kind::VfxModule)
            {
                auto copy = [](const YAML::Node& node) {
                    return Vfx::EncodeModule(VfxModuleEditing::CopyModule(Vfx::DecodeModule(node)));
                };
                if (source.empty())
                    return Vfx::EncodeModule(VfxModuleEditing::CopyModule({}));
                for (const auto& [id, path] : VfxModuleEditing::BuiltinLibrary())
                    if (path.stem().u8string() == source)
                        return copy(Load(path));
                return copy(YAML::Load(access.Source(access.Resolve(source, "VfxModule"), "VfxModule")));
            }
            Vfx::Emitter emitter;
            emitter.Name = access.File.stem().u8string();
            if (!source.empty())
            {
                if (fs::u8path(source).extension() == ".vfxsystem" && K == Kind::VfxSystem)
                    return Canonical<K>(YAML::Load(access.Source(access.Resolve(source, "VfxSystem"), "VfxSystem")));
                auto path = fs::u8path(source);
                if (path.extension().empty())
                    path += ".vfxemitter";
                if (path == path.filename() && fs::is_regular_file(Vfx::BuiltinModuleRoot() / path))
                    emitter = Vfx::DecodeEmitter(Load(Vfx::BuiltinModuleRoot() / path));
                else
                    emitter = Vfx::DecodeEmitter(
                        YAML::Load(access.Source(access.Resolve(source, "VfxEmitter"), "VfxEmitter")));
            }
            if constexpr (K == Kind::VfxEmitter)
                return Vfx::EncodeEmitter(emitter);
            Vfx::System system;
            if (!source.empty())
                system.Emitters.push_back({SourceAssetID::Generate().ToString(), emitter.Name, true, {}, emitter, {}});
            return Vfx::EncodeSystem(system);
        }

        using Library = std::map<AssetID, fs::path>;
        void ResolveFields(const Access& access, J& model, const Library& library)
        {
            if (model.is_array())
                for (auto& child : model)
                    ResolveFields(access, child, library);
            if (!model.is_object())
                return;
            for (auto& [key, child] : model.items())
            {
                if (!child.is_string())
                {
                    ResolveFields(access, child, library);
                    continue;
                }
                const auto type = VfxReferenceType(key, key == "Asset" ? model.value("Kind", "") : "");
                if (type == AssetType::None)
                    continue;
                const auto text = child.get<std::string>();
                if (text.empty() || text == AssetID {}.ToString())
                    continue;
                if (type == AssetType::Material && text == SixWaySmokeMaterialID().ToString())
                    continue;
                if (type == AssetType::VfxModule)
                {
                    auto found = std::find_if(library.begin(), library.end(), [&](const auto& pair) {
                        return pair.second.stem().u8string() == text || pair.first.ToString() == text;
                    });
                    if (found != library.end())
                    {
                        child = found->first.ToString();
                        continue;
                    }
                }
                child = access.Resolve(text, AssetTypeName(type)).ToString();
            }
        }

        Vfx::CompiledSystem CompileEffect(const Access& access, const Vfx::System& system, const Library& library)
        {
            auto compiled = Vfx::Compile(
                system,
                [&](AssetID id) { return Vfx::DecodeEmitter(YAML::Load(access.Source(id, "VfxEmitter"))); },
                [&](AssetID id) {
                    auto found  = library.find(id);
                    auto module = Vfx::DecodeModule(
                        found == library.end() ? YAML::Load(access.Source(id, "VfxModule")) : Load(found->second));
                    module.Identity = id;
                    return module;
                },
                {},
                [&](AssetID id) {
                    auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
                    Check(assets != nullptr, "Open the asset registry to load meshes");
                    return Checked(assets->Load<MeshAsset>(id))->GetData();
                },
                [&](AssetID id) {
                    auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
                    Check(assets != nullptr, "Open the asset registry to load skeletons");
                    return Checked(assets->Load<SkeletonAsset>(id))->GetData();
                });
            Check(bool(compiled), Vfx::FormatDiagnostics(compiled.Errors));
            return std::move(compiled.Product);
        }

        template<Kind K>
        void Validate(const Access& access, J& model)
        {
            const auto& library = VfxModuleEditing::BuiltinLibrary();
            ResolveFields(access, model, library);
            if constexpr (K == Kind::VfxModule)
            {
                auto resolveNode = [&](J& value) {
                    const auto& nodes = model.at("Nodes");
                    if (std::any_of(
                            nodes.begin(), nodes.end(), [&](const J& node) { return node.at("Guid") == value; }))
                        return;
                    const auto found =
                        AssetFields::Find(model, "Nodes[" + value.get<std::string>() + "]", false, "source");
                    value = found.Value->at("Guid");
                };
                if (model.contains("Links"))
                    for (auto& link : model.at("Links"))
                        for (const auto key : {"From", "To"})
                            resolveNode(link.at(key));
                if (model.contains("ResultNode") && model.at("ResultNode") != "")
                    resolveNode(model.at("ResultNode"));
                const auto module = Vfx::DecodeModule(YAML::Load(model.dump()));
                const auto diagnostics = VfxModuleEditing::TestCompile(
                    module, [&](AssetID id) { return Vfx::DecodeModule(YAML::Load(access.Source(id, "VfxModule"))); });
                for (const auto& issue : diagnostics)
                {
                    if (!issue.Warning)
                        throw std::invalid_argument(issue.Node + " " + issue.Pin + " " + issue.Message);
                    access.Result["notes"].push_back(
                        {{"node", issue.Node}, {"pin", issue.Pin}, {"message", issue.Message}});
                }
                std::set<std::pair<std::string, std::string>> used;
                for (const auto& link : module.Links)
                {
                    auto pin = [&](const std::string& guid, const std::string& name, bool output) {
                        for (const auto& node : module.Nodes)
                            if (node.Guid == guid)
                                for (const auto& p : output ? node.Outputs : node.Inputs)
                                    if (p.Name == name)
                                        return p.Kind;
                        throw std::invalid_argument("Unknown node or pin " + guid + "." + name);
                    };
                    Check(used.emplace(link.To, link.Input).second, "Two links to " + link.To + "." + link.Input);
                    Check(Vfx::CanConvert(pin(link.From, link.Output, true), pin(link.To, link.Input, false)),
                          "Incompatible pins at " + link.To + "." + link.Input);
                }
                return;
            }
            Vfx::System system;
            if constexpr (K == Kind::VfxEmitter)
            {
                auto emitter = Vfx::DecodeEmitter(YAML::Load(model.dump()));
                system.Emitters.push_back({"preview", "Preview", true, {}, emitter, {}});
            }
            else
                system = Vfx::DecodeSystem(YAML::Load(model.dump()));
            CompileEffect(access, system, library);
        }

        void Preview(const Access& access, const std::string& op, const J& args, const J& model, J& result)
        {
            auto validTime = [](double time) {
                Check(std::isfinite(time) && time >= 0 && time <= 60,
                      "Choose a time from 0 to 60 seconds for an effect preview");
            };
            if (op == "capture")
                for (double time : args.value("times", std::vector<double> {1}))
                    validTime(time);
            else
                validTime(args.value("duration", 1.));
            auto                system = Vfx::DecodeSystem(YAML::Load(model.dump()));
            VfxPreview::Session preview;
            const auto&         library = VfxModuleEditing::BuiltinLibrary();
            auto                product = CompileEffect(access, system, library);
            bool                gpu     = false;
            for (auto& emitter : product.Emitters)
            {
                emitter.Settings.Deterministic = true;
                gpu |= emitter.Settings.Target == Vfx::SimTarget::GPU;
            }
            std::shared_ptr<RenderHardware::Device> device;
            if (gpu || op == "capture")
            {
                Check(bool(access.Tools.PreviewDevice), "No preview device");
                device = access.Tools.PreviewDevice();
                Check(bool(device), "No preview device");
                preview.GetScene()->GetVfxWorld().SetPrewarmDevice(device);
            }
            auto flush = [&] {
                if (!gpu || !preview.Instance())
                    return;
                preview.Instance()->FlushSimulation(*device);
                for (auto& emitter : preview.Instance()->Emitters())
                    if (emitter.GPU)
                        emitter.GPU->Poll(emitter);
            };
            if (!preview.SetProduct(std::move(product)))
                throw std::invalid_argument(preview.OutdatedReason());
            preview.Pause();
            result["seed"] = system.Seed;
            if (op == "capture")
            {
                auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
                Check(assets != nullptr, "Open the asset registry before rendering");
                const auto times = args.value("times", std::vector<double> {1});
                Check(!times.empty() && times.size() <= 8, "Choose one to eight picture times");
                const auto size = args.value("size", "256x256");
                Check(std::regex_match(size, std::regex("[1-9][0-9]{0,3}x[1-9][0-9]{0,3}")) &&
                          std::stoul(size) <= 8192 && std::stoul(size.substr(size.find('x') + 1)) <= 8192,
                      "Choose a size from 1x1 to 8192x8192");
                const auto file  = fs::absolute(fs::u8path(args.value("out", "effect.png")));
                auto&      scene = *preview.GetScene();
                preview.SetSun(true, glm::vec3(.4f, -.76f, -.5f));
                auto environment            = scene.GetEnvironmentSettings();
                environment.ShowSkybox      = false;
                environment.BackgroundColor = {.08f, .08f, .08f};
                scene.SetEnvironmentSettings(environment);
                auto camera = scene.CreateEntity("Preview");
                camera.AddComponent<CameraComponent>().SceneCamera.SetPerspectve(glm::radians(45.f), 0.01f, 10000.f);
                std::vector<J> requests;
                for (double time : times)
                {
                    auto output = file;
                    if (times.size() > 1)
                        output = file.parent_path() /
                                 fs::u8path(file.stem().u8string() + "-" + std::to_string(requests.size()) + ".png");
                    requests.push_back({{"snapshotOnly", true},
                                        {"time", 0},
                                        {"snapshotTime", time},
                                        {"frames", 1},
                                        {"quality", "low"},
                                        {"size", size},
                                        {"camera", std::to_string(uint64_t(camera.GetUUID()))},
                                        {"out", output.generic_u8string()}});
                }
                SceneQueries::CheckPictureFiles(requests);
                // Keep the renderer and its compiled pipelines for the whole set of pictures.
                const auto cache = Renderer::Acquire(device)->AcquireAssetCache(*assets);
                for (auto& request : requests)
                {
                    const double time = request.at("snapshotTime");
                    preview.SetDuration(std::max(1., time));
                    preview.Seek(time);
                    flush();
                    const auto bounds   = preview.FocusBounds();
                    const auto center   = bounds.IsValid() ? bounds.Center() : glm::vec3(0);
                    const auto distance = bounds.IsValid() ? std::max(1.f, bounds.Radius() * 3.f) : 5.f;
                    request["view"]     = {{"position", {center.x, center.y, center.z + distance}},
                                           {"target", {center.x, center.y, center.z}}};
                    auto picture = SceneQueries::Render(scene, *assets, request, device, bool(access.Tools.Panel));
                    Check(picture.contains("path"), picture.dump());
                    result["pictures"].push_back({{"time", time}, {"path", picture.at("path")}});
                }
                return;
            }
            Check(op == "explain", "Use explain or capture for an effect");
            const auto duration = args.value("duration", 1.);
            Check(duration > 0, "Choose a positive duration");
            const auto frames = std::max(uint64_t(1), uint64_t(std::round(duration / preview.FixedStep())));
            using Clock       = std::chrono::steady_clock;
            const auto start  = Clock::now();
            for (uint64_t i = 0; i < frames; ++i)
                preview.StepFrame();
            flush();
            result[gpu ? "simulationMillisecondsPerFrame" : "cpuMillisecondsPerFrame"] =
                std::chrono::duration<double, std::milli>(Clock::now() - start).count() / frames;
            result["frames"]   = frames;
            result["seconds"]  = preview.Time();
            result["emitters"] = J::array();
            size_t i           = 0;
            for (const auto& stats : preview.Stats())
            {
                const auto& emitter = preview.Instance()->Emitters().at(i++);
                Check(stats.Failure.empty(), stats.Failure);
                J modules = J::array();
                for (const auto& [stage, stack] : emitter.Compiled->Settings.Stages)
                    if (stage == Vfx::Stage::EmitterSpawn || stage == Vfx::Stage::EmitterUpdate ||
                        stage == Vfx::Stage::ParticleSpawn)
                        for (const auto& use : stack)
                            if (use.Enabled)
                            {
                                auto found = library.find(use.Script);
                                modules.push_back(found == library.end() ? use.Script.ToString() :
                                                                           found->second.stem().u8string());
                            }
                J limits = J::array();
                if (emitter.Dropped)
                    limits.push_back("Particle capacity");
                if (emitter.EventsDropped)
                    limits.push_back("Event capacity");
                if (emitter.HiddenByDistance)
                    limits.push_back("Cull distance");
                result["emitters"].push_back({{"name", stats.Name},
                                              {"limitsHit", std::move(limits)},
                                              {"eventChannelsOverCapacity", emitter.WarnedChannels},
                                              {"spawnModules", std::move(modules)},
                                              {"alive", stats.Count},
                                              {"capacity", stats.Capacity},
                                              {"spawned", emitter.TotalSpawned},
                                              {"dropped", emitter.Dropped},
                                              {"eventsDropped", emitter.EventsDropped},
                                              {"distanceCulled", emitter.HiddenByDistance},
                                              {"gpu", stats.Gpu},
                                              {"bytes", stats.MemoryBytes}});
            }
        }

        template<Kind K>
        const Codec& Adapter()
        {
            static const Codec codec {
                [](const std::string& text) { return YAML::Dump(Canonical<K>(YAML::Load(text))) + "\n"; },
                Create<K>,
                Validate<K>,
                K == Kind::VfxSystem ? Preview : nullptr};
            return codec;
        }
    } // namespace

    const Codec& Effect(Kind kind)
    {
        switch (kind)
        {
            case Kind::VectorField: {
                static const Codec field {
                    [](const std::string& text) {
                        return YAML::Dump(Vfx::EncodeVectorField(Vfx::DecodeVectorField(YAML::Load(text)))) + "\n";
                    },
                    [](const Access&, const J&) { return Vfx::EncodeVectorField({}); },
                    [](const Access&, J& model) {
                        if (model.value("Source", "") == "File")
                            model.erase("Bake");
                        else if (model.value("Source", "") == "Bake")
                            model.erase("File");
                    }};
                return field;
            }
            case Kind::VfxSystem:
                return Adapter<Kind::VfxSystem>();
            case Kind::VfxEmitter:
                return Adapter<Kind::VfxEmitter>();
            case Kind::VfxModule:
                return Adapter<Kind::VfxModule>();
            default:
                throw std::invalid_argument("Unknown effect kind");
        }
    }
} // namespace Kans::SourceEditing
