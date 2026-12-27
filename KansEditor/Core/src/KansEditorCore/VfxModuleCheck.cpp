#include "VfxModuleCheck.h"
#include <fstream>
#include <mutex>

namespace Kans::VfxModuleEditing
{
    namespace fs = std::filesystem;
    using Vfx::Module;
    using Vfx::Type;
    const std::map<AssetID, fs::path>& BuiltinLibrary()
    {
        // Only cache installation paths. Individual modules are read again for each compile.
        static std::mutex                                      lock;
        static std::map<fs::path, std::map<AssetID, fs::path>> cache;
        std::lock_guard<std::mutex>                            guard(lock);
        const auto                                             root = Vfx::BuiltinModuleRoot();
        auto                                                   at   = cache.find(root);
        if (at == cache.end())
            at = cache.emplace(root, Vfx::FindBuiltinModules()).first;
        return at->second;
    }

    Vfx::Value DefaultPinValue(Type t)
    {
        return t == Type::Int  ? Vfx::Value::Int(0) :
               t == Type::Bool ? Vfx::Value::Bool(false) :
                                 Vfx::Value::Vector({}, t);
    }
    bool IsGridOp(const std::string& op) { return op.rfind("Grid", 0) == 0; }
    bool IsEventOp(const std::string& op)
    {
        return op == "WriteEvent" || op == "ParticleCount" || op == "ReadAttribute" || op == "ReadAttributeByID";
    }
    // The data interface a node bound by name reads, or empty.
    std::string InterfaceKind(const std::string& op)
    {
        if (IsGridOp(op))
            return "Grid";
        if (Vfx::IsVectorFieldOperation(op))
            return "VectorField";
        if (Vfx::IsMeshOperation(op))
            return "Mesh";
        if (op == "Sample")
            return "Curve";
        if (IsEventOp(op))
            return "Events";
        if (op == "SampleForceFields")
            return "ForceFields";
        return {};
    }
    const Vfx::Node* FindNode(const Module& m, const std::string& guid)
    {
        for (const auto& n : m.Nodes)
            if (n.Guid == guid)
                return &n;
        return nullptr;
    }

    // ---------------------------------------------------------------------- module test compile

    std::vector<Diagnostic> TestCompile(const Module& source, const Vfx::ModuleResolver& resolve)
    {
        using namespace Vfx;
        Module module = source;
        if (!module.Identity.IsValid())
            module.Identity = AssetID(SourceAssetID::FromString("7e57000000000001"), 1);
        // The first allowed stage; event handler modules are tested in ParticleUpdate.
        int stage = -1;
        for (int s : {0, 1, 2, 3, 4, 5, 7})
            if (module.AllowedStages & (1u << s))
            {
                stage = s;
                break;
            }
        if (stage < 0)
            stage = int(Stage::ParticleUpdate);
        bool gpu = false, gridIteration = false;
        for (const auto& n : module.Nodes)
        {
            gpu = gpu || n.Op == "CustomGLSL" || IsGridOp(n.Op) || n.Op == "MainLightDirection" ||
                  n.Op == "ColliderVelocity" || n.Parameter == "Engine.MainLightDirection";
            gridIteration =
                gridIteration || n.Op == "GridSet" || n.Op == "GridLightMarch" || n.Parameter == "Grid.ExecutionIndex";
        }

        Emitter emitter;
        emitter.Name   = "ModuleTest";
        emitter.Target = gpu ? SimTarget::GPU : SimTarget::CPU;
        ModuleUse use;
        use.Guid   = "module-test";
        use.Script = module.Identity;

        // Bind data interfaces for inputs that ops read by name. Each grid input gets its own
        // attribute, typed by the nodes that read or write it without naming one.
        InterfaceBinding grid;
        grid.Kind            = "Grid3D";
        grid.Resolution      = glm::uvec3(8);
        grid.WorldBounds     = glm::vec3(1);
        const auto attribute = [&](const std::string& name, Type kind) {
            if (std::none_of(grid.GridAttributes.begin(), grid.GridAttributes.end(), [&](const auto& a) {
                    return a.Name == name;
                }))
                grid.GridAttributes.push_back({name, kind});
        };
        const auto valueOp = [](const std::string& op) {
            return op == "GridGet" || op == "GridSet" || op == "GridSample" || op == "GridLightMarch" ||
                   op == "GridAddFloat";
        };
        for (const auto& n : module.Nodes)
            if (IsGridOp(n.Op) && !n.Code.empty())
                attribute(n.Code, n.Op == "GridAddFloat" ? Type::Vec4 : n.Kind);
        std::map<std::string, std::string> gridChannels;
        for (const auto& p : module.Inputs)
        {
            std::optional<Type> kind;
            bool                grid3 = false;
            for (const auto& n : module.Nodes)
                if (n.Parameter == p.Name && IsGridOp(n.Op))
                {
                    grid3 = true;
                    if (n.Code.empty() && valueOp(n.Op) && !kind)
                        kind = n.Op == "GridAddFloat" ? Type::Vec4 : n.Op == "GridLightMarch" ? Type::Float : n.Kind;
                }
            if (!grid3)
                continue;
            const auto name = "Test" + p.Name.substr(p.Name.find('.') + 1);
            attribute(name, kind.value_or(Type::Float));
            gridChannels[p.Name] = name;
        }
        bool usesGrid = false, reader = false;
        for (const auto& p : module.Inputs)
        {
            std::string kind, op;
            for (const auto& n : module.Nodes)
                if (n.Parameter == p.Name && n.Op != "Input" && InterfaceKind(n.Op).size())
                    kind = InterfaceKind(n.Op), op = n.Op;
            Input      input;
            const bool read = std::any_of(module.Nodes.begin(), module.Nodes.end(), [&](const Node& n) {
                return n.Op == "Input" && n.Parameter == p.Name;
            });
            if (kind.empty() || read)
                continue; // Inputs read as values keep their literal default.
            input.Kind = InputKind::DataInterface;
            auto& b    = input.Interface;
            if (kind == "Grid")
            {
                b.Kind    = "Grid3D";
                b.Source  = "Emitter.TestGrid";
                b.Channel = gridChannels[p.Name];
                usesGrid  = true;
            }
            else if (kind == "VectorField")
            {
                try
                {
                    b = ImportVectorField(VectorFieldSource {}, {});
                }
                catch (const std::exception&)
                {
                    b.Kind = "VectorField";
                }
            }
            else if (kind == "Mesh")
            {
                bool skeletal = false;
                for (const auto& n : module.Nodes)
                    skeletal = skeletal || (n.Parameter == p.Name && (n.Op == "SampleSkinnedTriangle" ||
                                                                      n.Op.find("Bone") != std::string::npos));
                b.Kind   = skeletal ? "SkeletalMesh" : "StaticMesh";
                b.Source = "Owner";
            }
            else if (kind == "Curve")
            {
                const Node* sample = nullptr;
                for (const auto& n : module.Nodes)
                    if (n.Parameter == p.Name && n.Op == "Sample")
                        sample = &n;
                const bool texture = sample && !sample->Inputs.empty() && sample->Inputs[0].Kind == Type::Vec2;
                b.Kind = texture ? "Texture2D" : sample && sample->Kind == Type::Color ? "Gradient" : "Curve";
                if (texture)
                    b.Width = b.Height = 1, b.Values = {glm::vec4(1)};
                else
                    b.Times = {0, 1}, b.Values = {glm::vec4(0), glm::vec4(1)};
            }
            else if (kind == "Events")
            {
                std::string channel = "Test";
                for (const auto& n : module.Nodes)
                    if (n.Parameter == p.Name && !n.Interface.Channel.empty())
                        channel = n.Interface.Channel;
                b.Kind    = op == "WriteEvent" ? "Events" : "EmitterParticles";
                b.Channel = channel;
                if (op == "WriteEvent")
                {
                    if (std::none_of(emitter.Channels.begin(), emitter.Channels.end(), [&](const auto& c) {
                            return c.Name == channel;
                        }))
                        emitter.Channels.push_back(
                            {channel, module.EventLayouts.empty() ? channel : module.EventLayouts.front().Name, 64});
                }
                else
                {
                    b.SourceEmitter = "module-test-source";
                    reader          = true;
                }
            }
            else if (kind == "ForceFields")
                b.Kind = "ForceFields";
            use.Inputs[p.Name] = input;
        }
        if (grid.GridAttributes.empty())
            grid.GridAttributes.push_back({"Value", Type::Float});
        if (usesGrid || gridIteration)
        {
            emitter.Target                             = SimTarget::GPU;
            emitter.DataInterfaces["Emitter.TestGrid"] = grid;
        }
        // Event writers declared on nodes rather than inputs.
        for (const auto& n : module.Nodes)
            if (n.Op == "WriteEvent" && !n.Interface.Channel.empty() &&
                std::none_of(emitter.Channels.begin(), emitter.Channels.end(), [&](const auto& c) {
                    return c.Name == n.Interface.Channel;
                }))
                emitter.Channels.push_back(
                    {n.Interface.Channel,
                     module.EventLayouts.empty() ? n.Interface.Channel : module.EventLayouts.front().Name,
                     64});

        // Functions and dynamic inputs are tested through a wrapper module that calls them.
        Module wrapper;
        bool   wrapped = module.ScriptUsage != Usage::Module;
        if (wrapped)
        {
            wrapper.Identity      = AssetID(SourceAssetID::FromString("7e57000000000002"), 1);
            wrapper.AllowedStages = 1u << stage;
            Type result           = Type::Float;
            if (const auto* r = FindNode(module, module.ResultNode))
                for (const auto& o : r->Outputs)
                    if (o.Name == module.ResultPin)
                        result = o.Kind;
            Node value;
            value.Guid    = "value";
            value.Kind    = result;
            value.Outputs = {{"Value", result, {}}};
            if (module.ScriptUsage == Usage::Function)
            {
                value.Op       = "Call";
                value.Function = module.Identity;
                for (const auto& p : module.Inputs)
                    value.Inputs.push_back(
                        {p.Name, p.Kind, p.Default ? p.Default : std::optional<Value>(DefaultPinValue(p.Kind))});
            }
            else
            {
                value.Op        = "Input";
                value.Parameter = "Module.Test";
                wrapper.Inputs.push_back({"Module.Test", result, DefaultPinValue(result), {}, {}});
                Input dynamic;
                dynamic.Kind   = InputKind::DynamicInput;
                dynamic.Script = module.Identity;
                dynamic.Inputs = use.Inputs;
                use.Inputs     = {{"Module.Test", dynamic}};
            }
            Node set;
            set.Guid      = "set";
            set.Op        = "Set";
            set.Kind      = result;
            set.Parameter = "Transient.ModuleTest";
            set.Inputs    = {{"Value", result, {}}};
            set.Outputs   = {{"Value", result, {}}};
            wrapper.Nodes = {value, set};
            wrapper.Links = {{"value", "Value", "set", "Value"}};
            use.Script    = wrapper.Identity;
        }

        System system;
        if (stage <= int(Stage::SystemUpdate))
            system.Stages[Stage(stage)] = {use};
        else if (stage == int(Stage::SimulationStage))
        {
            SimulationStage s;
            s.Guid    = "stage";
            s.Name    = "ModuleTest";
            s.Modules = {use};
            if (gridIteration)
            {
                s.Source        = IterationSource::DataInterface;
                s.DataInterface = "Emitter.TestGrid";
            }
            emitter.SimulationStages.push_back(s);
        }
        else
            emitter.Stages[Stage(stage)] = {use};
        if (stage <= int(Stage::SystemUpdate) || emitter.Stages.empty())
            emitter.Stages[Stage::ParticleUpdate] = {};
        EmitterHandle handle;
        handle.Guid   = "module-test-emitter";
        handle.Name   = emitter.Name;
        handle.Inline = emitter;
        system.Emitters.push_back(handle);
        if (reader)
        {
            // Particle readers need another emitter to read.
            EmitterHandle other;
            other.Guid                                  = "module-test-source";
            other.Name                                  = "Source";
            other.Inline                                = Emitter {};
            other.Inline->Name                          = "Source";
            other.Inline->Target                        = emitter.Target;
            other.Inline->Stages[Stage::ParticleUpdate] = {};
            system.Emitters.push_back(other);
        }

        const auto modules = [&](AssetID id) -> Module {
            if (id == module.Identity)
                return module;
            if (wrapped && id == wrapper.Identity)
                return wrapper;
            const auto& builtins = BuiltinLibrary();
            if (auto at = builtins.find(id); at != builtins.end())
            {
                std::ifstream input(at->second, std::ios::binary);
                if (!input)
                    throw std::invalid_argument("Cannot load " + at->second.u8string());
                return DecodeModule(YAML::Load(input));
            }
            if (resolve)
                return resolve(id);
            throw std::invalid_argument("Missing script " + id.ToString());
        };
        std::vector<Diagnostic> r;
        try
        {
            auto result = Compile(
                system,
                [](AssetID id) -> Emitter { throw std::invalid_argument("Missing emitter " + id.ToString()); },
                modules);
            for (const auto& e : result.Errors)
            {
                const bool own = e.Asset == module.Identity;
                r.push_back({own ? e.Node : std::string(), e.Pin, e.Message, false});
            }
        }
        catch (const std::exception& e)
        {
            r.push_back({"", "", e.what(), false});
        }
        return r;
    }

} // namespace Kans::VfxModuleEditing
