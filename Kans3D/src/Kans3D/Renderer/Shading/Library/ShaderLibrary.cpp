#include "kspch.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "ShaderLibrary.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/RHI/RayTracing.h"
#include <filesystem>
#include <set>
#include <sstream>
#include <spirv-tools/libspirv.hpp>
#if __has_include(<spirv/unified1/spirv.hpp>)
#include <spirv/unified1/spirv.hpp>
#else
#include <spirv-headers/spirv.hpp>
#endif
#include "Kans3D/Asset/Product/ShaderProduct.h"
#include "Kans3D/Asset/Runtime/EngineShaderEnvironment.h"
#include "Kans3D/Core/Log/Log.h"
#include "ShaderArchive.h"
#include "ShaderFault.h"

namespace Kans
{
    namespace
    {
        using namespace ShaderArchive;
        std::shared_ptr<const ShaderLibrary> active;
        std::mutex                           faultMutex;
        std::set<std::string>                faults;
        unsigned                             missingShaders = 0, failedPipelines = 0;
        std::atomic<unsigned>                missingPipelines {0};
        std::map<std::string, unsigned>      pluginPipelines;
        std::string                          display;
        std::atomic<bool>                    checkPipelines {false};
        thread_local unsigned                cooking      = 0;
        thread_local const std::string*      drawMaterial = nullptr;
        bool                                 SameModule(const ShaderModuleCode& a, const ShaderModuleCode& b)
        {
            return a.Stage == b.Stage && a.EntryPoint == b.EntryPoint && a.Words == b.Words;
        }
        void ValidateModule(const ShaderModuleCode& module)
        {
            const auto stage = uint32_t(module.Stage);
            Check(stage == 0 || stage == 4 || stage == 5 || (stage >= 5313 && stage <= 5318), "Invalid shader stage");
            Check(module.Words.size() >= 5 && module.Words.front() == 0x07230203 &&
                      spvtools::SpirvTools(SPV_ENV_VULKAN_1_2).Validate(module.Words),
                  "Invalid shader module");
            // The validator has checked instruction lengths and string termination.
            // SPIRV-Cross does not recognize every ray invocation reorder instruction.
            for (size_t pos = 5; pos < module.Words.size(); pos += module.Words[pos] >> 16)
                if ((module.Words[pos] & 0xffff) == spv::OpEntryPoint && module.Words[pos + 1] == stage &&
                    module.EntryPoint == reinterpret_cast<const char*>(&module.Words[pos + 3]))
                    return;
            throw std::invalid_argument("Shader entry point does not match its stage");
        }
    } // namespace

    const ShaderResult&
    LookupCachedShader(const ShaderLibrary& library, const std::string& key, const std::string& label, bool reflect)
    {
        static std::mutex                                           mutex;
        static std::weak_ptr<const ShaderLibrary>                   owner;
        static std::map<std::pair<std::string, bool>, ShaderResult> cache;
        const std::lock_guard<std::mutex>                           lock(mutex);
        if (owner.lock().get() != &library)
        {
            cache.clear();
            owner = GetShaderLibrary();
        }
        const auto id = std::make_pair(key, reflect);
        if (auto found = cache.find(id); found != cache.end())
            return found->second;
        return cache.emplace(id, LookupShader(library, key, label, "internal", reflect)).first->second;
    }

    ShaderDrawScope::ShaderDrawScope(const std::string& material) : m_Previous(drawMaterial)
    {
        drawMaterial = &material;
    }
    ShaderDrawScope::~ShaderDrawScope() { drawMaterial = m_Previous; }

    MissingShader::MissingShader(const std::string& key, const std::string& material, const std::string& pass) :
        std::runtime_error("Missing shader " + key + " for " + (drawMaterial ? *drawMaterial : material) + " in " +
                           pass)
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        if (!faults.insert(what()).second)
            return;
        ++missingShaders;
        display = "Missing shader in " + pass + " (" + key.substr(0, 8) + ")";
        if (Log::GetCoreLogger())
            CORE_ERROR("{}", what());
    }

    unsigned MissingPipelineCount() { return missingPipelines.load(); }

    std::map<std::string, unsigned> UnannouncedPluginPipelines()
    {
        std::lock_guard lock(faultMutex);
        return pluginPipelines;
    }

    void ReportPluginPipeline(const std::string& plugin, const char* kind, const std::string& key,
                              const std::string& name)
    {
        std::lock_guard lock(faultMutex);
        if (!faults.insert(std::string("Plugin ") + kind + ComputeContentDigest(key.data(), key.size())).second)
            return;
        ++pluginPipelines[plugin];
        if (Log::GetCoreLogger())
            CORE_WARN("Plugin {} built {} pipeline '{}' during play. This may cause a short pause. "
                      "Announce it with IPluginContext::RegisterPipelines to build it while loading.",
                      plugin, kind, name.empty() ? "(unnamed)" : name);
    }

    void CheckPackagedPipelines() { checkPipelines = true; }
    bool CheckingPackagedPipelines() { return checkPipelines && !cooking; }

    void ReportPipelineMiss(const char* kind, const std::string& key, const std::string& detail)
    {
        if (!checkPipelines || cooking)
            return;
        const auto                        digest = ComputeContentDigest(key.data(), key.size());
        const std::lock_guard<std::mutex> lock(faultMutex);
        if (!faults.insert(digest).second)
            return;
        ++missingPipelines;
        display = std::string("Missing ") + kind + " pipeline (" + digest.substr(0, 8) + ")";
        if (Log::GetCoreLogger())
            CORE_ERROR("Game package is missing {} pipeline {} draw={} {}", kind, digest,
                       drawMaterial ? *drawMaterial : "", detail);
    }

    void ReportPipelineFailure(const std::string& name, const std::string& reason)
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        if (!faults.insert("Background pipeline " + name).second)
            return;
        ++failedPipelines;
        display = "Background pipeline " + name + " failed: " + reason;
        if (Log::GetCoreLogger())
            CORE_ERROR("{}", display);
    }

    unsigned FailedPipelineCount()
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        return failedPipelines;
    }

    unsigned MissingShaderCount()
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        return missingShaders;
    }

    std::string ShaderFaultMessage()
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        return display;
    }

    ShaderData RequireShader(ShaderResult result)
    {
        if (auto error = std::get_if<AssetError>(&result))
            throw std::runtime_error(error->Message);
        return std::get<ShaderData>(std::move(result));
    }

    ShaderData LookupShader(const ShaderLibrary& library,
                            const std::string&   key,
                            const std::string&   label,
                            const std::string&   pass,
                            bool                 reflect)
    {
        const auto* code = library.Find(key);
        if (!code)
            throw MissingShader(key, label, pass);
        ShaderData data;
        data.DebugName = label;
        data.Code      = *code;
        if (reflect)
        {
            auto reflection = InspectShaderProgram(data.Code);
            if (auto error = std::get_if<AssetError>(&reflection))
                throw std::runtime_error(error->Message);
            data.Reflection = std::get<std::vector<ShaderStageReflection>>(std::move(reflection));
        }
        return data;
    }

    ShaderProgramCode FragmentCode(const ShaderProgramCode& program)
    {
        for (const auto& module : program.Modules)
            if (module.Stage == ShaderProductStage::Fragment)
                return {{module}};
        throw std::invalid_argument("Surface program has no fragment stage");
    }

    ShaderData LookupFragment(const ShaderLibrary&     library,
                              const ShaderProgramCode& code,
                              ShaderVariantDesc        variant,
                              const char*              pass)
    {
        auto data     = LookupShader(library, ShaderVariantKey(FragmentCode(code), variant), "surface", pass);
        auto fragment = FragmentCode(data.Code);
        data.Code     = code;
        for (auto& module : data.Code.Modules)
            if (module.Stage == ShaderProductStage::Fragment)
                module = std::move(fragment.Modules.front());
        return data;
    }

    ShaderData
    LookupTransform(const ShaderLibrary& library, const ShaderData& source, ShaderVariantDesc variant, const char* pass)
    {
        auto data    = source;
        auto replace = [&](ShaderProgramCode& code) {
            code = LookupShader(library, ShaderVariantKey(code, variant), source.DebugName, pass).Code;
        };
        replace(data.Code);
        // Original bindings can disappear during vertex replacement. Vulkan
        // reflects the selected modules just as it does for compiler output.
        data.Reflection.clear();
        data.DebugSources.clear();
        for (auto& extra : data.Passes)
        {
            replace(extra.Code);
            extra.DebugSources.clear();
            extra.Reflection.clear();
        }
        return data;
    }

    void SetShaderLibrary(std::shared_ptr<const ShaderLibrary> library)
    {
        const std::lock_guard<std::mutex> lock(faultMutex);
        checkPipelines = false;
        faults.clear();
        missingShaders = 0;
        missingPipelines = 0;
        pluginPipelines.clear();
        failedPipelines  = 0;
        display.clear();
        std::atomic_store(&active, std::move(library));
    }
    ShaderCookingScope::ShaderCookingScope() { ++cooking; }
    ShaderCookingScope::~ShaderCookingScope() { --cooking; }
    std::shared_ptr<const ShaderLibrary> GetShaderLibrary() { return cooking ? nullptr : std::atomic_load(&active); }

    std::string ShaderSourceKey(ShaderOperation                           operation,
                                const std::string&                        first,
                                const std::string&                        second,
                                const std::map<std::string, std::string>& includes,
                                uint32_t                                  argument)
    {
#ifdef KANS_COOKED_PLAYER
        // Family rows carry precomputed digests in place of shader text. Fullscreen
        // draws share a vertex stage and pass only the fragment from the row.
        if (operation == ShaderOperation::Graphics || operation == ShaderOperation::Bindless)
        {
            if (operation == ShaderOperation::Graphics && IsContentDigest(first))
                return first;
            if (IsContentDigest(second))
                return second;
        }
        if (operation == ShaderOperation::Compute && IsContentDigest(first))
            return first;
#endif
        Writer writer;
        writer.Text(ShaderVariantKey({}, {operation, argument}));
        writer.Text(first);
        writer.Text(second);
        std::set<std::string> used;
        const auto            visit =
            [&](const auto& self, const std::string& source, const std::filesystem::path& parent) -> void {
            if (includes.empty())
                return;
            std::istringstream lines(source);
            std::string        line;
            while (std::getline(lines, line))
            {
                auto at = line.find_first_not_of(" \t");
                if (at == std::string::npos || line[at] != '#')
                    continue;
                at = line.find_first_not_of(" \t", at + 1);
                if (at == std::string::npos || line.compare(at, 7, "include") != 0)
                    continue;
                auto begin = line.find_first_not_of(" \t", at + 7);
                if (begin == std::string::npos || line[begin] != '"')
                    continue;
                const auto end  = line.find('"', begin + 1);
                const auto name = line.substr(begin + 1, end - begin - 1);
                auto       found =
                    includes.find((parent / std::filesystem::u8path(name)).lexically_normal().generic_u8string());
                if (found == includes.end())
                    found = includes.find(name);
                if (found != includes.end() && used.insert(found->first).second)
                {
                    writer.Text(found->first);
                    writer.Text(found->second);
                    self(self, found->second, std::filesystem::u8path(found->first).parent_path());
                }
            }
        };
        visit(visit, first, {});
        visit(visit, second, {});
        return ComputeContentDigest(writer.Data);
    }

    void ShaderLibrary::Add(const std::string& key, const ShaderProgramCode& code)
    {
        Check(IsContentDigest(key) && !code.Modules.empty(), "Invalid shader library entry");
        std::set<ShaderProductStage> stages;
        for (const auto& module : code.Modules)
            Check(stages.insert(module.Stage).second, "Duplicate shader stage");
        Check(stages.size() == 1 || (stages.size() == 2 && stages.count(ShaderProductStage::Vertex) &&
                                     stages.count(ShaderProductStage::Fragment)),
              "Incompatible shader stages");
        const auto [it, inserted] = m_Programs.try_emplace(key, code);
        const auto& stored        = it->second.Modules;
        Check(inserted ||
                  std::equal(stored.begin(), stored.end(), code.Modules.begin(), code.Modules.end(), SameModule),
              "Conflicting shader library keys");
    }

    void ShaderLibrary::AddBuiltin(const std::string& key, const ShaderData& data)
    {
        Add(key, data.Code);
        m_Builtins.emplace(key, std::async(std::launch::deferred, [data] { return data; }).share());
    }

    const ShaderData& ShaderLibrary::Builtin(const std::string& key) const
    {
        auto found = m_Builtins.find(key);
        if (found == m_Builtins.end())
            throw MissingShader(key, "built-in material", "surface");
        return found->second.get();
    }

    const ShaderProgramCode* ShaderLibrary::Find(const std::string& key) const
    {
        const auto found = m_Programs.find(key);
        return found == m_Programs.end() ? nullptr : &found->second;
    }

    std::vector<std::byte> ShaderLibrary::Encode(const StoreModule& store) const
    {
        Writer writer;
        writer.Text("KansShaderLibrary");
        writer.Word(store ? 3 : 2);
        writer.Text(GetEngineShaderDigest());
        std::map<std::string, uint32_t>      indices;
        std::vector<const ShaderModuleCode*> modules;
        Writer                               records;
        records.Count(m_Programs.size());
        for (const auto& [key, program] : m_Programs)
        {
            WorkCancellation::Check();
            records.Text(key);
            records.Count(program.Modules.size());
            for (const auto& module : program.Modules)
            {
                const auto digest   = ShaderVariantKey({{module}}, {ShaderOperation::Original});
                auto [it, inserted] = indices.try_emplace(digest, uint32_t(modules.size()));
                if (inserted)
                    modules.push_back(&module);
                else
                    Check(SameModule(*modules[it->second], module), "Conflicting module digests");
                records.Word(it->second);
            }
        }
        writer.Count(modules.size());
        uint32_t index = 0;
        for (auto module : modules)
        {
            WorkCancellation::Check();
            writer.Word(uint32_t(module->Stage));
            writer.Text(module->EntryPoint);
            if (!store)
            {
                writer.Count(module->Words.size());
                for (auto word : module->Words)
                    writer.Word(word);
                continue;
            }
            const auto& words = module->Words.Read();
            writer.Text(ComputeContentDigest(words.data(), words.size() * sizeof(uint32_t)));
            // Vertex bytecode is edited by MakeSurfacePositionInvariant before
            // the material key is computed. Preserve its exact input.
            if (module->Stage == ShaderProductStage::Vertex)
            {
                ValidateModule(*module);
                writer.Count(words.size());
                Bytes binary(words.size() * sizeof(uint32_t));
                std::memcpy(binary.data(), words.data(), binary.size());
                store(index++, std::move(binary));
                continue;
            }
            // Keep the names of resources and their members for material reflection.
            std::set<uint32_t> resources;
            for (size_t pos = 5; pos < words.size();)
            {
                const auto count = words[pos] >> 16;
                Check(count && count <= words.size() - pos, "Invalid shader instruction");
                const auto op = spv::Op(words[pos] & 65535);
                if (op == spv::OpVariable && count >= 4 && words[pos + 3] != spv::StorageClassFunction &&
                    words[pos + 3] != spv::StorageClassPrivate)
                    resources.insert(words[pos + 2]);
                if (op == spv::OpTypeStruct && count >= 2)
                    resources.insert(words[pos + 1]);
                pos += count;
            }
            Check(words.size() >= 5, "Invalid shader header");
            Writer binary;
            for (size_t pos = 0; pos < 5; ++pos)
                binary.Word(words[pos]);
            for (size_t pos = 5; pos < words.size(); pos += words[pos] >> 16)
            {
                const auto op = spv::Op(words[pos] & 65535);
                if (op == spv::OpSource || op == spv::OpSourceContinued || op == spv::OpSourceExtension ||
                    op == spv::OpLine || op == spv::OpNoLine || op == spv::OpModuleProcessed || op == spv::OpString ||
                    (op == spv::OpName && !resources.count(words.at(pos + 1))))
                    continue;
                for (uint32_t i = 0; i < words[pos] >> 16; ++i)
                    binary.Word(words[pos + i]);
            }
            std::vector<uint32_t> finalWords(binary.Data.size() / sizeof(uint32_t));
            std::memcpy(finalWords.data(), binary.Data.data(), binary.Data.size());
            auto finalModule  = *module;
            finalModule.Words = std::move(finalWords);
            ValidateModule(finalModule);
            writer.Count(binary.Data.size() / 4);
            store(index++, std::move(binary.Data));
        }
        writer.Data.insert(writer.Data.end(), records.Data.begin(), records.Data.end());
        // Store the built-in material metadata using the existing product codec.
        // Its stage table is already in the shared module pool.
        writer.Count(m_Builtins.size());
        for (const auto& [key, pending] : m_Builtins)
        {
            WorkCancellation::Check();
            const auto& data    = pending.get();
            auto encoded = EncodeShaderProduct(data.Code,
                                               data.ParameterDefaults,
                                               data.ParameterHints,
                                               data.TextureFallbacks,
                                               data.Groups,
                                               data.Passes,
                                               data.OutputSpace);
            if (auto error = std::get_if<AssetError>(&encoded))
                throw std::runtime_error(error->Message);
            const auto& bytes = std::get<Bytes>(encoded);
            Bytes       prefix;
            AppendShaderModules(prefix, data.Code, 7);
            Check(bytes.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), bytes.begin()),
                  "Incompatible built-in shader metadata");
            writer.Text(key);
            writer.Word(data.HasSurface);
            writer.Text(data.RayTracingWarning);
            writer.Text({reinterpret_cast<const char*>(bytes.data() + prefix.size()), bytes.size() - prefix.size()});
        }
        return writer.Finish();
    }

    ShaderLibrary ShaderLibrary::Decode(const std::vector<std::byte>& bytes, const ReadModule& read)
    {
        Reader reader(bytes);
        Check(reader.Text() == "KansShaderLibrary" && reader.Word() == (read ? 3u : 2u) &&
                  reader.Text() == GetEngineShaderDigest(),
              "Incompatible shader library");
        std::vector<ShaderModuleCode> modules;
        for (auto count = reader.Count(32); count; --count)
        {
            ShaderModuleCode module;
            module.Stage      = ShaderProductStage(reader.Word());
            module.EntryPoint = reader.Text();
            if (read)
            {
                auto       digest = reader.Text();
                const auto length = reader.Word();
                Check(IsContentDigest(digest) && length >= 5, "Invalid packaged shader");
                module.Words =
                    ShaderWords::Deferred(std::move(digest), [read, index = uint32_t(modules.size()), length] {
                        const auto binary = read(index);
                        Check(binary.size() == uint64_t(length) * 4, "Incomplete packaged shader");
                        std::vector<uint32_t> words(length);
                        std::memcpy(words.data(), binary.data(), binary.size());
                        return words;
                    });
            }
            else
            {
                auto& output = module.Words.Edit();
                output.resize(reader.Count());
                for (auto& word : output)
                    word = reader.Word();
                ValidateModule(module);
            }
            modules.push_back(std::move(module));
        }
        ShaderLibrary library;
        for (auto count = reader.Count(76); count; --count)
        {
            auto key = reader.Text();
            Check(!library.Find(key), "Duplicate shader key");
            ShaderProgramCode code;
            auto              stages = reader.Count();
            Check(stages <= 2, "Too many stages in shader program");
            while (stages--)
            {
                auto index = reader.Word();
                Check(index < modules.size(), "Invalid shader module reference");
                code.Modules.push_back(modules[index]);
            }
            library.Add(key, code);
        }
        for (auto count = reader.Count(80); count; --count)
        {
            const auto  key     = reader.Text();
            const auto* program = library.Find(key);
            Check(program && !library.m_Builtins.count(key), "Invalid built-in shader reference");
            const auto surface = reader.Word();
            Check(surface <= 1, "Invalid surface flag");
            const auto warning = reader.Text();
            const auto tail    = reader.Text();
            auto       decode  = [code = *program, surface, warning, tail] {
                Bytes product;
                AppendShaderModules(product, code, 7);
                for (char c : tail)
                    product.push_back(std::byte(c));
                auto data              = RequireShader(DecodeShaderProduct(product.data(), product.size()));
                data.HasSurface        = surface != 0;
                data.RayTracingWarning = warning;
                data.Code              = code;
                return data;
            };
            auto pending = std::async(std::launch::deferred, std::move(decode)).share();
            if (!read)
                pending.get();
            library.m_Builtins.emplace(key, std::move(pending));
        }
        reader.Finish();
        return library;
    }
} // namespace Kans

namespace Kans::RenderHardware
{
#ifndef KANS_COOKED_PLAYER
    ShaderData CompileRayTracingShader(ShaderProductStage stage, const std::string& source, const std::string& name)
    {
        if (auto library = GetShaderLibrary())
            return LookupShader(
                *library, ShaderSourceKey(ShaderOperation::Ray, source, {}, {}, uint32_t(stage)), name, "ray tracing");
        constexpr shaderc_shader_kind kinds[] = {shaderc_raygen_shader,
                                                 shaderc_intersection_shader,
                                                 shaderc_anyhit_shader,
                                                 shaderc_closesthit_shader,
                                                 shaderc_miss_shader,
                                                 shaderc_callable_shader};
        if (stage < ShaderProductStage::RayGeneration || stage > ShaderProductStage::Callable)
            throw std::invalid_argument("Expected a ray shader stage");
        auto result = CompileRuntimeShader(
            source, kinds[uint32_t(stage) - uint32_t(ShaderProductStage::RayGeneration)], name.c_str());
        if (!result.Error.empty())
            throw std::invalid_argument(result.Error);
        ShaderData data;
        data.DebugName           = name;
        data.DebugSources[stage] = source;
        data.Code.Modules.push_back({stage, "main", std::move(result.Words)});
        return data;
    }
#endif
} // namespace Kans::RenderHardware

namespace Kans
{
    std::string ShaderProgramKey(const ShaderProgramCode& program)
    {
        return ShaderVariantKey(program, {ShaderOperation::Original});
    }
} // namespace Kans
