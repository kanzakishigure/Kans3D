#include "kspch.h"
#include "Kans3D/Renderer/Shading/Material/MaterialVariants.h"
#include "DepthNormals.h"
#include <mutex>
#include <shaderc/shaderc.hpp>
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/Library/VulkanGlslCompiler.h"

namespace Kans
{
#ifndef KANS_COOKED_PLAYER
    namespace
    {
        class EngineIncludes final : public shaderc::CompileOptions::IncluderInterface
        {
            struct Include
            {
                std::string            Name;
                shaderc_include_result Result {};
            };

        public:
            shaderc_include_result*
            GetInclude(const char* requested, shaderc_include_type, const char*, size_t) override
            {
                auto* include    = new Include {requested};
                auto& result     = include->Result;
                result.user_data = include;
                if (const auto* text = FindEngineShaderInclude(include->Name))
                {
                    result.source_name        = include->Name.c_str();
                    result.source_name_length = include->Name.size();
                    result.content            = text->data();
                    result.content_length     = text->size();
                }
                else
                {
                    result.source_name    = "";
                    result.content        = "Unknown engine include";
                    result.content_length = std::strlen(result.content);
                }
                return &result;
            }
            void ReleaseInclude(shaderc_include_result* result) override
            {
                delete static_cast<Include*>(result->user_data);
            }
        };
    } // namespace

    std::variant<ShaderData, AssetError>
    MakeTemporalMaskShader(const ShaderProgramCode& code, uint32_t location, const MaterialRenderState& render)
    {
        try
        {
            ShaderData result;
            result.Code      = code;
            result.DebugName = "Temporal material masks";
            for (auto& module : result.Code.Modules)
            {
                if (module.Stage != ShaderProductStage::Fragment)
                    continue;
                VulkanGlslCompiler cross(module.Words);
                std::string color, mask = "kans_GeneratedTemporalResponse";
                bool        authored = false;
                for (const auto& output : cross.get_shader_resources().stage_outputs)
                {
                    if (cross.get_decoration(output.id, spv::DecorationLocation) == 0)
                    {
                        cross.set_name(output.id, "kans_SurfaceColor");
                        color = "kans_SurfaceColor";
                    }
                    if (output.name == "kans_TemporalResponse")
                    {
                        authored = true;
                        mask     = "kans_TemporalResponse";
                        cross.set_decoration(output.id, spv::DecorationLocation, location);
                    }
                }
                auto       source = cross.compile();
                const auto main   = source.find("void main()");
                if (main == std::string::npos || color.empty())
                    throw std::runtime_error("Missing surface color/main");
                source.replace(main, 11, "void kans_TemporalMain()");
                if (!authored)
                    source += "\nlayout(location=" + std::to_string(location) + ") out vec2 " + mask + ";\n";
                // Dithered hair is intentionally not reactive: temporal reconstruction resolves its coverage.
                const auto        response = render.TemporalResponse;
                const std::string reactive = response == MaterialTemporalResponse::Reactive ?
                                                 "0.9" :
                                             render.AlphaMode == MaterialAlphaMode::Additive ?
                                                 "min(0.9, "
                                                 "dot(max(kans_SurfaceColor.rgb,vec3(0)),vec3(0.2126,0.7152,0.0722))*"
                                                 "clamp(kans_SurfaceColor.a,0.0,1.0))" :
                                             IsTransparentMaterial(render.AlphaMode) ?
                                                 "min(0.9,clamp(kans_SurfaceColor.a,0.0,1.0))" :
                                                 "0.0";
                source += "\nvoid main(){" + mask + "=vec2(0); kans_TemporalMain(); " + mask + "=max(clamp(" + mask +
                          ",vec2(0),vec2(1)),vec2(" + reactive + "," +
                          (response == MaterialTemporalResponse::Composition ? "1.0" : "0.0") + "));}\n";
                auto compiled = CompileRuntimeShader(source, shaderc_fragment_shader, "TemporalMasks.frag");
                if (compiled.Words.empty())
                    throw std::runtime_error(compiled.Error);
                module.Words      = std::move(compiled.Words);
                module.EntryPoint = "main";
            }
            return result;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

#endif
    void MakeSurfacePositionInvariant(ShaderData& data)
    {
        if (data.Domain != ShaderDomain::Surface)
            return;
        const auto patch = [](ShaderProgramCode& code) {
            for (auto& module : code.Modules)
            {
                if (module.Stage != ShaderProductStage::Vertex)
                    continue;
                const auto&           words = module.Words.Read();
                std::vector<uint32_t> decorations;
                size_t                insertion = words.size();
                for (size_t at = 5; at < words.size(); at += words[at] >> 16)
                {
                    const auto op = spv::Op(words[at] & 0xffff);
                    // Annotations precede all type declarations in SPIR-V's logical layout.
                    if (op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer)
                        insertion = std::min(insertion, at);
                    const bool member = op == spv::OpMemberDecorate;
                    if (op != spv::OpDecorate && !member)
                        continue;
                    const size_t decoration = at + (member ? 3 : 2);
                    if (words[decoration] != spv::DecorationBuiltIn || words[decoration + 1] != spv::BuiltInPosition)
                        continue;
                    bool invariant = false;
                    for (size_t other = 5; other < words.size(); other += words[other] >> 16)
                        if (spv::Op(words[other] & 0xffff) == op && words[other + 1] == words[at + 1] &&
                            (!member || words[other + 2] == words[at + 2]) &&
                            words[other + (member ? 3 : 2)] == spv::DecorationInvariant)
                            invariant = true;
                    if (!invariant)
                    {
                        decorations.push_back((uint32_t(member ? 4 : 3) << 16) | uint32_t(op));
                        decorations.push_back(words[at + 1]);
                        if (member)
                            decorations.push_back(words[at + 2]);
                        decorations.push_back(spv::DecorationInvariant);
                    }
                }
                if (!decorations.empty())
                {
                    auto& edited = module.Words.Edit();
                    edited.insert(edited.begin() + insertion, decorations.begin(), decorations.end());
                }
            }
        };
        patch(data.Code);
        for (auto& pass : data.Passes)
            patch(pass.Code);
    }

    std::variant<ShaderData, AssetError> MakeStandardDepthNormalsShader(const ShaderData& surface, bool reflections)
    {
        if (auto library = GetShaderLibrary())
            return LookupFragment(
                *library, surface.Code, {ShaderOperation::DepthNormals, uint32_t(reflections)}, "depth normals");
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        bool spriteInputs = surface.HasSurface;
        for (const auto& stage : surface.Reflection)
            if (stage.Stage == ShaderProductStage::Vertex)
                spriteInputs = std::any_of(stage.Outputs.begin(), stage.Outputs.end(),
                                           [](const auto& output) { return output.Location == 11; });
        const auto fragment = [reflections, spriteInputs] {
            // Reuse Standard's parameter ABI and exact tangent/derivative normal evaluation.
            auto text = GetStandardShader().DebugSources.at(ShaderProductStage::Fragment);
            text.resize(text.find("// Forward surface inputs"));
            // Older Standard vertices do not export the sprite varyings at locations 11-13.
            // Keep the original mesh vertex module and use the neutral mesh values.
            if (!spriteInputs)
            {
                const std::string include = "#include <Kans3D/SpriteFragment.glsl>";
                const auto& sprite = *FindEngineShaderInclude("Kans3D/SpriteFragment.glsl");
                text.replace(text.find(include), include.size(),
                             "const vec4 kans_SpriteRect = vec4(0);\n"
                             "const vec3 kans_SpriteData = vec3(0);\n"
                             "const vec3 kans_PreviousWorld = vec3(0);\n" +
                                 sprite.substr(sprite.find("#define kans_SpriteMode")));
            }
            text += ShaderText::Depth_include_Kans3D_DepthNormals_void;
            if (reflections)
                text.insert(text.find('\n') + 1, ShaderText::Depth_ReflectionDefine);
            return text;
        }();
        // Compile only the replacement fragment, once. Never recompile the vertex
        // source: serialized products and patched skin/morph modules are authoritative.
        static std::mutex                                                               mutex;
        const std::lock_guard<std::mutex>                                               lock(mutex);
        static std::array<std::optional<std::variant<ShaderModuleCode, AssetError>>, 4> variants;
        auto& cached = variants[(spriteInputs ? 2 : 0) + (reflections ? 1 : 0)];
        if (!cached)
            cached = [&]() -> std::variant<ShaderModuleCode, AssetError> {
                shaderc::CompileOptions options;
                options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
                options.SetWarningsAsErrors();
                options.AddMacroDefinition(ShaderText::Depth_KANS_FRAGMENT_STAGE);
                options.SetIncluder(std::make_unique<EngineIncludes>());
                auto product = CompileRuntimeShader(fragment,
                                                    shaderc_fragment_shader,
                                                    "StandardDepthNormals.frag",
                                                    {},
                                                    options,
                                                    "vulkan1.2;warnings-as-errors;KANS_FRAGMENT_STAGE",
                                                    {});
                if (product.Words.empty())
                    return AssetError {AssetErrorCode::InvalidData, product.Error};
                return ShaderModuleCode {ShaderProductStage::Fragment, ShaderText::Main, std::move(product.Words)};
            }();
        const auto& compiled = *cached;
        if (const auto* error = std::get_if<AssetError>(&compiled))
            return *error;
        auto result = surface;
        result.Passes.clear();
        result.DebugName                                  = "StandardDepthNormals";
        result.DebugSources[ShaderProductStage::Fragment] = fragment;
        for (auto& module : result.Code.Modules)
            if (module.Stage == ShaderProductStage::Fragment)
                module = std::get<ShaderModuleCode>(compiled);
        return result;
#endif
    }

#ifndef KANS_COOKED_PLAYER
    std::variant<ShaderData, AssetError>
    CompileBindlessStandardShader(std::string name, const std::string& vertex, const std::string& fragment)
    {
        if (auto library = GetShaderLibrary())
            return LookupShader(
                *library, ShaderSourceKey(ShaderOperation::Bindless, vertex, fragment), name, "bindless");
        ShaderData result;
        result.DebugName = std::move(name);
        shaderc::CompileOptions options;
        options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        options.SetWarningsAsErrors();
        options.AddMacroDefinition("KANS_BINDLESS_STANDARD");
        options.SetIncluder(std::make_unique<EngineIncludes>());
        const auto compile = [&](const std::string& text, ShaderProductStage stage, shaderc_shader_kind kind) {
            const auto optionsKey = stage == ShaderProductStage::Fragment ?
                                        "vulkan1.2;warnings-as-errors;KANS_BINDLESS_STANDARD;KANS_FRAGMENT_STAGE" :
                                        "vulkan1.2;warnings-as-errors;KANS_BINDLESS_STANDARD";
            auto product = CompileRuntimeShader(text, kind, result.DebugName.c_str(), {}, options, optionsKey, {});
            if (product.Words.empty())
                return std::optional<AssetError> {AssetError {AssetErrorCode::InvalidData, product.Error}};
            result.Code.Modules.push_back({stage, "main", std::move(product.Words)});
            return std::optional<AssetError> {};
        };
        if (auto error = compile(vertex, ShaderProductStage::Vertex, shaderc_vertex_shader))
            return *error;
        options.AddMacroDefinition(ShaderText::Depth_KANS_FRAGMENT_STAGE);
        if (auto error = compile(fragment, ShaderProductStage::Fragment, shaderc_fragment_shader))
            return *error;
        MakeSurfacePositionInvariant(result);
        return result;
    }
#endif

    const std::variant<ShaderData, AssetError>& GetBindlessStandardShader(bool depth, bool reflections)
    {
        if (auto library = GetShaderLibrary())
            return LookupCachedShader(
                *library,
                ShaderVariantKey({}, BindlessVariant {depth, reflections}.Selection()),
                "Standard bindless",
                false);
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        static std::mutex                                                         mutex;
        const std::lock_guard<std::mutex>                                         lock(mutex);
        static std::array<std::optional<std::variant<ShaderData, AssetError>>, 3> variants;
        auto& cached = variants[depth ? reflections ? 2 : 1 : 0];
        if (!cached)
            cached = [&] {
                const auto& vertex   = GetStandardShader().DebugSources.at(ShaderProductStage::Vertex);
                auto        fragment = GetStandardShader().DebugSources.at(ShaderProductStage::Fragment);
                if (depth)
                {
                    fragment.resize(fragment.find("void main()"));
                    fragment += ShaderText::Depth_include_Kans3D_DepthNormals_void;
                }
                if (reflections)
                    fragment.insert(fragment.find('\n') + 1, ShaderText::Depth_ReflectionDefine);
                return CompileBindlessStandardShader(
                    depth ? "StandardDepthNormals/Bindless" : "Standard/Bindless", vertex, fragment);
            }();
        return *cached;
#endif
    }

    ShaderData MakeScatteringShader(const ShaderProgramCode& code, bool instanced, bool bindless)
    {
        if (auto library = GetShaderLibrary())
        {
            const auto variant = ScatteringVariant {instanced, bindless}.Selection();
            return instanced ? LookupShader(*library, ShaderVariantKey({}, variant), "Standard", "scattering") :
                               LookupFragment(*library, code, variant, "scattering");
        }
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        static std::mutex mutex;
        const std::lock_guard<std::mutex> lock(mutex);
        static std::array<ShaderData, 3> variants;
        auto& cached = variants[bindless ? 2 : instanced ? 1 : 0];
        if (cached.Code.Modules.empty())
        {
            ShaderData result;
            result.DebugName = "Standard diffusion";
            for (auto stage : {ShaderProductStage::Vertex, ShaderProductStage::Fragment})
            {
                const bool vertex = stage == ShaderProductStage::Vertex;
                if (vertex && !instanced)
                    continue;
                auto text = GetStandardShader().DebugSources.at(stage);
                std::string defines = "#define KANS_SCATTER\n";
                if (instanced)
                    defines += "#define KANS_SCATTER_INSTANCE\n";
                if (bindless || vertex)
                    defines += "#define KANS_BINDLESS_STANDARD\n";
                if (!vertex)
                    defines += "#define KANS_FRAGMENT_STAGE\n";
                text.insert(text.find('#', 1), defines);
                shaderc::CompileOptions options;
                options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
                options.SetIncluder(std::make_unique<EngineIncludes>());
                auto product = CompileRuntimeShader(text, vertex ? shaderc_vertex_shader : shaderc_fragment_shader,
                                                    vertex ? "Scatter.vert" : "Scatter.frag", {}, options,
                                                    "vulkan1.2;scatter", {});
                if (product.Words.empty())
                    throw std::runtime_error(product.Error);
                result.Code.Modules.push_back({stage, ShaderText::Main, std::move(product.Words)});
            }
            if (instanced)
                MakeSurfacePositionInvariant(result);
            cached = std::move(result);
        }
        if (instanced)
            return cached;
        // Retain the actual skinning and deformation vertex product.
        ShaderData result = cached;
        result.Code = code;
        for (auto& module : result.Code.Modules)
            if (module.Stage == ShaderProductStage::Fragment)
                module = cached.Code.Modules.front();
        return result;
#endif
    }

#ifndef KANS_COOKED_PLAYER
    static std::variant<ShaderData, AssetError>
    MakeFlagShader(const ShaderProgramCode& code, bool replace, uint32_t location)
    {
        try
        {
            ShaderData result;
            result.Code      = code;
            result.DebugName = replace ? "DepthOnlyPrepass" : "PrepassNormalInvalidation";
            for (auto& module : result.Code.Modules)
                if (module.Stage == ShaderProductStage::Fragment)
                {
                    VulkanGlslCompiler cross(module.Words);
                    const auto outputs = cross.get_shader_resources().stage_outputs;
                    if (replace && !outputs.empty())
                        cross.set_name(outputs[0].id, ShaderText::Depth_kans_PrepassFlag);
                    std::string source = cross.compile();
                    const auto  main   = source.find("void main()");
                    if (main == std::string::npos)
                        throw std::runtime_error("DepthOnly pass has no fragment main");
                    source.replace(main, 11, ShaderText::Depth_void_kans_DepthMain);
                    if (!replace || outputs.empty())
                        source += ShaderText::Depth_nlayout_location + std::to_string(location) +
                                  ShaderText::Depth_out_vec4_kans_PrepassFlag;
                    // Wrapping rather than replacing Main preserves discard, early returns,
                    // texture-driven alpha and authored fragment depth. No surface function
                    // exists in the material interface from which to derive a shading normal.
                    source += replace ? ShaderText::Depth_nvoid_main_kans_DepthMain :
                                        ShaderText::Depth_nvoid_main_kans_DepthMain2;
                    auto compiled = CompileRuntimeShader(source, shaderc_fragment_shader, "DepthOnlyPrepass.frag");
                    if (compiled.Words.empty())
                        throw std::runtime_error(compiled.Error);
                    module.Words                      = std::move(compiled.Words);
                    module.EntryPoint                 = ShaderText::Main;
                    result.DebugSources[module.Stage] = std::move(source);
                }
            return result;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }
#endif
    std::variant<ShaderData, AssetError> MakeDepthOnlyPrepassShader(const ShaderProgramCode& code)
    {
        if (auto library = GetShaderLibrary())
            return LookupFragment(*library, code, {ShaderOperation::DepthOnly}, "depth prepass");
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        return MakeFlagShader(code, true, 0);
#endif
    }
#ifndef KANS_COOKED_PLAYER
    std::variant<ShaderData, AssetError> MakePrepassInvalidationShader(const ShaderProgramCode& code, uint32_t location)
    {
        return MakeFlagShader(code, false, location);
    }
#endif
} // namespace Kans
