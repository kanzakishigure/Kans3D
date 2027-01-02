#include "kspch.h"
#include "ImporterRegistry.h"
#include <algorithm>
#include "Kans3D/Animation/Import/ActionImporter.h"
#include "Kans3D/Animation/Import/AnimationControllerImporter.h"
#include "Kans3D/Animation/Import/ExpressionImporter.h"
#include "Kans3D/Audio/Import/AudioImporter.h"
#include "Kans3D/Physics/Import/ClothImporter.h"
#include "Kans3D/Physics/Import/PhysicsMaterialImporter.h"
#include "Kans3D/Physics/Import/RagdollImporter.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Text/Import/FontImporter.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/UI/Import/UIImporter.h"
#include "Kans3D/VFX/Import/VfxImporter.h"
#include "Audio/AudioAttenuationImporter.h"
#include "Audio/AudioBusLayoutImporter.h"
#include "Audio/AudioEventImporter.h"
#include "Audio/AudioHRTFImporter.h"
#include "Material/MaterialImporter.h"
#include "Material/MaterialParameterCollectionImporter.h"
#include "Model/ModelImporter.h"
#include "Audio/MusicSetImporter.h"
#include "Rendering/RenderTextureImporter.h"
#include "Model/RetargetImporter.h"
#include "Material/ShaderImporter.h"
#include "Sprite/SpriteAnimationImporter.h"
#include "Sprite/SpriteAtlas.h"
#include "Sprite/TileSetImporter.h"
#include "Texture/TextureImporter.h"
#include "Video/VideoImporter.h"
#include "Rendering/VolumeProfileImporter.h"

namespace Kans
{
    namespace
    {
        std::string Lowercase(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
            });
            return text;
        }
        bool IsName(const std::string& text, const char* allowed)
        {
            return !text.empty() && text.size() <= 256 && text.find_first_not_of(allowed) == std::string::npos;
        }
    } // namespace

    std::variant<std::monostate, AssetError> ImporterRegistry::Register(const std::string&                 name,
                                                                        const std::vector<std::string>&    extensions,
                                                                        std::shared_ptr<AssetImporterBase> importer,
                                                                        bool                               makeDefault)
    {
        constexpr const char* NameCharacters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
        if (!IsName(name, NameCharacters) || !importer || importer->GetVersion() == 0 || extensions.empty() ||
            m_Named.count(name))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid or duplicate importer registration"};
        RegisteredImporter entry {name, importer, {}};
        for (const auto& extension : extensions)
        {
            auto normalized = Lowercase(extension);
            if (normalized.size() < 2 || normalized.front() != '.' ||
                !IsName(normalized.substr(1), "abcdefghijklmnopqrstuvwxyz0123456789_") ||
                std::count(entry.Extensions.begin(), entry.Extensions.end(), normalized) ||
                (makeDefault && m_Defaults.count(normalized)))
                return AssetError {AssetErrorCode::InvalidArgument, "Invalid or already claimed importer extension"};
            entry.Extensions.push_back(std::move(normalized));
        }
        if (makeDefault)
            for (const auto& extension : entry.Extensions)
                m_Defaults.emplace(extension, name);
        m_Named.emplace(name, std::move(entry));
        return std::monostate {};
    }

    std::variant<RegisteredImporter, AssetError> ImporterRegistry::Resolve(const std::filesystem::path& sourceFile,
                                                                           const std::string&           name) const
    {
        const auto  extension = Lowercase(sourceFile.extension().u8string());
        std::string selected  = name;
        if (selected.empty())
        {
            const auto found = m_Defaults.find(extension);
            if (found == m_Defaults.end())
                return AssetError {AssetErrorCode::NotFound, "No importer for source format " + extension};
            selected = found->second;
        }
        const auto found = m_Named.find(selected);
        if (found == m_Named.end())
            return AssetError {AssetErrorCode::NotFound, "Unknown importer: " + selected};
        const auto& supported = found->second.Extensions;
        if (std::find(supported.begin(), supported.end(), extension) == supported.end())
            return AssetError {AssetErrorCode::InvalidArgument, selected + " does not import " + extension + " files"};
        return found->second;
    }

    std::variant<ImportSettingsSchema, AssetError> ImporterRegistry::GetSettingsSchema(const std::string& name) const
    {
        auto it = m_Named.find(name);
        if (it == m_Named.end())
            return AssetError {AssetErrorCode::NotFound, "Unknown importer: " + name};
        return it->second.Importer->GetSettingsSchema();
    }

    std::variant<ImportSettingsSchema, AssetError>
    ImporterRegistry::GetSettingsSchemaForSource(const std::filesystem::path& file, const std::string& name) const
    {
        auto resolved = Resolve(file, name);
        if (auto* error = std::get_if<AssetError>(&resolved))
            return *error;
        return std::get<RegisteredImporter>(resolved).Importer->GetSettingsSchema();
    }

    bool ImporterRegistry::Supports(const std::filesystem::path& sourceFile) const
    {
        return m_Defaults.count(Lowercase(sourceFile.extension().u8string())) != 0;
    }

    std::variant<ImporterRegistry, AssetError> CreateDefaultImporterRegistry()
    {
        ImporterRegistry registry;
#ifdef KANS_COOKED_PLAYER
        // The loose player checks published fingerprints, but never imports.
        class ProductIdentity final : public AssetImporterBase
        {
        public:
            ProductIdentity(uint32_t version, std::string environment) :
                m_Version(version), m_Environment(std::move(environment))
            {}
            uint32_t                               GetVersion() const override { return m_Version; }
            std::string                            GetEnvironmentFingerprint() const override { return m_Environment; }
            std::variant<ImportResult, AssetError> Import(const ImportContext&) const override
            {
                return AssetError {AssetErrorCode::NotImplemented, "Source import is unavailable in this player"};
            }

        private:
            uint32_t    m_Version;
            std::string m_Environment;
        };
        const std::pair<const char*, std::pair<std::vector<std::string>, std::shared_ptr<AssetImporterBase>>>
            importers[] = {
#include "ImporterIndex.inc"
            };
#else
        const std::pair<const char*, std::pair<std::vector<std::string>, std::shared_ptr<AssetImporterBase>>>
            importers[] = {
                {"ModelImporter",
                 {{".obj", ".fbx", ".gltf", ".glb", ".dae", ".3ds"}, std::make_shared<ModelImporter>()}},
                {"SpriteAnimationImporter", {{".spriteanim"}, std::make_shared<SpriteAnimationImporter>()}},
                {"TileSetImporter", {{".tileset"}, std::make_shared<TileSetImporter>()}},
                {"SpriteAtlasImporter", {{".katlas"}, std::make_shared<SpriteAtlasImporter>()}},
                {"TextureImporter",
                 {{".png", ".jpg", ".jpeg", ".bmp", ".tga", ".dds", ".hdr", ".cube", ".ktex"},
                  std::make_shared<TextureImporter>()}},
                {"ShaderImporter", {{".vert", ".frag", ".comp", ".shaderprog"}, std::make_shared<ShaderImporter>()}},
                {"VolumeProfileImporter", {{".volume"}, std::make_shared<VolumeProfileImporter>()}},
                {"RetargetImporter", {{".retarget", ".animclip"}, std::make_shared<RetargetImporter>()}},
                {"AudioAttenuationImporter", {{".audioattenuation"}, std::make_shared<AudioAttenuationImporter>()}},
                {"AudioEventImporter", {{".audioevent"}, std::make_shared<AudioEventImporter>()}},
                {"MusicSetImporter", {{".musicset"}, std::make_shared<MusicSetImporter>()}},
                {"AudioHRTFImporter", {{".sofa"}, std::make_shared<AudioHRTFImporter>()}},
                {"AudioBusLayoutImporter", {{".audiobus"}, std::make_shared<AudioBusLayoutImporter>()}},
                {"MaterialParameterCollectionImporter",
                 {{".matparams"}, std::make_shared<MaterialParameterCollectionImporter>()}},
                {"RenderTextureImporter", {{".rendertexture"}, std::make_shared<RenderTextureImporter>()}},
                {"MaterialImporter", {{".material"}, std::make_shared<MaterialImporter>()}},
                {"ActionImporter", {{".action"}, std::make_shared<ActionImporter>()}},
                {"AnimationControllerImporter", {{".animcontroller"}, std::make_shared<AnimationControllerImporter>()}},
                {"VfxImporter",
                 {{".vfxsystem", ".vfxemitter", ".vfxmodule", ".vfxfield"}, std::make_shared<VfxImporter>()}},
                {"RagdollImporter", {{".ragdoll"}, std::make_shared<RagdollImporter>()}},
                {"PointCacheImporter", {{".pc2"}, std::make_shared<PointCacheImporter>()}},
                {"GeometryCacheImporter", {{".kcache"}, std::make_shared<GeometryCacheImporter>()}},
                {"ClothImporter", {{".cloth"}, std::make_shared<ClothImporter>()}},
                {"PhysicsMaterialImporter", {{".physmat"}, std::make_shared<PhysicsMaterialImporter>()}},
                {"TimelineImporter", {{".timeline"}, std::make_shared<TimelineImporter>()}},
                {"ExpressionImporter", {{".expression"}, std::make_shared<ExpressionImporter>()}},
                {"UIImporter", {{".kui"}, std::make_shared<UIImporter>()}},
                {"PrefabImporter", {{".prefab"}, std::make_shared<PrefabImporter>()}},
                {"StringTableImporter", {{".kstrings"}, std::make_shared<StringTableImporter>()}},
                {"UIStyleImporter", {{".kuistyle"}, std::make_shared<UIStyleImporter>()}},
                {"FontImporter", {{".ttf", ".otf", ".ttc", ".otc"}, std::make_shared<FontImporter>()}},
                {"VideoImporter", {{".mp4", ".mov", ".mkv", ".webm"}, std::make_shared<VideoImporter>()}},
                {"AudioImporter", {{".wav", ".ogg", ".mp3", ".flac"}, std::make_shared<AudioImporter>()}},
            };
#endif
        for (const auto& [name, entry] : importers)
        {
            auto registered = registry.Register(name, entry.first, entry.second);
            if (auto* error = std::get_if<AssetError>(&registered))
                return std::move(*error);
        }
        return registry;
    }
} // namespace Kans
