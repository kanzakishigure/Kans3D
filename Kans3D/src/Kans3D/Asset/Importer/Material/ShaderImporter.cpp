#include "kspch.h"
#include "ShaderImporter.h"
#include <algorithm>
#include <functional>
#include <iomanip>
#include <regex>
#include <shaderc/shaderc.hpp>
#include <spirv_cross/spirv_cross.hpp>
#include "Kans3D/Asset/Product/ShaderProduct.h"
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/Asset/Runtime/ShaderCompileCounter.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/Hash.h"
#include "Kans3D/Core/Utilities/StringUtils.h"
#include "Kans3D/RHI/RayTracing.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "ShaderProgramSource.h"

namespace Kans
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr uint64_t MaximumFileBytes  = 1024 * 1024;
        constexpr uint64_t MaximumTotalBytes = 16 * 1024 * 1024;

        // Shader sources by asset-root-relative name. In discovery mode files are
        // read from disk on first use; in import mode only declared inputs exist.
        class ShaderInputs
        {
        public:
            ShaderInputs(const ImportContext& context, bool discover, bool embedded = false) :
                m_Context(context), m_Discover(discover), m_Embedded(embedded)
            {}

            void Add(const std::string& name, const std::string& text) { m_Texts.emplace(name, text); }

            // Returns the text for a relative name, or nullptr if unavailable.
            const std::string* Find(const std::string& name)
            {
                const auto found = m_Texts.find(name);
                if (found != m_Texts.end())
                    return &found->second;
                if (m_Embedded)
                    return nullptr; // Internal programs resolve exclusively from supplied memory.
                auto file   = (m_Context.AssetRoot / fs::u8path(name)).lexically_normal();
                bool plugin = name.rfind("__plugins__/", 0) == 0;
                if (plugin)
                {
                    const auto end = name.find('/', 12);
                    if (end == std::string::npos)
                        return nullptr;
                    const auto root = m_Context.ShaderIncludeRoots.find(name.substr(12, end - 12));
                    if (root == m_Context.ShaderIncludeRoots.end())
                        return nullptr;
                    auto resolved = ResolveProductFile(root->second, AssetPath(fs::u8path(name.substr(end + 1))));
                    if (std::holds_alternative<AssetError>(resolved))
                        return nullptr;
                    file = std::get<fs::path>(resolved);
                }
                if (!m_Discover && file != m_Context.SourceFile.lexically_normal() &&
                    !m_Context.SourceInputs.count(file))
                {
                    m_Undeclared = file;
                    return nullptr;
                }
                auto bytes = ReadProductFile(file, MaximumFileBytes);
                if (std::holds_alternative<AssetError>(bytes))
                    return nullptr;
                const auto& value = std::get<std::vector<std::byte>>(bytes);
                if (value.empty() || m_TotalBytes + value.size() > MaximumTotalBytes ||
                    std::find(value.begin(), value.end(), std::byte {0}) != value.end())
                    return nullptr;
                m_TotalBytes += value.size();
                if (file != m_Context.SourceFile.lexically_normal())
                {
                    if (plugin)
                        m_PluginFiles.emplace(file, PluginShaderSourceID(name.substr(12)));
                    else
                        m_Files.push_back(file);
                }
                return &m_Texts.emplace(name, std::string(reinterpret_cast<const char*>(value.data()), value.size()))
                            .first->second;
            }
            // Relative name of a file inside the asset root, or empty if outside.
            std::string NameOf(const fs::path& file) const
            {
                const AssetPath logical(file.lexically_normal().lexically_relative(m_Context.AssetRoot));
                return logical.IsValid() ? logical.ToString() : std::string();
            }
            const std::vector<fs::path>& Files() const { return m_Files; }
            const std::map<fs::path, SourceAssetID>& PluginFiles() const { return m_PluginFiles; }
            const std::string*                       PluginInclude(const std::string& name)
            {
                const auto slash = name.find('/');
                if (slash == std::string::npos || !m_Context.ShaderIncludeRoots.count(name.substr(0, slash)))
                    return nullptr;
                const AssetPath local(fs::u8path(name.substr(slash + 1)));
                return local.IsValid() ? Find("__plugins__/" + name.substr(0, slash) + "/" + local.ToString()) :
                                         nullptr;
            }
            const std::string*           FindEmbeddedRoot(const std::string& name) const
            {
                const auto found = m_Texts.find(name);
                return m_Embedded && found != m_Texts.end() ? &found->second : nullptr;
            }
            const fs::path&              Undeclared() const { return m_Undeclared; }

        private:
            const ImportContext&               m_Context;
            bool                               m_Discover;
            bool                               m_Embedded;
            std::map<std::string, std::string> m_Texts;
            std::vector<fs::path>              m_Files;
            std::map<fs::path, SourceAssetID>  m_PluginFiles;
            fs::path                           m_Undeclared;
            uint64_t                           m_TotalBytes = 0;
        };

        // Resolves relative #include directives through ShaderInputs.
        class Includer final : public shaderc::CompileOptions::IncluderInterface
        {
        public:
            explicit Includer(ShaderInputs& inputs) : m_Inputs(inputs) {}

            shaderc_include_result*
            GetInclude(const char* requested, shaderc_include_type type, const char* requesting, size_t depth) override
            {
                try
                {
                    if (!requested || !requesting || depth > 16)
                        return Failure("Invalid include");
                    const std::string name(requested);
                    if (type == shaderc_include_type_standard)
                    {
                        // Engine headers are covered by GetEnvironmentFingerprint(), not project file inputs.
                        const auto* text = FindEngineShaderInclude(name);
                        if (text)
                            return Result(name, *text);
                        text = m_Inputs.PluginInclude(name);
                        if (text)
                            return Result("__plugins__/" + name, *text);
                        m_Error = "Plugin " + name.substr(0, name.find('/')) +
                                  " is disabled, unavailable, or has no shader include " + name;
                        return Failure(m_Error.c_str());
                    }
                    if (name.empty() || name.find('\\') != std::string::npos || name.find(':') != std::string::npos)
                        return Failure("Invalid include path");
                    const auto relative = (fs::u8path(requesting).parent_path() / fs::u8path(name)).lexically_normal();
                    const AssetPath logical(relative);
                    const auto*     text = logical.IsValid() ? m_Inputs.Find(logical.ToString()) : nullptr;
                    // Embedded programs may supply virtual include roots, never filesystem roots.
                    if (!text)
                        if (const auto* rootText = m_Inputs.FindEmbeddedRoot(name))
                            return Result(name, *rootText);
                    if (!text)
                        return Failure("Include not found or not declared");
                    if (logical.GetPath().extension() == ".matparams")
                    {
                        const auto source = logical.ToString();
                        auto       found  = m_Collections.find(source);
                        if (found == m_Collections.end())
                        {
                            const auto parsed = ParseMaterialParameterCollection(*text);
                            if (const auto* error = std::get_if<AssetError>(&parsed))
                            {
                                m_Error = error->Message;
                                return Failure(m_Error.c_str());
                            }
                            found = m_Collections
                                        .emplace(source,
                                                 MakeMaterialParameterInclude(
                                                     std::get<MaterialParameterCollection>(parsed), source))
                                        .first;
                        }
                        return Result(source, found->second);
                    }
                    return Result(logical.ToString(), *text);
                }
                catch (...)
                {
                    return Failure("Include failed");
                }
            }
            void ReleaseInclude(shaderc_include_result* result) override
            {
                if (result && result != &m_Failure)
                    delete static_cast<Owned*>(result->user_data);
            }

        private:
            struct Owned
            {
                std::string            Name;
                shaderc_include_result Result;
            };
            // `text` must outlive the compilation.
            shaderc_include_result* Result(std::string name, const std::string& text)
            {
                auto* value                      = new Owned {std::move(name), {}};
                value->Result.source_name        = value->Name.c_str();
                value->Result.source_name_length = value->Name.size();
                value->Result.content            = text.data();
                value->Result.content_length     = text.size();
                value->Result.user_data          = value;
                return &value->Result;
            }
            shaderc_include_result* Failure(const char* message) noexcept
            {
                m_Failure = {"", 0, message, std::strlen(message), nullptr};
                return &m_Failure;
            }
            std::map<std::string, std::string> m_Collections;
            std::string            m_Error;
            ShaderInputs&          m_Inputs;
            shaderc_include_result m_Failure {};
        };

        // Keep raster-only lighting out of the closest-hit translation unit.
        // Specialize reflected material loads, leaving the authored block and its defaults
        // intact. Shaderc emits a member access chain followed by a scalar or vector load.
        // Use the same module for single draws, instancing, depth, shadows and velocity.
        void SpriteParameterLoads(ShaderModuleCode& module)
        {
            spirv_cross::Compiler reflection(module.Words);
            const auto            resources = reflection.get_shader_resources();
            uint32_t              block = 0, structure = 0, data = 0, value = 0, triple = 0, quad = 0;
            for (const auto& buffer : resources.uniform_buffers)
                if (reflection.get_decoration(buffer.id, spv::DecorationDescriptorSet) == 1)
                {
                    if (block)
                        return;
                    block     = buffer.id;
                    structure = buffer.base_type_id;
                }
            for (const auto& input : resources.stage_inputs)
            {
                if (input.name == "kans_SpriteData")
                {
                    data   = input.id;
                    triple = input.base_type_id;
                }
                if (input.name == "kans_RendererValue")
                {
                    value = input.id;
                    quad  = input.base_type_id;
                }
            }
            if (!block || !data || !value)
                return;
            auto&                                             words  = module.Words.Edit();
            uint32_t                                          scalar = 0, boolean = 0, id = words[3];
            std::map<uint32_t, uint32_t>                      constants;
            std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers;
            std::vector<uint32_t>                             declarations, body;
            auto emit = [](auto& out, spv::Op op, std::initializer_list<uint32_t> args) {
                out.push_back(uint32_t(args.size() + 1) << 16 | uint32_t(op));
                out.insert(out.end(), args.begin(), args.end());
            };
            size_t      functions = 0;
            const auto& layout    = reflection.get_type(structure);
            for (size_t at = 5; at < words.size(); at += words[at] >> 16)
            {
                const auto op    = spv::Op(words[at] & 0xffff);
                const auto count = words[at] >> 16;
                if (op == spv::OpTypeFloat && words[at + 2] == 32)
                    scalar = words[at + 1];
                if (op == spv::OpTypeBool)
                    boolean = words[at + 1];
                if (op == spv::OpConstant && count == 4)
                    constants[words[at + 2]] = words[at + 3];
                if (op == spv::OpFunction && !functions)
                    functions = at;
                if (!functions)
                    continue;
                if ((op == spv::OpAccessChain || op == spv::OpInBoundsAccessChain) && (count == 5 || count == 6) &&
                    words[at + 3] == block && constants.count(words[at + 4]))
                {
                    const auto  member = constants.at(words[at + 4]);
                    const auto& type   = reflection.get_type(layout.member_types[member]);
                    if (type.basetype == spirv_cross::SPIRType::Float && type.width == 32 && type.columns == 1 &&
                        type.array.empty() && (count == 5 || constants.count(words[at + 5])))
                        pointers[words[at + 2]] = {reflection.type_struct_member_offset(layout, member),
                                                   count == 5 ? 0u : constants.at(words[at + 5])};
                }
                if (op != spv::OpLoad || !pointers.count(words[at + 3]))
                {
                    body.insert(body.end(), words.begin() + at, words.begin() + at + count);
                    continue;
                }
                const auto [offset, lane] = pointers.at(words[at + 3]);
                const auto type = words[at + 1], result = words[at + 2];
                const auto width    = reflection.get_type(type).vecsize;
                const auto expected = id++, info = id++, flag = id++, use = id++, payload = id++, original = id++;
                emit(
                    declarations, spv::OpConstant, {scalar, expected, glm::floatBitsToUint(-64.f - float(offset / 4))});
                emit(body, spv::OpLoad, {type, original, words[at + 3]});
                emit(body, spv::OpLoad, {triple, info, data});
                emit(body, spv::OpCompositeExtract, {scalar, flag, info, 0});
                emit(body, spv::OpFOrdEqual, {boolean, use, flag, expected});
                emit(body, spv::OpLoad, {quad, payload, value});
                auto selected = payload;
                if (width < 4)
                {
                    selected = id++;
                    if (width == 1)
                        emit(body, spv::OpCompositeExtract, {type, selected, payload, lane});
                    else if (width == 2)
                        emit(body, spv::OpVectorShuffle, {type, selected, payload, payload, 0, 1});
                    else
                        emit(body, spv::OpVectorShuffle, {type, selected, payload, payload, 0, 1, 2});
                }
                emit(body, spv::OpSelect, {type, result, use, selected, original});
            }
            if (!declarations.empty())
            {
                words.resize(functions);
                words[3] = id;
                words.insert(words.end(), declarations.begin(), declarations.end());
                words.insert(words.end(), body.begin(), body.end());
            }
        }

        std::string SurfaceFragment(const ShaderStageSource& source, const std::string& pass)
        {
            std::string text = ShaderText::SurfaceHeader;
            text += "#include \"" + source.Path.ToString() + "\"\n";
            if (!source.Lighting.empty())
                text += "#include \"" + source.Lighting + "\"\n";
            if (pass == "DepthNormals")
                text += "#include <Kans3D/DepthNormals.glsl>\n#include <Kans3D/SpriteCoverage.glsl>\n";
            if (pass.empty() || pass == "DepthNormals" || pass == "Outline")
                text += "layout(location=0) out vec4 o_Color;\n";
            text += ShaderText::SurfaceMain;
            if (pass == "DepthNormals")
                text += "    if (KansSpriteCoverage(i.WorldPosition,s.Opacity,o_Color)) return;\n"
                        "    o_Color = KansNormalRoughness(s.Normal,s.Roughness);\n";
            if (pass == "Outline")
                text += "    o_Color = vec4(0,0,0,s.Opacity);\n";
            if (pass == "ShadowCaster")
                text += "    if (kans_SpriteMode < 0.0 && (u_Object.MaterialRender.x == 2.0 || "
                        "u_Object.MaterialRender.x >= 6.0) && s.Opacity <= 0.0) discard;\n"
                        "    KansWriteShadowDepth(i.WorldPosition);\n";
            if (pass.empty())
            {
                if (!source.Lighting.empty())
                    text += "    vec3 color = Lighting(s,KansLightingContext(i,view,i.ObjectToWorld[3].xyz));\n";
                else
                    text += ShaderText::SurfacePbr;
                text += ShaderText::SurfaceOutput;
            }
            return text + "}\n";
        }

        std::string CheckSurface(ShaderInputs& inputs, const ShaderStageSource& source,
                                 const std::string& manifest, bool discoverOnly, std::string* hitSource = nullptr)
        {
            const bool alternate = !source.SurfaceRT.empty();
            const auto file = alternate ? source.SurfaceRT : source.Path.ToString();
            const auto entry = alternate ? "SurfaceRayTraced" : "Surface";
            const std::string probe = std::string(ShaderText::SurfaceHitProbe) + file + "\"\nvoid main(){ KansSurfaceInput i; KansSurface s = " + entry + "(i); }\n";
            shaderc::CompileOptions options;
            options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
            options.SetIncluder(std::make_unique<Includer>(inputs));
            thread_local shaderc::Compiler compiler;
            const auto expanded = compiler.PreprocessGlsl(probe, shaderc_closesthit_shader, manifest.c_str(), options);
            if (discoverOnly)
                return {};
            std::string error = expanded.GetErrorMessage();
            if (expanded.GetCompilationStatus() == shaderc_compilation_status_success)
            {
                try
                {
                    // Check expanded tokens so macros and includes cannot hide implicit gradients.
                    // Hit shaders use explicit textureLod (fixed mip zero for Standard).
                    const std::string code(expanded.cbegin(), expanded.cend());
                    static const std::regex raster(
                        R"(\b((?:dFdx|dFdy|fwidth)(?:Fine|Coarse)?|texture(?:Proj|Offset|ProjOffset)?|textureQueryLod)\s*\(|\b(gl_FragCoord|gl_FrontFacing|gl_PointCoord|gl_SampleID|gl_SamplePosition)\b)");
                    std::smatch match;
                    if (std::regex_search(code, match, raster))
                        throw std::invalid_argument("Raster-only construct " + match.str(0));
                    RenderHardware::CompileRayTracingShader(ShaderProductStage::ClosestHit, code, file);
                    if (hitSource)
                    {
                        std::string body(expanded.cbegin(), expanded.cend());
                        body.resize(body.rfind("void main"));
                        // Discard the probe's common contract. The renderer supplies it
                        // before embedding this preprocessed material in either hit stage.
                        auto contextEnd = body.find('}', body.find("struct KansLightingContext"));
                        body.erase(0, body.find(';', contextEnd) + 1);
                        *hitSource = body + "\n#define KANS_EVALUATE " + entry + "\n";
                    }
                    return {};
                }
                catch (const std::invalid_argument& e) { error = e.what(); }
            }
            return ("Ray tracing cannot compile " + file +
                    ". Provide a closest-hit compatible SurfaceRayTraced() via surface_rt= or fix the indicated construct. " +
                    error).substr(0,4096);
        }

        // Inspect expanded user tokens so includes, comments and inactive branches follow shaderc.
        std::optional<AssetError>
        CheckUIFragment(const std::string& expanded, const std::string& manifest, std::string& resourceLocation)
        {
            std::istringstream      lines(expanded);
            std::string             line, file = manifest;
            size_t                  number = 0;
            static const std::regex forbidden(
                R"(\b(kansUI\w*|main|gl_FragDepth|gl_SampleMask|push_constant|buffer)\b)");
            static const std::regex resourceType(
                R"(\b([iu]?(?:sampler|texture|image)(?:1D|2D|3D|Cube|Buffer)(?:Rect|MS|Array|Shadow)*|)"
                R"([iu]?subpassInput(?:MS)?|sampler|samplerShadow|atomic_uint|accelerationStructureEXT)\b)");
            while (std::getline(lines, line))
            {
                ++number;
                if (line.rfind("#line ", 0) == 0)
                {
                    std::istringstream directive(line.substr(6));
                    size_t             next = 0;
                    if (directive >> next)
                    {
                        number = next ? next - 1 : 0;
                        std::string source;
                        if (directive >> std::quoted(source))
                            file = source;
                    }
                    continue;
                }
                if (file == manifest)
                    continue;
                const auto location = file + ":" + std::to_string(number) + ": ";
                if (line.find("uniform") != std::string::npos)
                    resourceLocation = location;
                std::smatch match;
                for (std::sregex_iterator token(line.begin(), line.end(), resourceType), end; token != end; ++token)
                    if (token->str() != "sampler2D")
                        return AssetError {AssetErrorCode::InvalidData,
                                           location + "unsupported UI resource " + token->str()};
                if (std::regex_search(line, match, forbidden))
                    return AssetError {AssetErrorCode::InvalidData,
                                       location + "UI fragment cannot declare or use " + match.str()};
            }
            return {};
        }

        // Compiles the source (a stage file or a .shaderprog listing stage files and
        // parameter defaults).
        std::variant<ShaderData, AssetError> CompileShader(const ImportContext& context,
                                                           ShaderInputs&        inputs,
                                                           bool                 discoverOnly   = false,
                                                           std::string_view     profileName    = {},
                                                           std::string_view     embeddedInputs = {})
        {
            if (GetShaderLibrary())
                return AssetError {AssetErrorCode::NotImplemented, "Shader source import is disabled with a shader library"};
            auto extension = context.SourceFile.extension().u8string();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (extension != ".vert" && extension != ".frag" && extension != ".comp" && extension != ".shaderprog")
                return AssetError {AssetErrorCode::InvalidArgument, "Unsupported Shader source extension"};
            const auto  primaryName = inputs.NameOf(context.SourceFile);
            const auto* primary     = primaryName.empty() ? nullptr : inputs.Find(primaryName);
            if (!primary)
                return AssetError {AssetErrorCode::NotFound, "Cannot read Shader source"};

            struct ModuleSource
            {
                ShaderProductStage Stage;
                std::string        Name;
                ShaderProgramCode* Code;
                std::string Generated;
            };
            std::vector<ModuleSource>                               modules;
            ShaderData                                              shader;
            shader.DebugName = context.SourceFile.generic_u8string();
            if (extension == ".shaderprog")
            {
                auto domain = ParseShaderProgramDomain(*primary);
                if (auto* error = std::get_if<AssetError>(&domain))
                    return AssetError {error->Code, primaryName + ":" + error->Message};
                shader.Domain    = std::get<ShaderDomainSource>(domain).Domain;
                shader.PostStage = std::get<ShaderDomainSource>(domain).Stage;
                if (shader.Domain == ShaderDomain::PostProcess)
                {
                    inputs.Add("__KansPost.vert", ShaderText::ImporterPostVertex);
                    modules.push_back({ShaderProductStage::Vertex, "__KansPost.vert", &shader.Code});
                }
                auto space = ParseShaderOutputSpace(*primary);
                if (auto* error = std::get_if<AssetError>(&space))
                    return *error;
                shader.OutputSpace = std::get<ShaderOutputSpace>(space);
                auto parsed = ParseShaderProgramSource(*primary);
                if (auto* error = std::get_if<AssetError>(&parsed))
                    return std::move(*error);
                auto defaults = ParseShaderProgramDefaults(*primary);
                if (auto* error = std::get_if<AssetError>(&defaults))
                    return std::move(*error);
                shader.ParameterDefaults = std::get<ShaderParameterDefaults>(std::move(defaults));
                auto hints               = ParseShaderProgramHints(*primary);
                if (auto* error = std::get_if<AssetError>(&hints))
                    return std::move(*error);
                shader.ParameterHints = std::get<ShaderParameterHints>(std::move(hints));
                auto fallbacks        = ParseShaderProgramTextureFallbacks(*primary);
                if (auto* error = std::get_if<AssetError>(&fallbacks))
                    return std::move(*error);
                auto groups = ParseShaderProgramGroups(*primary);
                if (auto* error = std::get_if<AssetError>(&groups))
                    return *error;
                shader.Groups           = std::get<std::vector<MaterialParameterGroup>>(std::move(groups));
                shader.TextureFallbacks = std::get<ShaderTextureFallbacks>(std::move(fallbacks));
                const auto& stages = std::get<std::vector<ShaderStageSource>>(parsed);
                shader.HasSurface = stages.front().Surface;
                if (shader.Domain == ShaderDomain::UI)
                {
                    std::string       fragment = ShaderText::UIFragment;
                    const std::string marker   = "KansUIFragment.glsl";
                    fragment.replace(fragment.find(marker), marker.size(), stages.front().Path.ToString());
                    modules.push_back({ShaderProductStage::Vertex, primaryName, &shader.Code, ShaderText::UIVertex});
                    modules.push_back({ShaderProductStage::Fragment, primaryName, &shader.Code, std::move(fragment)});
                }
                else if (!shader.HasSurface)
                    for (const auto& stage : stages)
                        modules.push_back(
                            {stage.Stage,
                             (fs::u8path(primaryName).parent_path() / stage.Path.GetPath()).generic_u8string(),
                             &shader.Code});
                auto passes = ParseShaderProgramPasses(*primary);
                if (auto* error = std::get_if<AssetError>(&passes))
                    return *error;
                const auto& sources = std::get<std::vector<ShaderPassSource>>(passes);
                shader.Passes.reserve(sources.size() + 4);
                if (shader.HasSurface)
                {
                    const auto& surface = stages.back();
                    shader.RayTracingWarning = CheckSurface(inputs, surface, primaryName, discoverOnly, &shader.RaySurfaceSource);
                    const auto generate = [&](ShaderProgramCode* target, const std::string& tag) {
                        std::string vertex = ShaderText::StandardVertex;
                        vertex.insert(vertex.find('\n') + 1, "#define KANS_CUSTOM_SURFACE\n");
                        if (tag == "Outline")
                            vertex.insert(vertex.rfind('}'), ShaderText::SurfaceOutline);
                        modules.push_back({ShaderProductStage::Vertex, primaryName, target, std::move(vertex)});
                        modules.push_back({ShaderProductStage::Fragment, primaryName, target, SurfaceFragment(surface, tag)});
                    };
                    generate(&shader.Code, {});
                    for (const auto* tag : {"DepthOnly", "ShadowCaster", "DepthNormals", "Outline"})
                    {
                        if (std::any_of(sources.begin(), sources.end(), [&](const auto& p) { return p.Tag == tag; }))
                            continue;
                        ShaderPassState state;
                        if (std::string_view(tag) == "Outline")
                        {
                            if (!surface.GenerateOutline)
                                continue;
                            state.Cull = ShaderCullMode::Front;
                            state.DepthWrite = false;
                            state.DepthCompare = ShaderDepthCompare::LessEqual;
                        }
                        shader.Passes.push_back({tag, tag, {}, state, {}});
                        generate(&shader.Passes.back().Code, tag);
                    }
                }
                for (const auto& source : sources)
                {
                    shader.Passes.push_back({source.Name, source.Tag, {}, source.State, {}});
                    for (const auto& stage : source.Stages)
                        modules.push_back(
                            {stage.Stage,
                             (fs::u8path(primaryName).parent_path() / stage.Path.GetPath()).generic_u8string(),
                             &shader.Passes.back().Code});
                }
            }
            else
                modules.push_back({extension == ".vert" ? ShaderProductStage::Vertex :
                                   extension == ".frag" ? ShaderProductStage::Fragment :
                                                          ShaderProductStage::Compute,
                                   primaryName,
                                   &shader.Code});

            std::string resourceLocation;
            std::string spriteBinding;
            for (auto& [stage, name, code, generated] : modules)
            {
                if (!spriteBinding.empty() && stage == ShaderProductStage::Fragment && !generated.empty())
                    generated.insert(generated.find('\n') + 1, spriteBinding);
                const auto* text = generated.empty() ? inputs.Find(name) : &generated;
                if (!text)
                    return AssetError {AssetErrorCode::NotFound, "Cannot read Shader stage source " + name};
                // Keep shaderc's compiler initialization alive across an import worker's
                // sources; repeated startup checks otherwise initialize it for every stage.
                thread_local shaderc::Compiler compiler;
                shaderc::CompileOptions options;
                options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
                options.SetTargetSpirv(shaderc_spirv_version_1_5);
                options.SetWarningsAsErrors();
                if (shader.Domain == ShaderDomain::UI)
                    options.AddMacroDefinition("kansUIMaterial", "1");
                if (stage == ShaderProductStage::Fragment)
                    options.AddMacroDefinition(ShaderText::Depth_KANS_FRAGMENT_STAGE);
                options.SetIncluder(std::make_unique<Includer>(inputs));
                const auto kind     = stage == ShaderProductStage::Vertex   ? shaderc_vertex_shader :
                                      stage == ShaderProductStage::Fragment ? shaderc_fragment_shader :
                                                                              shaderc_compute_shader;
                const bool renderTexture = stage == ShaderProductStage::Fragment && code == &shader.Code &&
                                           shader.Domain == ShaderDomain::Surface;
                // Discovery runs even on fingerprint hits. Resolve conditional and nested
                // includes without generating SPIR-V that the cache check would discard.
                const bool uiFragment = shader.Domain == ShaderDomain::UI && stage == ShaderProductStage::Fragment;
                if (discoverOnly || uiFragment)
                {
                    const auto preprocessed = compiler.PreprocessGlsl(*text, kind, name.c_str(), options);
                    if (preprocessed.GetCompilationStatus() != shaderc_compilation_status_success)
                        return AssetError {AssetErrorCode::InvalidData,
                                           "Shader preprocessing failed: " +
                                               preprocessed.GetErrorMessage().substr(0, 4096)};
                    if (uiFragment)
                        if (auto error =
                                CheckUIFragment({preprocessed.cbegin(), preprocessed.cend()}, name, resourceLocation))
                            return *error;
                    if (renderTexture)
                    {
                        options.AddMacroDefinition("KANS_RENDER_TEXTURE", "1");
                        const auto variant = compiler.PreprocessGlsl(*text, kind, name.c_str(), options);
                        if (variant.GetCompilationStatus() != shaderc_compilation_status_success)
                            return AssetError {AssetErrorCode::InvalidData, variant.GetErrorMessage()};
                    }
                    if (discoverOnly)
                        continue;
                }
                const auto* sourceName   = name.c_str();
                const auto  label        = profileName.empty() ? std::string_view(name) : profileName;
                std::string optionsKey   = "vulkan1.2;warnings-as-errors";
                if (stage == ShaderProductStage::Fragment)
                    optionsKey += ";KANS_FRAGMENT_STAGE";
                const auto compileStage = [&](bool variant) -> RuntimeShaderCompilation {
                    if (!embeddedInputs.empty())
                    {
                        auto key = optionsKey;
                        if (variant)
                            key += ";KANS_RENDER_TEXTURE=1";
                        return CompileRuntimeShader(*text, kind, sourceName, label, options, key, embeddedInputs);
                    }
                    const auto compiled = ProfileShaderCompile(label, [&] {
                        ++ShaderCompilerCalls;
                        return compiler.CompileGlslToSpv(*text, kind, sourceName, options);
                    });
                    if (compiled.GetCompilationStatus() != shaderc_compilation_status_success)
                        return {{}, compiled.GetErrorMessage()};
                    return {{compiled.cbegin(), compiled.cend()}, {}};
                };
                auto compiled = compileStage(false);
                if (compiled.Words.empty())
                {
                    if (!inputs.Undeclared().empty())
                        return AssetError {AssetErrorCode::NotFound,
                                           "Shader input is not declared: " + inputs.Undeclared().u8string()};
                    return AssetError {AssetErrorCode::InvalidData,
                                       "Shader compilation failed: " + compiled.Error.substr(0, 4096)};
                }
                code->Modules.push_back({stage, "main", std::move(compiled.Words)});
                // A procedural Surface need not declare a base map. Reflect the actual
                // program (including user includes) to find a free material binding.
                if (shader.HasSurface && renderTexture)
                {
                    auto inspected = InspectShaderProgram(*code);
                    if (auto* error = std::get_if<AssetError>(&inspected))
                        return *error;
                    const auto resources =
                        MaterialShaderResources(std::get<std::vector<ShaderStageReflection>>(inspected));
                    if (std::none_of(resources.begin(), resources.end(), [](const auto& resource) {
                            return resource.Kind == ShaderBindingKind::CombinedImageSampler &&
                                   resource.Name == "BaseColorMap";
                        }))
                    {
                        uint32_t slot = 0;
                        while (std::any_of(resources.begin(), resources.end(), [&](const auto& resource) {
                            return resource.Binding == slot;
                        }))
                            ++slot;
                        spriteBinding = "#define KANS_SPRITE_BINDING " + std::to_string(slot) + "\n";
                        generated.insert(generated.find('\n') + 1, spriteBinding);
                        auto surface = compileStage(false);
                        if (surface.Words.empty())
                            return AssetError {AssetErrorCode::InvalidData, "Sprite surface: " + surface.Error};
                        code->Modules.back().Words = std::move(surface.Words);
                    }
                }
                if (renderTexture)
                {
                    options.AddMacroDefinition("KANS_RENDER_TEXTURE", "1");
                    auto variant = compileStage(true);
                    if (variant.Words.empty())
                        return AssetError {AssetErrorCode::InvalidData, "RenderTexture fragment: " + variant.Error};
                    shader.RenderTextureCode.Modules.push_back({stage, "main", std::move(variant.Words)});
                }
                if (shader.HasSurface && stage == ShaderProductStage::Fragment && !generated.empty())
                {
                    SpriteParameterLoads(code->Modules.back());
                    if (renderTexture)
                        SpriteParameterLoads(shader.RenderTextureCode.Modules.back());
                }
                if (code == &shader.Code)
                    shader.DebugSources[stage] = *text;
                else
                    for (auto& pass : shader.Passes)
                        if (code == &pass.Code)
                            pass.DebugSources[stage] = *text;
            }
            if (discoverOnly)
                return shader;
            if (shader.Domain == ShaderDomain::UI)
            {
                auto reflection = InspectShaderProgram(shader.Code);
                if (auto error = std::get_if<AssetError>(&reflection))
                    return AssetError {error->Code, resourceLocation + error->Message};
                auto contract = ValidateMaterialShaderInterface(
                    std::get<std::vector<ShaderStageReflection>>(reflection), ShaderDomain::UI);
                if (auto error = std::get_if<AssetError>(&contract))
                    return AssetError {error->Code, resourceLocation + error->Message};
            }
            auto valid = ValidateMaterialShaderPasses(shader.Code, shader.Passes);
            if (auto* error = std::get_if<AssetError>(&valid))
                return *error;
            return shader;
        }

        bool ValidContext(const ImportContext& context)
        {
            return context.SourceFile.is_absolute() && context.AssetRoot.is_absolute() && context.Settings.empty() &&
                   context.ProductsBySource.empty();
        }
    } // namespace

    std::string CheckStandardSurface()
    {
        // Use the exact Standard evaluator up to the raster entry point. The probe
        // supplies #version, the RT stage extension and a closest-hit entry point.
        std::string source = ShaderText::StandardFragment;
        source.erase(0, source.find('\n') + 1);
        source.resize(source.find("void main()"));
        ImportContext context;
        ShaderInputs inputs(context, false, true);
        inputs.Add("Standard.glsl", source);
        return CheckSurface(inputs, {ShaderProductStage::Fragment, AssetPath("Standard.glsl"), true},
                            "Standard.shaderprog", false);
    }

    std::variant<ShaderData, AssetError> CompileEmbeddedShaderProgram(const std::string& manifest,
                                                                      const std::map<std::string, std::string>& stages,
                                                                      std::string_view profileName)
    {
        ImportContext context;
        context.AssetRoot  = "/__kans_engine__";
        context.SourceFile = context.AssetRoot / "Standard.shaderprog";
        ShaderInputs inputs(context, false, true);
        inputs.Add("Standard.shaderprog", manifest);
        std::string embeddedInputs = fmt::format("{}:{}", manifest.size(), manifest);
        for (const auto& [name, source] : stages)
        {
            inputs.Add(name, source);
            embeddedInputs += fmt::format("{}:{}{}:{}", name.size(), name, source.size(), source);
        }
        auto compiled = CompileShader(context, inputs, false, profileName, embeddedInputs);
        if (auto* error = std::get_if<AssetError>(&compiled))
            return *error;
        const auto& shader = std::get<ShaderData>(compiled);
        auto        encoded = EncodeShaderProduct(shader.Code,
                                                  shader.ParameterDefaults,
                                                  shader.ParameterHints,
                                                  shader.TextureFallbacks,
                                                  shader.Groups,
                                                  shader.Passes,
                                                  shader.OutputSpace,
                                                  shader.Domain,
                                                  shader.PostStage,
                                                  shader.RenderTextureCode, shader.HasSurface, shader.RayTracingWarning, shader.RaySurfaceSource);
        if (auto* error = std::get_if<AssetError>(&encoded))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(encoded);
        return DecodeShaderProduct(bytes.data(), bytes.size());
    }

    std::variant<ImportInputs, AssetError> ShaderImporter::DiscoverInputs(const ImportContext& context) const
    {
        if (!ValidContext(context))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid Shader import context"};
        ShaderInputs inputs(context, true);
        auto         compiled = CompileShader(context, inputs, true);
        if (auto* error = std::get_if<AssetError>(&compiled))
            return std::move(*error);
        ImportInputs result;
        result.SourceFiles = inputs.Files();
        result.BuiltinSourceFiles = inputs.PluginFiles();
        return result;
    }

    std::variant<ImportResult, AssetError> ShaderImporter::Import(const ImportContext& context) const
    {
        if (!context.SourceID.IsValid() || !ValidContext(context) || !context.StagingDirectory.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid Shader import context"};
        if (context.Target != "vulkan12")
            return AssetError {AssetErrorCode::NotImplemented, "ShaderImporter requires the vulkan12 target"};
        try
        {
            ShaderInputs inputs(context, false);
            auto         compiled = CompileShader(context, inputs);
            if (auto* error = std::get_if<AssetError>(&compiled))
                return std::move(*error);
            const auto& shader  = std::get<ShaderData>(compiled);
            auto        encoded = EncodeShaderProduct(shader.Code,
                                                      shader.ParameterDefaults,
                                                      shader.ParameterHints,
                                                      shader.TextureFallbacks,
                                                      shader.Groups,
                                                      shader.Passes,
                                                      shader.OutputSpace,
                                                      shader.Domain,
                                                      shader.PostStage,
                                                      shader.RenderTextureCode, shader.HasSurface, shader.RayTracingWarning, shader.RaySurfaceSource);
            if (auto* error = std::get_if<AssetError>(&encoded))
                return std::move(*error);
            auto allocated = AllocateLocalIDs(context.PreviousLocalIDs, {"shader:root"});
            if (auto* error = std::get_if<AssetError>(&allocated))
                return std::move(*error);
            ImportResult result;
            result.LocalIDs  = std::get<LocalIDMap>(std::move(allocated));
            const auto local = result.LocalIDs.at("shader:root");
            result.Products.push_back({local, AssetType::Shader, std::to_string(local) + ".kshd", {}});
            auto written = WriteProductFile(context.StagingDirectory / result.Products[0].StagedFile,
                                            std::get<std::vector<std::byte>>(encoded));
            if (auto* error = std::get_if<AssetError>(&written))
                return std::move(*error);
            return result;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData,
                               "Shader import failed: " + std::string(error.what()).substr(0, 4096)};
        }
    }
} // namespace Kans
