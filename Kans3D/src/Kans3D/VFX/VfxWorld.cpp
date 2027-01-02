#include "kspch.h"
#include "VfxWorld.h"
#include "Kans3D/Renderer/Geometry/OcclusionMap.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include <glm/gtx/matrix_decompose.hpp>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Features/ParticleRenderFeature.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Scene/Entity.h"
#include "VfxGpu.h"
namespace Kans::Vfx
{
    namespace
    {
        void Initialize(ParameterMap& p, const Program& program)
        {
            for (const auto& v : program.Parameters)
                if (!p.count(v.Name))
                    p[v.Name] = v.Default.value_or(Value::Vector({}, v.Kind));
        }
        void Run(const std::map<Stage, Program>& programs, Stage stage, ParameterMap& p, const ExecutionContext& c)
        {
            auto i = programs.find(stage);
            if (i != programs.end())
            {
                for (auto at = p.begin(); at != p.end();)
                    if (at->first.rfind("Transient.", 0) == 0)
                        at = p.erase(at);
                    else
                        ++at;
                Initialize(p, i->second);
                Execute(i->second, p, c);
            }
        }
        void EngineValues(ParameterMap&    p,
                          float            dt,
                          float            time,
                          const glm::mat4& owner,
                          glm::vec3        camera,
                          glm::vec3        velocity)
        {
            p["Engine.DeltaTime"]      = Value::Float(dt);
            p["Engine.Time"]           = Value::Float(time);
            p["Engine.Owner.Position"] = Value::Vector(glm::vec4(owner[3]), Type::Position);
            glm::vec3 scale, position, skew;
            glm::vec4 perspective;
            glm::quat q;
            glm::decompose(owner, scale, q, position, skew, perspective);
            p["Engine.Owner.Rotation"]  = Value::Vector({q.x, q.y, q.z, q.w}, Type::Quat);
            p["Engine.Owner.Scale"]     = Value::Vector(glm::vec4(scale, 0), Type::Vec3);
            p["Engine.Owner.Velocity"]  = Value::Vector(glm::vec4(velocity, 0), Type::Vec3);
            p["Engine.Camera.Position"] = Value::Vector(glm::vec4(camera, 0), Type::Position);
        }
        uint32_t AttributeIndex(const CompiledEmitter& e, const std::string& name)
        {
            for (uint32_t i = 0; i < e.Attributes.size(); ++i)
                if (e.Attributes[i].Name == name)
                    return i;
            throw std::invalid_argument("Unknown VFX attribute: " + name);
        }
    } // namespace
    EmitterInstance::EmitterInstance(const CompiledEmitter& e) : Compiled(&e)
    {
        if (e.Settings.Target == SimTarget::CPU)
        {
            for (const auto& a : e.Attributes)
                Attributes.emplace_back(e.Settings.Capacity, a.Default);
            for (uint32_t i = e.Settings.Capacity; i > 0; --i)
                Free.push_back(i - 1);
        }
        for (const auto& p : e.Settings.Parameters)
            Parameters[p.Name] = p.Default.value_or(Value::Vector({}, p.Kind));
        for (const auto& channel : e.Settings.Channels)
            Events[channel.Name] = {};
        for (const auto& [name, p] : BuiltinParameters())
            if (name.rfind("Emitter.", 0) == 0)
                Parameters[name] = *p.Default;
    }
    EmitterInstance::~EmitterInstance() = default;
    void EmitterInstance::Fail(const std::string& message)
    {
        if (!Failure.empty())
            return;
        Failure = message;
        Pending.clear();
        Alive.clear();
        for (auto& [name, events] : Events)
            events.clear();
        ParticleCount = PendingBurst = 0;
        TickMilliseconds             = 0;
        // GPU resources can still be referenced by this frame's graph recorders.
        if (Log::GetCoreLogger())
            CORE_ERROR("VFX emitter '{}': {}", Compiled->Settings.Name, Failure);
    }
    void EmitterInstance::ReportDrops(const std::string& channel, uint32_t count)
    {
        EventsDropped += count;
        if (!count || !WarnedChannels.insert(channel).second)
            return;
        auto message = Compiled->Settings.Name + " dropped " + std::to_string(count) +
                       " events because the " + channel + " channel is full.";
        if (WarningSink && *WarningSink)
            (*WarningSink)(message);
        else if (Log::GetCoreLogger())
            CORE_WARN("{}", message);
    }
    void EmitterInstance::Reset()
    {
        Parameters.clear();
        for (const auto& p : Compiled->Settings.Parameters)
            Parameters[p.Name] = p.Default.value_or(Value::Vector({}, p.Kind));
        for (const auto& [name, p] : BuiltinParameters())
            if (name.rfind("Emitter.", 0) == 0)
                Parameters[name] = *p.Default;
        Alive.clear();
        Free.clear();
        for (size_t a = 0; a < Attributes.size(); ++a)
            std::fill(Attributes[a].begin(), Attributes[a].end(), Compiled->Attributes[a].Default);
        if (Compiled->Settings.Target == SimTarget::CPU)
            for (uint32_t i = Compiled->Settings.Capacity; i > 0; --i)
                Free.push_back(i - 1);
        for (auto& [name, events] : Events)
            events.clear();
        Pending.clear();
        NextID = PendingBurst = ParticleCount = 0;
        Dropped = TotalSpawned = EventsDropped = SpawnRevision = ReadbackSpawnRevision = 0;
        HasReadback = HiddenByDistance = false;
        DynamicBounds                  = {};
        SpriteRadius                   = 0;
        if (GPU)
            GPU->Reset();
    }
    EmitterInstance::EmitterInstance(EmitterInstance&&) noexcept            = default;
    EmitterInstance& EmitterInstance::operator=(EmitterInstance&&) noexcept = default;
    Value            EmitterInstance::Read(const std::string& n, uint32_t slot) const
    {
        return Attributes.at(AttributeIndex(*Compiled, n)).at(slot);
    }
    glm::vec3 EmitterInstance::WorldPosition(uint32_t slot, const glm::mat4& owner) const
    {
        auto p = glm::vec3(Read("Particles.Position", slot).Data);
        return Compiled->Settings.SimulationSpace == Space::Local ? glm::vec3(owner * glm::vec4(p, 1)) : p;
    }
    SystemInstance::SystemInstance(Ref<const VfxSystemAsset>      a,
                                   const ParticleSystemComponent& c,
                                   const glm::mat4&               initialOwner,
                                   MeshSourceResolver             meshSources) :
        m_MeshSources(std::move(meshSources)), m_Asset(std::move(a)),
        m_Seed(c.RandomSeed     ? Hash(uint32_t(uint64_t(UUID {}))) :
               c.SeedOverride ? Hash(m_Asset->GetData().Settings.Seed ^ Hash(*c.SeedOverride)) :
                                m_Asset->GetData().Settings.Seed)
    {
        Prewarm     = c.Prewarm;
        m_Owner     = initialOwner;
        FixedBounds = c.FixedBounds ? c.FixedBounds : m_Asset->GetData().Settings.FixedBounds;
        TimeScale   = c.TimeScale;
        if (c.FieldLayer > 31)
            throw std::invalid_argument("Invalid particle field layer");
        FieldLayer    = c.FieldLayer;
        CollisionMask = c.CollisionMask;
        if (!std::isfinite(TimeScale) || TimeScale < 0)
            throw std::invalid_argument("VFX time scale must be finite and nonnegative");
        for (const auto& p : m_Asset->GetData().Settings.UserParameters)
        {
            if (!p.Default)
                throw std::invalid_argument("User parameter needs default: " + p.Name);
            m_Parameters[p.Name] = *p.Default;
        }
        for (const auto& [name, value] : c.UserParameters)
            Set(name, value);
        Reset();
        if (c.AutoActivate)
            Activate(false);
    }
    SystemInstance::~SystemInstance() = default;
    void SystemInstance::Reset()
    {
        m_MeshStates.clear();
        m_WarmupTicks = 0;
        m_Entropy = Hash(uint32_t(uint64_t(UUID {})));
        m_Time    = 0;
        for (auto i = m_Parameters.begin(); i != m_Parameters.end();)
            if (i->first.rfind("User.", 0) != 0)
                i = m_Parameters.erase(i);
            else
                ++i;
        for (const auto& [name, p] : BuiltinParameters())
            if (name.rfind("System.", 0) == 0)
                m_Parameters[name] = *p.Default;
        ExecutionContext c {m_Seed, 0, 0, m_Owner};
        EngineValues(m_Parameters, 0, 0, m_Owner, {}, {});
        Run(m_Asset->GetData().Programs, Stage::SystemSpawn, m_Parameters, c);
        for (const auto& e : m_Asset->GetData().Emitters)
        {
            if (c.EmitterIndex >= m_Emitters.size())
                m_Emitters.emplace_back(e);
            else
                m_Emitters[c.EmitterIndex].Reset();
            auto& instance = m_Emitters[c.EmitterIndex];
            c.Seed         = e.Settings.Deterministic ? m_Seed : Hash(m_Seed ^ m_Entropy);
            auto p         = m_Parameters;
            p.insert(instance.Parameters.begin(), instance.Parameters.end());
            Run(e.Programs, Stage::EmitterSpawn, p, c);
            for (const auto& [name, v] : p)
                if (name.rfind("Emitter.", 0) == 0)
                    instance.Parameters[name] = v;
            ++c.EmitterIndex;
        }
        for (auto& e : m_Emitters)
        {
            e.Siblings = &m_Emitters;
            e.WarningSink = &RuntimeWarning;
        }
    }
    // Keep the whole system on the same tick, including event sources and their receivers.
    bool SystemInstance::PrepareStep()
    {
        static constexpr size_t batchSize = 256;
        auto                    full      = std::find_if(
            m_Emitters.begin(), m_Emitters.end(), [](const auto& e) { return e.Pending.size() >= batchSize; });
        if (full == m_Emitters.end())
            return true;

        auto shared = m_World ? m_World->m_PrewarmDevice.lock() : nullptr;
        if (!shared)
            shared = RenderHardware::FindSharedDevice();
        auto* device = full->GPU ? &full->GPU->Device : shared.get();
        if (!device)
        {
            if (!m_GpuWaitWarned)
            {
                auto message = "Particle system " + m_Asset->assetID.ToString() +
                               " is waiting for a GPU. Simulation will resume when it is drawn.";
                if (RuntimeWarning)
                    RuntimeWarning(message);
                else if (Log::GetCoreLogger())
                    CORE_WARN("{}", message);
                m_GpuWaitWarned = true;
            }
            return false;
        }
        try
        {
            FlushSimulation(*device);
        }
        catch (const std::exception& error)
        {
            for (auto& e : m_Emitters)
                if (e.Compiled->Settings.Target == SimTarget::GPU)
                    e.Fail(std::string("Could not run particle simulation on the GPU. ") + error.what());
        }
        return true;
    }
    void SystemInstance::FlushSimulation(RenderHardware::Device& device)
    {
        RenderGraph graph;
        auto        programs = m_World ? m_World->GetPrewarmedPrograms(*m_Asset, device) : nullptr;
        GpuEmitter::AddSystemPasses(graph, *this, device, programs);
        graph.Compile();
        TransientTexturePool textures;
        graph.Execute(device, textures);
        // Standalone submissions have no frame retirement to release their resources.
        device.WaitIdle();
    }
    // A float tick can round up by half an ulp. Its error accumulates over the requested duration.
    static double WholeTicks(double seconds, float tick)
    {
        const double ticks     = seconds / tick;
        const double tolerance = std::max(1e-6, ticks * std::numeric_limits<float>::epsilon() * .5);
        return std::floor(ticks + tolerance);
    }
    void SystemInstance::Activate(bool reset)
    {
        if (reset)
            Reset();
        m_Spawning = true;
        m_Paused   = false;
        if (m_Time == 0 && Prewarm)
        {
            const auto& s = m_Asset->GetData().Settings;
            m_WarmupTicks = uint32_t(WholeTicks(s.WarmupTime, s.WarmupTickDelta));
            Warmup();
        }
    }
    void SystemInstance::Warmup()
    {
        while (m_WarmupTicks && PrepareStep())
        {
            Step(m_Asset->GetData().Settings.WarmupTickDelta, m_Owner, {});
            --m_WarmupTicks;
        }
    }
    void SystemInstance::DeactivateImmediate()
    {
        m_Spawning = false;
        Reset();
    }
    bool SystemInstance::IsComplete() const
    {
        // Retain failed instances for diagnostics and asset-change retries, including AutoDestroy systems.
        for (const auto& e : m_Emitters)
            if (!e.Failure.empty())
                return false;
        if (m_Spawning && m_Parameters.at("System.ExecutionState").Integer < 2)
        {
            for (const auto& e : m_Emitters)
            {
                auto state = e.Parameters.find("Emitter.ExecutionState");
                if (state == e.Parameters.end() || state->second.Integer < 2)
                    return false;
            }
        }
        for (const auto& e : m_Emitters)
            if (e.PendingBurst || GpuEmitter::HasDrawWork(e))
                return false;
        return true;
    }
    void SystemInstance::Set(const std::string& name, const Value& value)
    {
        const auto& p  = m_Asset->GetData().Settings.UserParameters;
        auto        at = std::find_if(p.begin(), p.end(), [&](const auto& x) { return x.Name == name; });
        if (at == p.end())
            throw std::invalid_argument("Unknown VFX user parameter: " + name);
        if (at->Kind != value.Kind)
            throw std::invalid_argument("VFX user parameter type mismatch: " + name);
        if (value.Kind != Type::Int && value.Kind != Type::Bool && value.Kind != Type::Texture)
            for (uint32_t i = 0; i < Components(value.Kind); ++i)
                if (!std::isfinite(value.Data[i]))
                    throw std::invalid_argument("Non-finite VFX user parameter: " + name);
        m_Parameters[name] = value;
    }
    Bounds SystemInstance::ParticleBounds(const EmitterInstance& e) const
    {
        const auto& settings = e.Compiled->Settings;
        // A previous burst's bounds cannot cull particles spawned since that readback.
        Bounds bounds =
            settings.FixedBounds.value_or(e.ReadbackSpawnRevision == e.SpawnRevision ? e.DynamicBounds : Bounds {});
        if (settings.SimulationSpace == Vfx::Space::Local)
            bounds = bounds.Transformed(OwnerTransform());
        if (!settings.FixedBounds && !FixedBounds && bounds.IsValid())
        {
            float radius = e.SpriteRadius;
            if (settings.SimulationSpace == Vfx::Space::Local)
            {
                auto owner = OwnerTransform();
                radius *= std::max({glm::length(glm::vec3(owner[0])),
                                    glm::length(glm::vec3(owner[1])),
                                    glm::length(glm::vec3(owner[2]))});
            }
            bounds.Min -= glm::vec3(radius);
            bounds.Max += glm::vec3(radius);
        }
        if (FixedBounds)
            bounds = FixedBounds->Transformed(OwnerTransform());
        return bounds;
    }
    void SystemInstance::SetTexture(const std::string& name, AssetID texture)
    {
        const bool  qualified    = name.rfind("User.", 0) == 0;
        const auto  key          = qualified ? name : "User." + name;
        const auto& declarations = m_Asset->GetData().Settings.UserParameters;
        auto        entry =
            std::find_if(declarations.begin(), declarations.end(), [&](const auto& p) { return p.Name == key; });
        if (entry != declarations.end() || qualified)
        {
            if (entry != declarations.end() && entry->Kind != Type::Texture)
                throw std::invalid_argument("VFX user parameter type mismatch: " + key);
            Set(key, texture.IsValid() || entry == declarations.end() ? Value::Picture(texture) : *entry->Default);
        }
        // Bare sampler names are also supported for materials on existing effects.
        else if (texture.IsValid())
            m_Parameters[key] = Value::Picture(texture);
        else
            m_Parameters.erase(key);
    }
    Value SystemInstance::Get(const std::string& name, Type type) const
    {
        auto at = m_Parameters.find(name);
        if (name.rfind("User.", 0) != 0 || at == m_Parameters.end())
            throw std::invalid_argument("Unknown VFX user parameter: " + name);
        if (at->second.Kind != type)
            throw std::invalid_argument("VFX user parameter type mismatch: " + name);
        return at->second;
    }
    void SystemInstance::Emit(const std::string& name, uint32_t count)
    {
        for (auto& e : m_Emitters)
            if (e.Compiled->Settings.Name == name)
            {
                if (!e.Failure.empty())
                    return;
                e.PendingBurst = uint32_t(std::min(uint64_t(UINT32_MAX), uint64_t(e.PendingBurst) + count));
                return;
            }
        throw std::invalid_argument("Unknown VFX emitter: " + name);
    }
    uint32_t SystemInstance::ParticleCount() const
    {
        uint32_t n = 0;
        for (const auto& e : m_Emitters)
            n += e.ParticleCount;
        return n;
    }
    void SystemInstance::Tick(float delta, const glm::mat4& owner, glm::vec3 camera)
    {
        if (!std::isfinite(delta) || delta < 0)
            throw std::invalid_argument("Invalid VFX delta time");
        const float step = std::min(delta * TimeScale, m_Asset->GetData().Settings.MaxDeltaTime);
        if (!m_Paused && step > 0)
        {
            Warmup();
            if (!m_WarmupTicks && PrepareStep())
                Step(step, owner, camera);
        }
        else
            m_Owner = owner;
    }
    void SystemInstance::SeekAge(double                             age,
                                 float                              tick,
                                 double                             cap,
                                 const glm::mat4&                   owner,
                                 bool                               reset,
                                 const std::function<void(double)>& beforeTick)
    {
        if (!std::isfinite(age) || age < 0 || !std::isfinite(tick) || tick <= 0 || !std::isfinite(cap) || cap < 0 ||
            cap / tick > 1000000)
            throw std::invalid_argument("Invalid VFX desired-age time, fixed tick or simulation cap");
        if (age > cap && !m_ScrubCapWarned)
        {
            std::string message = "VFX desired-age simulation capped at " + std::to_string(cap) + " seconds";
            if (RuntimeWarning)
                RuntimeWarning(message);
            else if (Log::GetCoreLogger())
                CORE_WARN("{}", message);
            m_ScrubCapWarned = true;
        }
        const double target = WholeTicks(std::min(age, cap), tick) * double(tick);
        reset               = reset || target + double(tick) * 1e-6 < m_Time;
        m_WarmupTicks       = 0;
        m_Owner = owner;
        if (reset)
        {
            Reset();
            m_Spawning = true;
            m_Paused   = false;
        }
        while (m_Time + double(tick) <= target + double(tick) * 1e-6)
        {
            if (!PrepareStep())
                break;
            if (beforeTick)
                beforeTick(m_Time);
            Step(tick, owner, {});
        }
    }
    void SystemInstance::PrepareMeshTables(ExecutionContext& context,
                                           float             dt,
                                           const glm::mat4&  owner,
                                           const glm::mat4&  previousOwner)
    {
        using Table = std::shared_ptr<const MeshSamplingSnapshot>;
        std::optional<std::map<std::string, Table>>               tables;
        std::shared_ptr<std::map<const InterfaceBinding*, Table>> bindings;
        auto                                                      prepare = [&](const Program& program) {
            for (const auto& layout : program.Interfaces)
            {
                const auto& i = program.Code.at(layout.Instruction);
                if (!IsMeshOperation(i.Op))
                    continue;
                if (!tables)
                {
                    tables.emplace();
                    bindings = std::make_shared<std::map<const InterfaceBinding*, Table>>();
                }
                const auto& binding = i.Interface;
                auto        key     = MeshBindingKey(binding);
                if (auto found = tables->find(key); found != tables->end())
                {
                    (*bindings)[&binding] = found->second;
                    continue;
                }
                auto&              state = m_MeshStates[key];
                bool               asset = binding.Source.empty() || binding.Source == "Asset";
                MeshSamplingSource source;
                if (!asset && m_MeshSources)
                    source = m_MeshSources(binding);
                bool valid = asset ? bool(binding.Geometry) : source.Valid && bool(source.Mesh);
                if (asset && !state.Cached)
                {
                    state.Baked  = binding;
                    state.Cached = true;
                }
                else if (!asset && valid &&
                         (!state.Cached || state.Mesh != source.Mesh || state.Skeleton != source.Skeleton))
                {
                    state.Mesh     = source.Mesh;
                    state.Skeleton = source.Skeleton;
                    state.Baked    = binding;
                    try
                    {
                        if (binding.Kind == "SkeletalMesh")
                        {
                            if (!source.Skeleton || source.Mesh->GetData().Skeleton != source.Skeleton->assetID ||
                                (binding.Skeleton.IsValid() && binding.Skeleton != source.Skeleton->assetID))
                                throw std::invalid_argument("Source skeleton does not match compiled skeleton");
                            std::vector<std::string> names;
                            for (const auto& j : source.Skeleton->GetData().Joints)
                                names.push_back(j.Name);
                            if (!binding.SkeletonNames.empty() && binding.SkeletonNames != names)
                                throw std::invalid_argument("Source skeleton does not match compiled bone filter");
                        }
                        state.Baked = CachedMeshSampling(binding, source.Mesh, source.Skeleton);
                    }
                    catch (const std::exception&)
                    {
                        state.Baked.Geometry.reset();
                    }
                    state.Initialized = false;
                    state.Cached      = true;
                }
                valid           = valid && bool(state.Baked.Geometry);
                auto transform  = asset ? owner : source.Transform;
                auto previous   = state.Initialized ? state.PreviousTransform : asset ? previousOwner : transform;
                auto palette    = source.Palette;
                auto oldPalette = state.Initialized && state.PreviousPalette.size() == palette.size() ?
                                      state.PreviousPalette :
                                      palette;
                auto frame = MeshSamplingFrame(state.Baked, transform, previous, owner, dt, palette, oldPalette, valid);
                valid      = frame.Frame[2].w != 0;
                if (!valid && !state.Warned)
                {
                    std::string message = "VFX " + binding.Kind +
                                          " source unavailable or skeleton/filter mismatch: " + binding.EntityPath;
                    if (RuntimeWarning)
                        RuntimeWarning(message);
                    else if (Log::GetCoreLogger())
                        CORE_WARN("{}", message);
                    state.Warned = true;
                }
                auto table = std::make_shared<const MeshSamplingSnapshot>(std::move(frame));
                tables->emplace(std::move(key), table);
                bindings->emplace(&binding, std::move(table));
                state.PreviousTransform = transform;
                state.PreviousPalette   = std::move(palette);
                state.Initialized       = valid;
            }
        };
        for (const auto& [stage, program] : m_Asset->GetData().Programs)
            prepare(program);
        for (const auto& emitter : m_Asset->GetData().Emitters)
        {
            for (const auto& [stage, program] : emitter.Programs)
                prepare(program);
            for (const auto& handler : emitter.Handlers)
                prepare(handler.Bytecode);
        }
        if (bindings)
            context.MeshTable = [bindings](const InterfaceBinding& binding) -> Table {
                auto at = bindings->find(&binding);
                return at == bindings->end() ? nullptr : at->second;
            };
    }
    void SystemInstance::Step(float dt, const glm::mat4& owner, glm::vec3 camera)
    {
        if (dt <= 0)
            return;
        auto previousOwner = m_Owner;
        auto velocity      = (glm::vec3(owner[3]) - glm::vec3(m_Owner[3])) / dt;
        m_Owner            = owner;
        m_Time += dt;
        EngineValues(m_Parameters, dt, float(m_Time), owner, camera, velocity);
        m_Parameters["System.Age"]                = Value::Float(float(m_Time));
        m_Parameters["Engine.MainLightDirection"] = Value::Vector(MainLightDirection, Type::Vec4);
        ExecutionContext context {m_Seed, 0, 0, owner};
        context.Colliders     = Colliders;
        context.Depth         = Depth;
        context.Physics       = Physics;
        context.CollisionMask = CollisionMask;
        context.Fields        = Fields;
        context.FieldTime     = Fields ? FieldTime : m_Time;
        context.FieldLayer    = FieldLayer;
        context.FirstImpulse  = m_LastImpulse + 1;
        if (Fields)
            for (const auto& impulse : Fields->Fields.GetImpulses())
                m_LastImpulse = std::max(m_LastImpulse, impulse.Sequence);
        PrepareMeshTables(context, dt, owner, previousOwner);
        Run(m_Asset->GetData().Programs, Stage::SystemUpdate, m_Parameters, context);
        for (auto& e : m_Emitters)
        {
            if (e.Compiled->Settings.Target == SimTarget::CPU)
                e.EventsDropped = 0;
            for (auto& [name, events] : e.Events)
                events.clear();
        }
        for (auto emitterIndex : m_Asset->GetData().TickOrder)
        {
            auto& e = m_Emitters[emitterIndex];
            if (!e.Failure.empty())
                continue;
            // Times this emitter's share of the tick on every exit of the iteration.
            struct Timer
            {
                double&                               Out;
                std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
                ~Timer()
                {
                    Out = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
                }
            } timer {e.TickMilliseconds};
            context.EmitterIndex = emitterIndex;
            context.EventIndex   = 0;
            context.RandomID.reset();
            context.ReadParticle = [&](const Instruction& i, const std::vector<Value>& registers) {
                const auto at = std::find_if(m_Emitters.begin(), m_Emitters.end(), [&](const auto& source) {
                    return source.Compiled->Handle == i.Interface.SourceEmitter;
                });
                if (at == m_Emitters.end())
                    throw std::logic_error("Missing compiled particle-reader source");
                const auto& source = *at;
                if (i.Op == "ParticleCount")
                    return Value::Int(int32_t(source.Alive.size()));
                int32_t  index = registers.at(i.Args.at(0)).Integer;
                bool     found = index >= 0 && uint32_t(index) < source.Alive.size();
                uint32_t slot  = found ? source.Alive[index] : 0;
                if (i.Op == "ReadAttributeByID")
                {
                    found = false;
                    for (auto candidate : source.Alive)
                        if (source.Read("Particles.UniqueID", candidate).Integer == index)
                        {
                            slot  = candidate;
                            found = true;
                            break;
                        }
                }
                if (i.Output == "Found")
                    return Value::Bool(found);
                if (!found)
                    return Value::Vector({}, i.Kind);
                auto value = source.Read(i.Code, slot);
                if (value.Kind == Type::Position &&
                    source.Compiled->Settings.SimulationSpace != e.Compiled->Settings.SimulationSpace)
                {
                    auto transform = e.Compiled->Settings.SimulationSpace == Space::World ? owner : glm::inverse(owner);
                    value.Data     = glm::vec4(glm::vec3(transform * glm::vec4(glm::vec3(value.Data), 1)), 0);
                }
                return value;
            };
            std::vector<uint32_t> generatedEvents;
            context.WriteEvent = [&](const Instruction& i, const std::vector<Value>& registers) {
                const auto& channels = e.Compiled->Settings.Channels;
                auto        c        = std::find_if(
                    channels.begin(), channels.end(), [&](const auto& c) { return c.Name == i.Interface.Channel; });
                const auto& layout    = e.Compiled->EventLayouts.at(c->Layout);
                auto&       events    = e.Events.at(c->Name);
                uint32_t    requested = uint32_t(std::max(0, registers.at(i.Args.at(0)).Integer));
                uint32_t    limit     = i.Args.size() == layout.Fields.size() + 2 ?
                                            uint32_t(std::max(0, registers.at(i.Args.back()).Integer)) :
                                            UINT32_MAX;
                if (generatedEvents.empty())
                    generatedEvents.resize(channels.size());
                auto&       generated = generatedEvents[size_t(c - channels.begin())];
                uint32_t    bounded   = std::min(requested, limit > generated ? limit - generated : 0u);
                generated += bounded;
                uint32_t actual = std::min(bounded, c->Capacity - uint32_t(events.size()));
                ParameterMap payload;
                for (uint32_t f = 0; f < layout.Fields.size(); ++f)
                    payload["Transient.Event." + layout.Fields[f].Name] = registers.at(i.Args.at(f + 1));
                for (uint32_t n = 0; n < actual; ++n)
                {
                    payload["@EventIndex"] = Value::Int(int32_t(Hash(context.UniqueID ^ Hash(n ^ i.RandomKey))));
                    events.push_back(payload);
                }
            };
            const auto& compiled = *e.Compiled;
            const auto& settings = compiled.Settings;
            context.UniqueID     = 0;
            context.Seed         = settings.Deterministic ? m_Seed : Hash(m_Seed ^ m_Entropy);
            auto params          = m_Parameters;
            for (const auto& [name, v] : e.Parameters)
                params[name] = v;
            params["Emitter.SpawnCountThisFrame"] = Value::Int(0);
            auto emitterProgram                   = compiled.Programs.find(Stage::EmitterUpdate);
            const bool deviceUpdate = emitterProgram != compiled.Programs.end() &&
                                      emitterProgram->second.Target == SimTarget::GPU;
            if (!deviceUpdate)
                Run(compiled.Programs, Stage::EmitterUpdate, params, context);
            for (const auto& [name, v] : params)
                if (name.rfind("Emitter.", 0) == 0)
                    e.Parameters[name] = v;
            bool distant =
                settings.CullDistance > 0 && glm::distance(glm::vec3(owner[3]), camera) > settings.CullDistance;
            e.HiddenByDistance = distant;
            const int state = params.at("Emitter.ExecutionState").Integer;
            // Complete still owes the portion of this tick before its deadline.
            const bool allowed = m_Spawning && params["System.ExecutionState"].Integer == 0 &&
                                 (!distant || settings.DistancePolicy == CullPolicy::Continue);
            const bool spawning = allowed && (state == 0 || (state == 2 && params.at("Emitter.ActiveDelta").Data.x > 0));
            uint32_t count     = spawning ? uint32_t(std::max(0, params["Emitter.SpawnCountThisFrame"].Integer)) : 0;
            count              = uint32_t(std::min(uint64_t(UINT32_MAX), uint64_t(count) + e.PendingBurst));
            e.PendingBurst     = 0;
            if (settings.Target == SimTarget::GPU)
            {
                // Sources tick first. Keep the receiver pending through the last possible
                // death event, then let its matching zero-count readback retire.
                const bool receiving = std::any_of(compiled.Handlers.begin(), compiled.Handlers.end(),
                    [&](const auto& handler) { return GpuEmitter::HasDrawWork(m_Emitters.at(handler.Source)); });
                if (count || receiving || (allowed && deviceUpdate && state < 2))
                    ++e.SpawnRevision;
                params["Transient.AllowSpawning"] = Value::Bool(deviceUpdate ? allowed : spawning);
                if (e.GPU && !TimelineDesiredAge)
                    e.GPU->Poll(e);
                if (TimelineDesiredAge || !compiled.SimulationStages.empty() || !compiled.Handlers.empty() ||
                    !compiled.EventLayouts.empty() ||
                    deviceUpdate ||
                    e.Siblings->size() > 1 || GpuEmitter::HasDrawWork(e))
                {
                    auto gpuContext         = context;
                    gpuContext.Physics      = nullptr;
                    gpuContext.ReadParticle = {};
                    gpuContext.WriteEvent   = {};
                    e.Pending.push_back({std::move(params), std::move(gpuContext), count});
                }
                ++context.EmitterIndex;
                continue;
            }
            uint32_t actual = std::min(count, uint32_t(e.Free.size()));
            e.Dropped += count - actual;
            e.TotalSpawned += actual;
            uint32_t spawnIndex = 0;
            auto     run        = [&](Stage stage, uint32_t slot) {
                auto p = params;
                for (size_t i = 0; i < compiled.Attributes.size(); ++i)
                    p[compiled.Attributes[i].Name] = e.Attributes[i][slot];
                context.UniqueID = uint32_t(p["Particles.UniqueID"].Integer);
                if (stage == Stage::ParticleSpawn)
                {
                    Initialize(p, compiled.Programs.at(stage));
                    p["Transient.SpawnIndex"] = Value::Int(int32_t(spawnIndex));
                    Execute(compiled.Programs.at(stage), p, context);
                }
                else
                    Run(compiled.Programs, stage, p, context);
                for (size_t i = 0; i < compiled.Attributes.size(); ++i)
                    e.Attributes[i][slot] = p[compiled.Attributes[i].Name];
            };
            for (uint32_t n = 0; n < actual; ++n)
            {
                auto slot = e.Free.back();
                e.Free.pop_back();
                for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                    e.Attributes[a][slot] = compiled.Attributes[a].Default;
                e.Attributes[AttributeIndex(compiled, "Particles.UniqueID")][slot] = Value::Int(int32_t(e.NextID++));
                if (settings.SimulationSpace == Space::World)
                    for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                        if (compiled.Attributes[a].Kind == Type::Position)
                            e.Attributes[a][slot].Data =
                                glm::vec4(glm::vec3(owner * glm::vec4(glm::vec3(e.Attributes[a][slot].Data), 1)), 0);
                spawnIndex = n;
                run(Stage::ParticleSpawn, slot);
                if (settings.SimulationSpace == Space::World)
                    for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                        if (compiled.Attributes[a].Name == "Particles.Velocity")
                            e.Attributes[a][slot].Data =
                                glm::vec4(glm::mat3(owner) * glm::vec3(e.Attributes[a][slot].Data), 0);
                e.Alive.push_back(slot);
            }
            e.DynamicBounds = Bounds {};
            e.SpriteRadius  = 0;
            const bool killed = state == 3 || params.at("System.ExecutionState").Integer == 3;
            const bool useCover = Cover && std::any_of(compiled.Attributes.begin(), compiled.Attributes.end(),
                [](const auto& attribute) { return attribute.Name == "Particles.Position"; });
            size_t write    = 0;
            for (auto slot : e.Alive)
            {
                run(Stage::ParticleUpdate, slot);
                if (useCover)
                {
                    auto pos = e.WorldPosition(slot, owner);
                    if (Cover->Covered(pos))
                        e.Attributes[AttributeIndex(compiled,"Particles.Alive")][slot] = Value::Int(0);
                }
                if (!killed && e.Read("Particles.Alive", slot).Integer)
                {
                    e.Alive[write++] = slot;
                    for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                        if (compiled.Attributes[a].Kind == Type::Position)
                            e.DynamicBounds.Expand(glm::vec3(e.Attributes[a][slot].Data));
                    for (const auto& renderer : compiled.Settings.Renderers)
                        if (renderer.Kind == RendererKind::Mesh)
                        {
                            auto radius = compiled.MeshRadii.find(renderer.Guid);
                            if (radius != compiled.MeshRadii.end())
                            {
                                auto scale = glm::abs(glm::vec3(e.Read(renderer.Bindings.at("Scale"), slot).Data));
                                e.SpriteRadius =
                                    std::max(e.SpriteRadius, radius->second * std::max({scale.x, scale.y, scale.z}));
                            }
                        }
                        else if (renderer.Kind == RendererKind::Ribbon)
                            e.SpriteRadius =
                                std::max(e.SpriteRadius,
                                         std::abs(e.Read(renderer.Bindings.at("RibbonWidth"), slot).Data.x) * .5f);
                        else if (renderer.Kind == RendererKind::Sprite)
                        {
                            auto size   = glm::vec2(e.Read(renderer.Bindings.at("SpriteSize"), slot).Data);
                            auto corner = glm::max(glm::abs(renderer.Pivot), glm::abs(glm::vec2(1) - renderer.Pivot));
                            e.SpriteRadius = std::max(e.SpriteRadius, glm::length(size * corner));
                        }
                }
                else
                    e.Free.push_back(slot);
            }
            e.Alive.resize(write);
            e.ParticleCount = uint32_t(write);
            for (const auto& handler : compiled.Handlers)
            {
                const auto& h      = handler.Settings;
                const auto& source = m_Emitters.at(handler.Source);
                const auto& events = source.Events.at(h.Channel);
                uint32_t    count  = std::min(uint32_t(events.size()), h.MaxEventsPerFrame);
                for (uint32_t eventIndex = 0; eventIndex < count; ++eventIndex)
                {
                    context.EventIndex = uint32_t(events[eventIndex].at("@EventIndex").Integer);
                    auto apply         = [&](uint32_t slot, uint32_t index) {
                        auto p = params;
                        for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                            p[compiled.Attributes[a].Name] = e.Attributes[a][slot];
                        for (auto [name, value] : events[eventIndex])
                        {
                            if (value.Kind == Type::Position &&
                                source.Compiled->Settings.SimulationSpace != settings.SimulationSpace)
                            {
                                auto transform = settings.SimulationSpace == Space::World ? owner : glm::inverse(owner);
                                value.Data = glm::vec4(glm::vec3(transform * glm::vec4(glm::vec3(value.Data), 1)), 0);
                            }
                            p[name] = value;
                        }
                        p["Transient.SpawnIndex"] = Value::Int(int32_t(index));
                        context.UniqueID          = uint32_t(p["Particles.UniqueID"].Integer);
                        if (h.Mode == EventMode::SpawnedParticles)
                            context.RandomID = index % std::max(1u, h.SpawnNumber);
                        else
                            context.RandomID.reset();
                        Initialize(p, handler.Bytecode);
                        Execute(handler.Bytecode, p, context);
                        for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                            e.Attributes[a][slot] = p[compiled.Attributes[a].Name];
                    };
                    if (h.Mode == EventMode::EveryParticle)
                    {
                        for (auto slot : e.Alive)
                            if (e.Read("Particles.Alive", slot).Integer)
                                apply(slot, 0);
                    }
                    else
                    {
                        uint32_t actual = std::min(h.SpawnNumber, uint32_t(e.Free.size()));
                        e.Dropped += h.SpawnNumber - actual;
                        e.TotalSpawned += actual;
                        for (uint32_t n = 0; n < actual; ++n)
                        {
                            auto slot = e.Free.back();
                            e.Free.pop_back();
                            for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                            {
                                auto value = compiled.Attributes[a].Default;
                                if (value.Kind == Type::Position && settings.SimulationSpace == Space::World)
                                    value.Data = glm::vec4(glm::vec3(owner * glm::vec4(glm::vec3(value.Data), 1)), 0);
                                e.Attributes[a][slot] = value;
                            }
                            e.Attributes[AttributeIndex(compiled, "Particles.UniqueID")][slot] =
                                Value::Int(int32_t(e.NextID++));
                            apply(slot, eventIndex * h.SpawnNumber + n);
                            e.Alive.push_back(slot);
                        }
                    }
                }
            }
            if (!compiled.Handlers.empty())
            {
                size_t write    = 0;
                e.DynamicBounds = Bounds {};
                e.SpriteRadius  = 0;
                for (auto slot : e.Alive)
                    if (!killed && e.Read("Particles.Alive", slot).Integer)
                    {
                        e.Alive[write++] = slot;
                        for (size_t a = 0; a < compiled.Attributes.size(); ++a)
                            if (compiled.Attributes[a].Kind == Type::Position)
                                e.DynamicBounds.Expand(glm::vec3(e.Attributes[a][slot].Data));
                        for (const auto& renderer : settings.Renderers)
                            if (renderer.Kind == RendererKind::Mesh)
                            {
                                auto radius = compiled.MeshRadii.find(renderer.Guid);
                                if (radius != compiled.MeshRadii.end())
                                {
                                    auto scale = glm::abs(glm::vec3(e.Read(renderer.Bindings.at("Scale"), slot).Data));
                                    e.SpriteRadius = std::max(e.SpriteRadius,
                                                              radius->second * std::max({scale.x, scale.y, scale.z}));
                                }
                            }
                            else if (renderer.Kind == RendererKind::Ribbon)
                                e.SpriteRadius =
                                    std::max(e.SpriteRadius,
                                             std::abs(e.Read(renderer.Bindings.at("RibbonWidth"), slot).Data.x) * .5f);
                            else if (renderer.Kind == RendererKind::Sprite)
                            {
                                auto size = glm::vec2(e.Read(renderer.Bindings.at("SpriteSize"), slot).Data);
                                auto corner =
                                    glm::max(glm::abs(renderer.Pivot), glm::abs(glm::vec2(1) - renderer.Pivot));
                                e.SpriteRadius = std::max(e.SpriteRadius, glm::length(size * corner));
                            }
                    }
                    else
                        e.Free.push_back(slot);
                e.Alive.resize(write);
                e.ParticleCount = uint32_t(write);
            }
            for (size_t index = 0; index < generatedEvents.size(); ++index)
            {
                const auto& channel = settings.Channels[index];
                if (generatedEvents[index] > channel.Capacity)
                    e.ReportDrops(channel.Name, generatedEvents[index] - channel.Capacity);
            }
            ++context.EmitterIndex;
        }
    }
    void VfxWorld::TransferPrewarmFrom(VfxWorld& loaded)
    {
        m_PrewarmDevice     = std::move(loaded.m_PrewarmDevice);
        m_PrewarmAssets     = std::move(loaded.m_PrewarmAssets);
        m_PrewarmedShaders  = std::move(loaded.m_PrewarmedShaders);
        m_PrewarmedPrograms = std::move(loaded.m_PrewarmedPrograms);
        m_PendingPrewarm.clear();
        m_PrewarmError.reset();
    }

    void VfxWorld::SetPrewarmDevice(std::shared_ptr<RenderHardware::Device> device)
    {
        if (device && m_PrewarmDevice.lock() == device)
            return;
        m_PrewarmDevice = device;
        m_PrewarmAssets.reset();
        m_PrewarmedShaders.reset();
        m_PrewarmedPrograms.clear();
        m_PendingPrewarm.clear();
        m_PrewarmError.reset();
    }

    void VfxWorld::QueuePrewarm(const std::vector<AssetID>& roots)
    {
        auto* assets = m_Scene.GetAssetManager();
        if (!assets || m_PrewarmDevice.expired())
            return;
        const auto        registry = assets->GetRegistry();
        std::set<AssetID> visited, systems;
        const auto        visit = [&](const auto& self, AssetID id) -> void {
            if (!visited.insert(id).second)
                return;
            if (const auto record = registry->Find(id, assets->GetTarget()))
            {
                if (record->Metadata.Type == AssetType::VfxSystem)
                    systems.insert(id);
                // Timeline-spawned systems arrive through product dependencies.
                for (const auto dependency : record->Metadata.Dependencies)
                    self(self, dependency);
            }
        };
        for (const auto id : roots)
            visit(visit, id);
        m_PendingPrewarm = std::move(systems);
        m_PrewarmError.reset();
        for (auto it = m_PrewarmedPrograms.begin(); it != m_PrewarmedPrograms.end();)
            it = m_PendingPrewarm.count(it->first) ? std::next(it) : m_PrewarmedPrograms.erase(it);
    }

    void VfxWorld::PumpPrewarm()
    {
        KANS_PROFILE_SCOPE("Prewarm scene VFX pipelines");
        auto  device = m_PrewarmDevice.lock();
        auto* assets = m_Scene.GetAssetManager();
        if (!device || !assets)
        {
            m_PendingPrewarm.clear();
            return;
        }
        if (!m_PrewarmAssets)
        {
            m_PrewarmAssets    = Kans::Renderer::Acquire(device)->AcquireAssetCache(*assets);
            m_PrewarmedShaders = std::make_shared<std::set<AssetID>>();
            m_PrewarmAssets->KeepShadersResident(m_PrewarmedShaders);
        }

        using namespace RenderHardware;
        uint32_t supported = 1;
        if (device->SupportsSampleRateShading())
        {
            TextureDesc target;
            target.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
            target.PixelFormat = Format::RGBA8Unorm;
            supported          = device->GetSupportedSampleCounts(target);
            target.PixelFormat = Format::RGBA16Float;
            supported &= device->GetSupportedSampleCounts(target);
            target.PixelFormat = Format::Depth24Stencil8;
            target.Usage       = RenderHardware::TextureUsage::DepthStencil | RenderHardware::TextureUsage::Sampled;
            supported &= device->GetSupportedSampleCounts(target);
        }
        bool               temporal = false;
        std::set<uint32_t> samples;
        for (const auto entity : m_Scene.m_Registry.view<CameraComponent>())
        {
            const auto& camera = m_Scene.m_Registry.get<CameraComponent>(entity);
            const auto  aa     = EffectiveAntiAliasing(camera.SceneCamera.GetAntiAliasing(), supported);
            if (aa == AntiAliasing::TAA)
                temporal = true;
            else
                samples.insert(AntiAliasingSamples(aa));
            if (camera.Output.IsValid() && !camera.FullQuality)
                samples.insert(1);
        }
        if (samples.empty() && !temporal)
            samples.insert(1);

        const auto        system = m_PendingPrewarm.begin();
        const auto        id     = *system;
        AssetLoadRequests requests;
        bool              materialsReady = true;
        try
        {
            AssetRequestScope tracking(assets, requests);
            const auto        source = assets->Request<VfxSystemAsset>(id);
            if (source.IsReady())
            {
                auto& programs = m_PrewarmedPrograms[id];
                if (!programs || programs->Source != source.Asset)
                {
                    auto prepared    = std::make_shared<GpuSystemPrograms>();
                    prepared->Source = source.Asset;
                    for (const auto& emitter : source.Asset->GetData().Emitters)
                        prepared->Emitters.push_back(GpuEmitter::Prewarm(
                            *device, emitter, "VFX/" + id.ToString() + "/" + emitter.Settings.Name));
                    programs = std::move(prepared);
                }
                const bool fog = m_Scene.GetEnvironmentSettings().Fog.Enabled;
                materialsReady = ParticleRenderFeature::PrewarmMaterials(
                    *m_PrewarmAssets, *source.Asset, fog, temporal, samples, *m_PrewarmedShaders);
            }
        }
        catch (const std::exception& error)
        {
            // Prewarming is an optimisation: a system that cannot be prepared now is built (or reports
            // its error) on first spawn, as before, instead of blocking the whole scene load.
            CORE_WARN("VFX {} prewarm skipped: {}", id.ToString(), error.what());
            m_PrewarmedPrograms.erase(id);
            m_PendingPrewarm.erase(system);
            if (m_PendingPrewarm.empty())
                FlushVulkanPipelineCache(*device);
            return;
        }
        // A nonblocking render asset lookup can use a fallback while its product loads.
        // Retry that system even if the request finishes during material pipeline creation.
        if (!requests.Items.empty())
        {
            for (const auto& [asset, error] : requests.Items)
                if (error)
                {
                    m_PrewarmError = AssetError {error->Code,
                                                 "VFX " + id.ToString() + " prewarm dependency " +
                                                     asset.first.ToString() + ": " + error->Message};
                    return;
                }
            m_Scene.m_LoadRequests.Items.merge(requests.Items);
            return;
        }
        if (!materialsReady && m_PrewarmAssets->AsyncMaterialPipelines())
            return;
        m_PendingPrewarm.erase(system);
        if (m_PendingPrewarm.empty())
            FlushVulkanPipelineCache(*device);
    }

    const GpuSystemPrograms* VfxWorld::GetPrewarmedPrograms(const VfxSystemAsset&   source,
                                                            RenderHardware::Device& device) const
    {
        if (m_PrewarmDevice.lock().get() == &device)
            if (const auto found = m_PrewarmedPrograms.find(source.assetID);
                found != m_PrewarmedPrograms.end() && found->second && found->second->Source.get() == &source)
                return found->second.get();
        return nullptr;
    }

    SystemInstance* VfxWorld::Find(UUID id)
    {
        auto p = m_Instances.find(id);
        return p == m_Instances.end() ? nullptr : p->second.get();
    }
    void VfxWorld::Remove(UUID id)
    {
        m_Instances.erase(id);
        m_Configurations.erase(id);
        m_Overrides.erase(id);
        m_TimelinePreview.erase(id);
        m_AutoDestroy.erase(id);
    }
    void VfxWorld::Clear()
    {
        m_Instances.clear();
        m_Configurations.clear();
        m_FieldTime = 0;
        m_PreviousColliderCenters.clear();
        m_ColliderCenterScratch.clear();
        Depth.reset();
        m_TimelinePreview.clear();
        m_Playing = false;
    }
    void VfxWorld::Start()
    {
        Clear();
        m_Playing = true;
        Tick(0);
    }
    void VfxWorld::Reset(UUID id)
    {
        if (auto p = Find(id))
            p->Activate(true);
    }
    void VfxWorld::NotifyAssetChanged(AssetID id)
    {
        for (auto i = m_Instances.begin(); i != m_Instances.end();)
            if (i->second->Asset()->assetID == id)
            {
                m_Configurations.erase(i->first);
                i = m_Instances.erase(i);
            }
            else
                ++i;
    }
    bool VfxWorld::Bind(Entity entity, Ref<const VfxSystemAsset> asset, bool timeline)
    {
        if (!entity || !entity.HasComponent<ParticleSystemComponent>() || !asset ||
            asset->assetID != entity.GetComponent<ParticleSystemComponent>().System)
            return false;
        const auto id = entity.GetUUID();
        if (timeline && !m_Playing && !entity.GetComponent<ParticleSystemComponent>().PreviewInEditMode)
            m_TimelinePreview.insert(id);
        else
            m_TimelinePreview.erase(id);
        m_Overrides[id] = asset;
        m_Configurations.erase(entity.GetUUID());
        m_Instances.erase(entity.GetUUID());
        Tick(0, !m_Playing);
        if (Find(id))
            return true;
        Remove(id);
        return false;
    }
    void VfxWorld::GatherColliders(CollisionSnapshot& snapshot, float delta)
    {
        auto& centers = m_ColliderCenterScratch;
        centers.clear();
        bool                                           exceeded = false;
        auto                                           gather   = [&](auto tag) {
            using T = decltype(tag);
            m_Scene.m_Registry.view<T>().each([&](auto handle, const T& collider) {
                Entity entity {handle, &m_Scene};
                if (collider.IsTrigger || !m_Scene.IsEntityActive(entity))
                    return;
                Entity body = entity;
                for (auto ancestor = entity; ancestor; ancestor = m_Scene.GetParent(ancestor))
                    if (ancestor.HasComponent<RigidBodyComponent>() ||
                        ancestor.HasComponent<CharacterControllerComponent>())
                    {
                        body = ancestor;
                        break;
                    }
                uint32_t layer = body.HasComponent<RigidBodyComponent>() ?
                                     body.GetComponent<RigidBodyComponent>().Layer :
                                 body.HasComponent<CharacterControllerComponent>() ?
                                     body.GetComponent<CharacterControllerComponent>().Layer :
                                     0;
                layer          = collider.Layer.value_or(layer);
                auto                            transform = m_Scene.GetWorldTransform(entity);
                std::optional<PhysicsBodyState> state;
                if (auto physics = m_Scene.GetPhysicsWorld())
                    state = physics->GetBodyState(body.GetUUID());
                if (state)
                {
                    auto bodyTransform = m_Scene.GetWorldTransform(body);
                    auto authored      = Physics::TransformShape({}, bodyTransform);
                    auto current = glm::translate(glm::mat4(1), state->Position) * glm::mat4_cast(state->Rotation);
                    auto old     = glm::translate(glm::mat4(1), authored.Position) * glm::mat4_cast(authored.Rotation);
                    transform    = current * glm::inverse(old) * transform;
                }
                const auto     pose = Physics::TransformShape(collider.Shape.Offset, transform);
                CollisionShape shape;
                shape.CenterRadius = glm::vec4(pose.Position, 0);
                shape.Meta.y       = layer;
                if constexpr (std::is_same_v<T, BoxColliderComponent>)
                {
                    shape.Meta.x = uint32_t(ColliderKind::Box);
                    auto axes    = glm::mat3_cast(pose.Rotation);
                    auto half    = glm::abs(collider.Shape.HalfExtents) * pose.Scale;
                    shape.AxisX  = glm::vec4(axes[0], half.x);
                    shape.AxisY  = glm::vec4(axes[1], half.y);
                    shape.AxisZ  = glm::vec4(axes[2], half.z);
                }
                else if constexpr (std::is_same_v<T, SphereColliderComponent>)
                {
                    shape.Meta.x         = uint32_t(ColliderKind::Sphere);
                    shape.CenterRadius.w = Physics::ScaledRadius(collider.Shape, pose);
                }
                else
                {
                    shape.Meta.x = uint32_t(ColliderKind::Capsule);
                    glm::vec3 a, b;
                    Physics::CapsuleSegment(collider.Shape, pose, a, b, shape.CenterRadius.w);
                    auto length = glm::length(b - a);
                    shape.AxisY = glm::vec4(length > 1e-8f ? (b - a) / length : glm::vec3(0, 1, 0), length * .5f);
                }
                auto key     = std::make_pair(entity.GetUUID(), shape.Meta.x);
                centers[key] = pose.Position;
                if (state)
                {
                    shape.AngularVelocity = glm::vec4(state->AngularVelocity, 0);
                    shape.Velocity        = glm::vec4(
                        state->LinearVelocity + glm::cross(state->AngularVelocity, pose.Position - state->CenterOfMass),
                        0);
                }
                else if (delta > 1e-8f && m_PreviousColliderCenters.count(key))
                    shape.Velocity = glm::vec4((pose.Position - m_PreviousColliderCenters.at(key)) / delta, 0);
                if (snapshot.Shapes.size() < CollisionSnapshot::Capacity)
                    snapshot.Shapes.push_back(shape);
                else
                    exceeded = true;
            });
        };
        gather(BoxColliderComponent {});
        gather(SphereColliderComponent {});
        gather(CapsuleColliderComponent {});
        // Meshes and convex hulls are handled by CPU scene queries. GPU analytic
        // mode skips them; DepthBuffer mode covers their visible geometry.
        m_PreviousColliderCenters.swap(centers);
        centers.clear();
        if (exceeded && !m_CollisionCapWarned)
        {
            m_CollisionCapWarned = true;
            std::string message  = "VFX collider snapshot exceeds 256 analytic shapes; excess shapes are skipped";
            if (RuntimeWarning)
                RuntimeWarning(message);
            else if (Log::GetCoreLogger())
                CORE_WARN("{}", message);
        }
    }
    void VfxWorld::Tick(float delta, bool preview, glm::vec3 camera)
    {
        bool coverReady = false;
        auto loadRequests = m_Scene.TrackLoadRequests();
        KANS_PROFILE_SCOPE("Scene VFX simulation");
        m_FieldTime += std::max(0.f, delta);
        auto fields = std::make_shared<FieldSnapshot>();
        m_Scene.GatherForceFields(fields->Fields);
        if (!m_FieldGPU)
            m_FieldGPU = std::make_shared<FieldGpuStorage>();
        fields->GPU    = m_FieldGPU;
        std::shared_ptr<CollisionSnapshot> colliders;
        // Scene queries also use analytic shapes for moving bodies when the cast misses.
        const auto needsShapes = [](const EmitterInstance& emitter) {
            return emitter.Failure.empty() && emitter.Compiled->NeedsShapes;
        };
        std::vector<UUID> live;
        std::vector<UUID> destroy;
        auto              assetManager = m_Scene.GetAssetManager();
        auto              registry     = assetManager ? assetManager->GetRegistry() : nullptr;
        m_Scene.m_Registry.view<ParticleSystemComponent>().each([&](auto handle, const ParticleSystemComponent& c) {
            Entity entity {handle, &m_Scene};
            auto   id = entity.GetUUID();
            live.push_back(id);
            if (m_Scene.m_Continuing.count(handle))
                return;
            if ((preview && !c.PreviewInEditMode && !m_TimelinePreview.count(id)) || !m_Scene.IsEntityActive(entity))
            {
                m_Instances.erase(id);
                m_Configurations.erase(id);
                return;
            }
            const auto productFiles = [&]() {
                std::vector<std::filesystem::path> files;
                if (registry)
                {
                    std::set<AssetID> visited;
                    const auto        collect = [&](const auto& self, AssetID asset) -> void {
                        if (!visited.insert(asset).second)
                            return;
                        if (auto product = registry->Find(asset, assetManager->GetTarget()))
                        {
                            files.push_back(product->Location.RelativeFile.GetPath());
                            for (auto dependency : product->Metadata.Dependencies)
                                if (auto record = registry->Find(dependency, assetManager->GetTarget());
                                    record && record->Metadata.Type == AssetType::VfxEmitter)
                                    self(self, dependency);
                        }
                    };
                    collect(collect, c.System);
                }
                return files;
            };
            auto old = m_Configurations.find(id);
            if (auto instance = Find(id); instance && instance->m_ProductRegistry.lock() != registry)
            {
                // A forced re-import can publish identical bytes without an AssetManager content-change event.
                const auto files  = productFiles();
                const bool failed = std::any_of(instance->Emitters().begin(),
                                                instance->Emitters().end(),
                                                [](const auto& emitter) { return !emitter.Failure.empty(); });
                if (failed && !files.empty() && files != instance->m_ProductFiles)
                    old = m_Configurations.end();
                else
                {
                    instance->m_ProductFiles    = files;
                    instance->m_ProductRegistry = registry;
                }
            }
            if (old != m_Configurations.end() && old->second.TimeScale != c.TimeScale)
            {
                if (!std::isfinite(c.TimeScale) || c.TimeScale < 0)
                    throw std::invalid_argument("VFX time scale must be finite and nonnegative");
                auto updated = old->second;
                updated.TimeScale = c.TimeScale;
                if (updated == c)
                    old->second.TimeScale = m_Instances.at(id)->TimeScale = c.TimeScale;
            }
            if (old == m_Configurations.end() || old->second != c)
            {
                Ref<const VfxSystemAsset> source;
                auto                      over = m_Overrides.find(id);
                if (over != m_Overrides.end())
                    source = over->second;
                else if (auto manager = m_Scene.GetAssetManager())
                {
                    auto result = manager->Request<VfxSystemAsset>(c.System);
                    if (result.IsReady())
                        source = result.Asset;
                }
                if (!source)
                    return;
                auto meshSources = [this, entity](const InterfaceBinding& binding) {
                    MeshSamplingSource result;
                    Entity             bound = entity;
                    if (binding.Source == "Entity")
                    {
                        std::istringstream path(binding.EntityPath);
                        std::string        name;
                        while (std::getline(path, name, '/'))
                        {
                            Entity child;
                            if (name.empty() || name == "." || name == "..")
                                return result;
                            for (auto candidate : m_Scene.GetChildren(bound))
                                if (candidate.GetComponent<TagComponent>().Tag == name)
                                {
                                    child = candidate;
                                    break;
                                }
                            if (!child)
                                return result;
                            bound = child;
                        }
                    }
                    if (!bound || !bound.HasComponent<MeshComponent>())
                        return result;
                    auto manager = m_Scene.GetAssetManager();
                    if (!manager)
                        return result;
                    auto loaded = manager->Request<MeshAsset>(bound.GetComponent<MeshComponent>().Mesh);
                    if (!loaded.IsReady())
                        return result;
                    result.Mesh      = loaded.Asset;
                    result.Transform = m_Scene.GetWorldTransform(bound);
                    if (binding.Kind == "SkeletalMesh")
                    {
                        auto root = m_Scene.GetDeformationRoot(bound);
                        if (!root || !root.HasComponent<AnimatorComponent>())
                            return result;
                        const auto& animator = root.GetComponent<AnimatorComponent>();
                        result.Skeleton      = animator.SkeletonSource;
                        if (!result.Skeleton)
                        {
                            auto skeleton = manager->Request<SkeletonAsset>(animator.Skeleton);
                            if (skeleton.IsReady())
                                result.Skeleton = skeleton.Asset;
                        }
                        auto pose = m_Scene.GetSkinningPose(bound);
                        if (!pose || !result.Skeleton)
                            return result;
                        result.Palette = pose->Palette;
                        // Rendering palettes are model-space; the deformation root supplies the world transform.
                        result.Transform = m_Scene.GetWorldTransform(root);
                    }
                    result.Valid = true;
                    return result;
                };
                // Overrides the system no longer declares (renamed, removed or retyped) are dropped.
                std::vector<std::string> dropped;
                auto                     matched = c;
                matched.UserParameters           = MatchUserParameters(source->GetData(), c.UserParameters, &dropped);
                for (const auto& message : dropped)
                {
                    auto text = "Particle system " + entity.GetComponent<TagComponent>().Tag + ": " + message;
                    if (RuntimeWarning)
                        RuntimeWarning(text);
                    else if (Log::GetCoreLogger())
                        CORE_WARN("{}", text);
                }
                // Attach the scene device and warning sink before a long warmup can submit work.
                matched.AutoActivate = false;
                auto instance =
                    std::make_unique<SystemInstance>(source, matched, m_Scene.GetWorldTransform(entity), meshSources);
                instance->m_ProductFiles    = productFiles();
                instance->m_ProductRegistry = registry;
                instance->AutoDestroy       = m_AutoDestroy.count(id) != 0;
                instance->RuntimeWarning    = RuntimeWarning;
                instance->m_World           = this;
                if (c.AutoActivate)
                    instance->Activate(false);
                m_Instances[id]      = std::move(instance);
                m_Configurations[id] = c;
            }
            auto instance = Find(id);
            if (instance)
            {
                instance->MainLightDirection = MainLightDirection;
                const auto& emitters = instance->Emitters();
                const bool collide = c.CollisionMask && !instance->m_Paused && !instance->IsComplete() &&
                                     std::any_of(emitters.begin(), emitters.end(), needsShapes);
                if (collide && !colliders)
                {
                    colliders = std::make_shared<CollisionSnapshot>();
                    GatherColliders(*colliders, delta);
                    if (!m_CollisionGPU)
                        m_CollisionGPU = std::make_shared<CollisionGpuStorage>();
                    colliders->GPU = m_CollisionGPU;
                }
                instance->Colliders = collide ? colliders : nullptr;
                instance->Depth              = Depth;
                instance->Physics            = m_Scene.GetPhysicsWorld();
                instance->CollisionMask      = c.CollisionMask;
                if (c.KillUnderCover && !coverReady)
                {
                    m_Scene.GetRenderWorld().Synchronize(false);
                    m_Scene.GetRenderWorld().UpdateCover();
                    coverReady = true;
                }
                instance->Cover = c.KillUnderCover ? m_Scene.GetRenderWorld().Cover : nullptr;
                instance->Fields             = fields;
                instance->FieldTime          = m_FieldTime;
                instance->FieldLayer         = c.FieldLayer;
                if (!instance->TimelineDesiredAge)
                {
                    instance->Tick(delta, m_Scene.GetWorldTransform(entity), camera);
                    if (c.Loop && delta > 0 && instance->IsSpawning() && instance->IsComplete())
                        instance->Activate(true);
                }
                if (!preview && instance->AutoDestroy && instance->IsComplete())
                    destroy.push_back(id);
            }
        });
        if (!colliders)
            m_PreviousColliderCenters.clear();
        std::sort(live.begin(), live.end());
        for (auto i = m_Instances.begin(); i != m_Instances.end();)
            if (!std::binary_search(live.begin(), live.end(), i->first))
            {
                m_Configurations.erase(i->first);
                m_TimelinePreview.erase(i->first);
                m_Overrides.erase(i->first);
                i = m_Instances.erase(i);
            }
            else
                ++i;
        for (auto id : destroy)
            m_Scene.DestroyEntity(m_Scene.GetEntityByUUID(id));
    }
    ParameterMap MatchUserParameters(const CompiledSystem&     system,
                                     const ParameterMap&       parameters,
                                     std::vector<std::string>* dropped)
    {
        ParameterMap kept;
        for (const auto& [name, value] : parameters)
        {
            const auto& declared = system.Settings.UserParameters;
            auto        at       = std::find_if(
                declared.begin(), declared.end(), [&name = name](const auto& p) { return p.Name == name; });
            if (at == declared.end())
            {
                if (dropped)
                    dropped->push_back(name + " is not a user parameter of the system; its override is dropped");
            }
            else if (at->Kind != value.Kind)
            {
                if (dropped)
                    dropped->push_back(name + " changed type; its override is dropped");
            }
            else
                kept[name] = value;
        }
        return kept;
    }
    Entity VfxWorld::Spawn(AssetID asset, glm::vec3 position, glm::quat rotation, bool autoDestroy)
    {
        auto manager = m_Scene.GetAssetManager();
        auto record  = manager ? manager->GetRegistry()->Find(asset, manager->GetTarget()) : std::optional<ProductRecord> {};
        if (manager && !record)
            record = manager->GetRegistry()->Find(asset);
        if (!record || record->Metadata.Type != AssetType::VfxSystem)
            throw std::invalid_argument("VFX system asset is unavailable: " + asset.ToString());
        auto                    e = m_Scene.CreateEntity("VFX");
        ParticleSystemComponent c;
        c.System = asset;
        e.AddComponent<ParticleSystemComponent>(c);
        auto m = glm::translate(glm::mat4(1), position) * glm::mat4_cast(rotation);
        m_Scene.SetWorldTransform(e, m);
        if (autoDestroy)
            m_AutoDestroy.insert(e.GetUUID());
        Tick(0);
        if (auto i = Find(e.GetUUID()))
            i->AutoDestroy = autoDestroy;
        return e;
    }
} // namespace Kans::Vfx
namespace Kans
{
    YAML::Node EncodeParticleSystem(const ParticleSystemComponent& c)
    {
        if (!std::isfinite(c.TimeScale) || c.TimeScale < 0)
            throw std::invalid_argument("Invalid particle time scale");
        if (c.FieldLayer > 31)
            throw std::invalid_argument("Invalid particle field layer");
        YAML::Node n;
        if (c.SortingLayer)
            n["SortingLayer"] = c.SortingLayer;
        if (c.SortingOrder)
            n["SortingOrder"] = c.SortingOrder;
        if (c.MaskInteraction)
            n["MaskInteraction"] = c.MaskInteraction;
        if (c.Lighting != SpriteLighting::Material)
            n["Lighting"] = int(c.Lighting);
        n["FieldLayer"]        = c.FieldLayer;
        n["CollisionMask"]     = c.CollisionMask;
        if (c.KillUnderCover) n["KillUnderCover"] = true;
        n["System"]            = c.System.ToString();
        n["AutoActivate"]      = c.AutoActivate;
        n["PreviewInEditMode"] = c.PreviewInEditMode;
        n["Loop"]              = c.Loop;
        n["Prewarm"]           = c.Prewarm;
        n["RandomSeed"]        = c.RandomSeed;
        if (c.SeedOverride)
            n["SeedOverride"] = *c.SeedOverride;
        n["UserParameters"] = Vfx::EncodeParameters(c.UserParameters);
        n["TimeScale"]      = c.TimeScale;
        if (c.FixedBounds)
        {
            if (!c.FixedBounds->IsValid())
                throw std::invalid_argument("Invalid particle bounds");
            for (int k = 0; k < 3; ++k)
            {
                n["FixedBounds"]["Min"].push_back(c.FixedBounds->Min[k]);
                n["FixedBounds"]["Max"].push_back(c.FixedBounds->Max[k]);
            }
        }
        return n;
    }
    ParticleSystemComponent DecodeParticleSystem(const YAML::Node& n)
    {
        ParticleSystemComponent c;
        c.SortingLayer      = n["SortingLayer"].as<uint32_t>(0);
        c.SortingOrder      = n["SortingOrder"].as<int>(0);
        c.MaskInteraction   = n["MaskInteraction"].as<int>(0);
        c.Lighting = SpriteLighting(n["Lighting"].as<int>(0));
        c.System            = AssetID::FromString(n["System"].as<std::string>());
        c.AutoActivate      = n["AutoActivate"].as<bool>(true);
        c.PreviewInEditMode = n["PreviewInEditMode"].as<bool>(true);
        c.Loop              = n["Loop"].as<bool>(false);
        c.Prewarm           = n["Prewarm"].as<bool>(true);
        c.RandomSeed        = n["RandomSeed"].as<bool>(false);
        if (n["SeedOverride"])
            c.SeedOverride = n["SeedOverride"].as<uint32_t>();
        c.UserParameters = Vfx::DecodeParameters(n["UserParameters"]);
        c.TimeScale      = n["TimeScale"].as<float>(1);
        // Read signed so negative YAML values receive the same range error as values above 31.
        const auto fieldLayer = n["FieldLayer"].as<int64_t>(0);
        if (fieldLayer < 0 || fieldLayer > 31)
            throw std::invalid_argument("Invalid particle field layer");
        c.FieldLayer    = uint32_t(fieldLayer);
        c.KillUnderCover = n["KillUnderCover"].as<bool>(false);
        c.CollisionMask = n["CollisionMask"].as<uint32_t>(UINT32_MAX);
        if (n["FixedBounds"])
        {
            Bounds b;
            for (int k = 0; k < 3; ++k)
            {
                b.Min[k] = n["FixedBounds"]["Min"][k].as<float>();
                b.Max[k] = n["FixedBounds"]["Max"][k].as<float>();
            }
            c.FixedBounds = b;
        }
        EncodeParticleSystem(c);
        return c;
    }
} // namespace Kans
