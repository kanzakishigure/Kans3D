#include "kspch.h"
#include "Kans3D/Renderer/Shading/Material/MaterialVariants.h"
#include "StandardShader.h"
#include <stdexcept>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"
#include "Kans3D/Asset/Importer/Material/ShaderImporter.h"
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "../Importer/Model/ImportedModelData.h"
#include "MaterialShaderInterface.h"

namespace Kans
{
    AssetID StandardShaderID()
    {
        static const AssetID id {SourceAssetID::FromString("ffffffffffffffff"), 1};
        return id;
    }
    AssetID RibbonBlendMaterialID() { return {StandardShaderID().GetSourceID(), 6}; }
    AssetID SpriteLitMaterialID()
    {
        static const AssetID id {StandardShaderID().GetSourceID(), 4};
        return id;
    }
    AssetID SpriteUnlitMaterialID()
    {
        static const AssetID id {StandardShaderID().GetSourceID(), 5};
        return id;
    }
    Ref<const MaterialDataAsset> GetSpriteMaterialAsset(AssetID id)
    {
        const auto make = [](AssetID key, const char* name) {
            MaterialData data;
            data.Name               = name;
            data.Shader             = StandardShaderID();
            data.Render.AlphaMode = key == RibbonBlendMaterialID() ? MaterialAlphaMode::Blend : MaterialAlphaMode::Mask;
            data.Render.DoubleSided = true;
            auto asset              = CreateRef<MaterialDataAsset>(std::move(data));
            asset->assetID          = key;
            return asset;
        };
        static const auto blend = make(RibbonBlendMaterialID(), "Ribbon");
        if (id == RibbonBlendMaterialID())
            return blend;
        static const auto lit   = make(SpriteLitMaterialID(), "Sprite Lit");
        static const auto unlit = make(SpriteUnlitMaterialID(), "Sprite Unlit");
        return id == SpriteLitMaterialID() ? lit : id == SpriteUnlitMaterialID() ? unlit : nullptr;
    }
    const char* SpriteMaterialError(MaterialAlphaMode, const ShaderData& shader)
    {
        if (shader.Domain != ShaderDomain::Surface || !shader.HasSurface)
            return "Choose a Surface shader";
        return nullptr;
    }
    AssetID SixWaySmokeShaderID() { return AssetID {SourceAssetID::FromString("ffffffffffffffff"), 2}; }
    AssetID SixWaySmokeMaterialID() { return AssetID {SourceAssetID::FromString("ffffffffffffffff"), 3}; }
    Ref<const MaterialDataAsset> GetSixWaySmokeMaterialAsset()
    {
        static const auto asset = [] {
            MaterialSource source;
            source.Shader           = SixWaySmokeShaderID();
            source.Render.AlphaMode = MaterialAlphaMode::Blend;
            auto result             = ResolveMaterialSource(source, &GetSixWaySmokeShader());
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            auto value     = CreateRef<MaterialDataAsset>(std::get<MaterialData>(std::move(result)));
            value->assetID = SixWaySmokeMaterialID();
            return value;
        }();
        return asset;
    }
    bool IsBuiltinAsset(AssetID id)
    {
        return IsStandardShader(id) || id == SixWaySmokeShaderID() || id == SixWaySmokeMaterialID() ||
               id == RibbonBlendMaterialID() || id == SpriteLitMaterialID() || id == SpriteUnlitMaterialID();
    }
    bool IsStandardShader(AssetID id) { return !id.IsValid() || id == StandardShaderID(); }

    const ShaderData& GetStandardShader(bool particle, bool volume)
    {
        if (auto library = GetShaderLibrary())
            return library->Builtin(
                ShaderVariantKey({}, StandardVariant {particle, volume}.Selection(ShaderOperation::Standard)));
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        static const auto build = [](bool particle, bool volume) {
            const std::string                  manifest = ShaderText::StandardManifest;
            std::map<std::string, std::string> stages   = {{"Standard.vert", ShaderText::StandardVertex},
                                                           {"Standard.frag", ShaderText::StandardFragment}};
            // Keep the ordinary mesh sources identical to Standard's original program.
            // Only procedural particle variants opt into vertex diffuse lighting.
            if (particle)
            {
                auto&             vertex   = stages.at("Standard.vert");
                const std::string lighting = ShaderText::StandardParticleLightingInclude;
                vertex.insert(vertex.find("layout(location = 0)"), lighting);
                vertex.insert(vertex.find("    gl_Position"), ShaderText::StandardParticleVertexLighting);
                auto& fragment = stages.at("Standard.frag");
                fragment.insert(fragment.find("#include"), lighting);
                const auto shade = fragment.find("    vec3 color = KansShadePbr");
                if (volume)
                {
                    fragment.insert(fragment.find('\n') + 1, "#define KANS_PARTICLE_VOLUME\n");
                    fragment.replace(fragment.find("KansShadePbr("), sizeof("KansShadePbr") - 1, "KansShadeVolumePbr");
                }
                else
                {
                    fragment.insert(shade, ShaderText::StandardParticleFragmentLighting);
                    fragment.replace(
                        fragment.find("    vec3 color = KansShadePbr"), 17, ShaderText::StandardParticleFallbackColor);
                }
            }
            auto compiled = CompileEmbeddedShaderProgram(manifest, stages);
            if (auto* error = std::get_if<AssetError>(&compiled))
                throw std::runtime_error("Standard shader: " + error->Message);
            auto value    = std::get<ShaderData>(std::move(compiled));
            value.HasSurface = true;
            if (!particle)
                value.RayTracingWarning = CheckStandardSurface();
            value.DebugName    = particle ? "Kans3D/Standard/Particle" : "Kans3D/Standard";
            value.DebugSources = {{ShaderProductStage::Vertex, stages.at("Standard.vert")},
                                  {ShaderProductStage::Fragment, stages.at("Standard.frag")}};
            if (!volume)
            {
                auto contract = ValidateMaterialShaderInterface(value.Reflection);
                if (auto* error = std::get_if<AssetError>(&contract))
                    throw std::runtime_error("Standard shader: " + error->Message);
            }
            return value;
        };
        static const ShaderData shader = build(false, false);
        if (!particle)
            return shader;
        if (volume)
        {
            static const ShaderData volumeShader = build(true, true);
            return volumeShader;
        }
        static const ShaderData particleShader = build(true, false);
        return particleShader;
#endif
    }

    namespace
    {
        Ref<const ShaderDataAsset> MaterialAsset(const ShaderData& data, AssetID id)
        {
            auto asset     = CreateRef<ShaderDataAsset>(data);
            asset->assetID = id;
            return asset;
        }

        Ref<const ShaderDataAsset>
        LibraryAsset(const std::shared_ptr<const ShaderLibrary>& library, ShaderOperation operation, AssetID id)
        {
            static std::mutex                                            mutex;
            static std::weak_ptr<const ShaderLibrary>                    owner;
            static std::map<ShaderOperation, Ref<const ShaderDataAsset>> assets;
            const std::lock_guard<std::mutex>                            lock(mutex);
            if (owner.lock() != library)
            {
                assets.clear();
                owner = library;
            }
            auto& asset = assets[operation];
            if (!asset)
                asset = MaterialAsset(library->Builtin(ShaderVariantKey({}, {operation})), id);
            return asset;
        }
    } // namespace

    Ref<const ShaderDataAsset> GetStandardShaderAsset()
    {
        if (auto library = GetShaderLibrary())
            return LibraryAsset(library, ShaderOperation::Standard, StandardShaderID());
        static const auto asset = MaterialAsset(GetStandardShader(), StandardShaderID());
        return asset;
    }

    const ShaderData& GetSixWaySmokeShader(bool particle, bool volume)
    {
        if (auto library = GetShaderLibrary())
            return library->Builtin(ShaderVariantKey({}, StandardVariant {particle, volume}.Selection(ShaderOperation::Smoke)));
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        static const auto build = [](bool particle, bool volume) {
            const std::string                  manifest = ShaderText::StandardSixWayManifest;
            std::map<std::string, std::string> stages   = {{"SixWaySmoke.vert", ShaderText::StandardSixWayVertex},
                                                           {"SixWaySmoke.frag", ShaderText::StandardSixWayFragment}};
            if (particle)
                for (auto& [name, source] : stages)
                    source.insert(source.find('\n') + 1, ShaderText::StandardParticleVariantDefine);
            if (volume)
            {
                auto& fragment = stages.at("SixWaySmoke.frag");
                fragment.insert(fragment.find('\n') + 1, "#define KANS_PARTICLE_VOLUME\n");
            }
            auto compiled = CompileEmbeddedShaderProgram(manifest, stages);
            if (auto* error = std::get_if<AssetError>(&compiled))
                throw std::runtime_error("Kans3D/SixWaySmoke shader: " + error->Message);
            auto value    = std::get<ShaderData>(std::move(compiled));
            value.DebugName    = particle ? "Kans3D/SixWaySmoke/Particle" : "Kans3D/SixWaySmoke";
            value.DebugSources = {{ShaderProductStage::Vertex, stages.at("SixWaySmoke.vert")},
                                  {ShaderProductStage::Fragment, stages.at("SixWaySmoke.frag")}};
            if (!volume)
            {
                auto contract = ValidateMaterialShaderInterface(value.Reflection);
                if (auto* error = std::get_if<AssetError>(&contract))
                    throw std::runtime_error("Kans3D/SixWaySmoke shader: " + error->Message);
            }
            return value;
        };
        static const ShaderData shader = build(false, false);
        if (!particle)
            return shader;
        if (volume)
        {
            static const ShaderData volumeShader = build(true, true);
            return volumeShader;
        }
        static const ShaderData particleShader = build(true, false);
        return particleShader;
#endif
    }

    Ref<const ShaderDataAsset> GetSixWaySmokeShaderAsset()
    {
        if (auto library = GetShaderLibrary())
            return LibraryAsset(library, ShaderOperation::Smoke, SixWaySmokeShaderID());
        static const auto asset = MaterialAsset(GetSixWaySmokeShader(), SixWaySmokeShaderID());
        return asset;
    }

    static std::variant<MaterialData, AssetError> ResolveStandard(const MaterialData&                 legacy,
                                                                  std::optional<std::array<float, 3>> emissive,
                                                                  const ImportedMaterialData*         input,
                                                                  AssetID                             coatNormal)
    {
        if (legacy.Bindings && IsStandardShader(legacy.Shader))
            return legacy;
        MaterialSource source;
        source.Name       = legacy.Name;
        source.Render     = legacy.Render;
        source.Parameters = {{"BaseColor", {legacy.BaseColor.begin(), legacy.BaseColor.end()}},
                             {"Metallic", {legacy.Metallic}},
                             {"Roughness", {legacy.Roughness}}};
        using S           = MaterialTextureSemantic;
        const auto pick   = [&](const char* name, std::initializer_list<S> semantics) {
            for (S semantic : semantics)
                for (const auto& texture : legacy.Textures)
                    if (texture.Semantic == uint32_t(semantic) && texture.UVChannel == 0 && texture.Texture.IsValid())
                    {
                        source.Textures[name] = texture.Texture;
                        return;
                    }
        };
        pick("BaseColorMap", {S::BaseColor, S::Diffuse});
        pick("NormalMap", {S::Normal, S::NormalCamera});
        if (source.Textures.count("NormalMap"))
            pick("HeightMap", {S::Height, S::Displacement});
        else
            pick("NormalMap", {S::Height, S::Displacement});
        pick("MetallicRoughnessMap", {S::MetallicRoughness, S::Unknown, S::DiffuseRoughness});
        pick("OcclusionMap", {S::AmbientOcclusion, S::Lightmap});
        pick("EmissiveMap", {S::EmissionColor, S::Emissive});
        if (input && input->SubsurfaceWeight > 0)
        {
            source.Parameters["SubsurfaceWeight"] = {input->SubsurfaceWeight};
            source.Parameters["SubsurfaceScale"] = {input->SubsurfaceScale};
            source.Parameters["SubsurfaceRadius"] = {input->SubsurfaceRadius.begin(), input->SubsurfaceRadius.end()};
        }
        if (input && input->DiffuseTransmission > 0)
        {
            source.Parameters["TransmissionEnabled"] = {1};
            source.Parameters["TransmissionStrength"] = {input->DiffuseTransmission};
            source.Parameters["TransmissionColor"] = {input->TransmissionTint.begin(), input->TransmissionTint.end()};
        }
        if (input && (input->ClearcoatStrength > 0 || input->SheenColor != std::array<float, 3> {}))
        {
            source.Parameters["ClearcoatStrength"]  = {input->ClearcoatStrength};
            source.Parameters["ClearcoatRoughness"] = {input->ClearcoatRoughness};
            source.Parameters["SheenColor"]         = {input->SheenColor.begin(), input->SheenColor.end()};
            source.Parameters["SheenRoughness"]     = {input->SheenRoughness};
            pick("ClearcoatMap", {S::Clearcoat});
            pick("SheenMap", {S::Sheen});
            if (coatNormal.IsValid())
                source.Textures["ClearcoatNormalMap"] = coatNormal;
        }
        // Legacy materials emitted the texture directly, with no factor.
        if (source.Textures.count("EmissiveMap"))
            source.Parameters["EmissiveColor"] = {1, 1, 1};
        if (emissive && (!source.Textures.count("EmissiveMap") || *emissive != std::array<float, 3> {0, 0, 0}))
            source.Parameters["EmissiveColor"] = {emissive->begin(), emissive->end()};
        if (input && source.Parameters.count("EmissiveColor"))
            for (auto& channel : source.Parameters.at("EmissiveColor"))
                channel *= input->EmissionIntensity;
        return ResolveMaterialSource(source, nullptr);
    }

    std::variant<MaterialData, AssetError>
    ResolveImportedStandard(const MaterialData& legacy, const ImportedMaterialData& input, AssetID coatNormal)
    {
        return ResolveStandard(legacy, input.EmissiveColor, &input, coatNormal);
    }

    std::variant<MaterialData, AssetError> ResolveStandardMaterial(const MaterialData&                 legacy,
                                                                   std::optional<std::array<float, 3>> emissive)
    {
        return ResolveStandard(legacy, emissive, nullptr, {});
    }
} // namespace Kans
