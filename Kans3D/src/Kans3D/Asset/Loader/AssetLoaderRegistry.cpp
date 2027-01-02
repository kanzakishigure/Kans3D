#include "kspch.h"
#include "AssetLoaderRegistry.h"
#include "Kans3D/Animation/Retarget.h"
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Tiles/TileSet.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Audio/Spatial/AudioAttenuation.h"
#include "Kans3D/Audio/AudioBusLayout.h"
#include "Kans3D/Audio/AudioEvent.h"
#include "Kans3D/Audio/Spatial/AudioHRTF.h"
#include "Kans3D/Audio/Playback/MusicSet.h"
#include "Kans3D/Physics/Cloth/ClothAsset.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Physics/PhysicsMaterial.h"
#include "Kans3D/Physics/Ragdoll/RagdollAsset.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Text/FontAsset.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/VFX/VfxSystemAsset.h"
#include "Kans3D/Video/VideoClip.h"

namespace Kans
{
    std::variant<std::monostate, AssetError> AssetLoaderRegistry::Register(AssetType type, AssetDecodeFn decoder)
    {
        if (type == AssetType::None || !decoder)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid runtime asset decoder"};
        if (!m_Decoders.emplace(type, std::move(decoder)).second)
            return AssetError {AssetErrorCode::DuplicateID, "Runtime decoder already registered for asset type"};
        return std::monostate {};
    }

    const AssetDecodeFn* AssetLoaderRegistry::Find(AssetType type) const
    {
        const auto found = m_Decoders.find(type);
        return found == m_Decoders.end() ? nullptr : &found->second;
    }

    namespace
    {
        // Library products are import dependencies; running systems retain compiled bytecode.
        class VfxLibraryAsset final : public Asset
        {
        public:
            std::variant<Vfx::Emitter, Vfx::Module> Data;
            AssetType                               GetAssetType() const override
            {
                return std::holds_alternative<Vfx::Emitter>(Data) ? AssetType::VfxEmitter : AssetType::VfxModule;
            }
        };
        std::variant<Ref<Asset>, AssetError> DecodeVfxLibrary(const AssetLoadContext& context)
        {
            if (!context.ID.IsValid() || !context.Data || !context.Size ||
                (context.Type != AssetType::VfxEmitter && context.Type != AssetType::VfxModule))
                return AssetError {AssetErrorCode::InvalidArgument, "Invalid VFX library product input"};
            try
            {
                auto node  = YAML::Load(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
                auto asset = CreateRef<VfxLibraryAsset>();
                if (context.Type == AssetType::VfxEmitter)
                    asset->Data = Vfx::DecodeEmitter(node);
                else
                    asset->Data = Vfx::DecodeModule(node);
                asset->assetID = context.ID;
                return std::static_pointer_cast<Asset>(asset);
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData, e.what()};
            }
        }
        template<typename T>
        std::variant<Ref<Asset>, AssetError> Decode(const AssetLoadContext& context)
        {
            auto result = Loader<T>().Load(context);
            if (const auto* error = std::get_if<AssetError>(&result))
                return *error;
            return std::static_pointer_cast<Asset>(std::get<Ref<T>>(std::move(result)));
        }
    } // namespace

    AssetLoaderRegistry AssetLoaderRegistry::CreateDefault()
    {
        AssetLoaderRegistry registry;
        registry.m_Decoders.emplace(VolumeProfileAsset::GetStaticType(), Decode<VolumeProfileAsset>);
        registry.m_Decoders.emplace(RetargetProfileAsset::GetStaticType(), Decode<RetargetProfileAsset>);
        registry.m_Decoders.emplace(AudioAttenuationAsset::GetStaticType(), Decode<AudioAttenuationAsset>);
        registry.m_Decoders.emplace(AudioEventAsset::GetStaticType(), Decode<AudioEventAsset>);
        registry.m_Decoders.emplace(MusicSetAsset::GetStaticType(), Decode<MusicSetAsset>);
        registry.m_Decoders.emplace(AudioHRTFAsset::GetStaticType(), Decode<AudioHRTFAsset>);
        registry.m_Decoders.emplace(AudioBusLayoutAsset::GetStaticType(), Decode<AudioBusLayoutAsset>);
        registry.m_Decoders.emplace(MaterialParameterCollectionAsset::GetStaticType(),
                                    Decode<MaterialParameterCollectionAsset>);
        registry.m_Decoders.emplace(VfxSystemAsset::GetStaticType(), Decode<VfxSystemAsset>);
        registry.m_Decoders.emplace(VectorFieldAsset::GetStaticType(), Decode<VectorFieldAsset>);
        registry.m_Decoders.emplace(AssetType::VfxEmitter, DecodeVfxLibrary);
        registry.m_Decoders.emplace(AssetType::VfxModule, DecodeVfxLibrary);
        registry.m_Decoders.emplace(MeshAsset::GetStaticType(), Decode<MeshAsset>);
        registry.m_Decoders.emplace(MaterialDataAsset::GetStaticType(), Decode<MaterialDataAsset>);
        registry.m_Decoders.emplace(ModelAsset::GetStaticType(), Decode<ModelAsset>);
        registry.m_Decoders.emplace(
            AssetType::SpriteAnimation, [](const AssetLoadContext& context) -> std::variant<Ref<Asset>, AssetError> {
                try
                {
                    if (!context.Data || !context.Size)
                        return AssetError {AssetErrorCode::InvalidData, "Empty sprite animation"};
                    auto library =
                        SpriteAnimation::Decode(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
                    library->assetID = context.ID;
                    return std::static_pointer_cast<Asset>(library);
                }
                catch (const std::exception& e)
                {
                    return AssetError {AssetErrorCode::InvalidData, e.what()};
                }
            });
        registry.m_Decoders.emplace(
            AssetType::TileSet, [](const AssetLoadContext& context) -> std::variant<Ref<Asset>, AssetError> {
                try
                {
                    if (!context.Data || !context.Size)
                        return AssetError {AssetErrorCode::InvalidData, "Empty tile set"};
                    auto tiles = TileSet::Decode(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
                    tiles->assetID = context.ID;
                    return std::static_pointer_cast<Asset>(tiles);
                }
                catch (const std::exception& e)
                {
                    return AssetError {AssetErrorCode::InvalidData, e.what()};
                }
            });
        registry.m_Decoders.emplace(SpriteAsset::GetStaticType(), Decode<SpriteAsset>);
        registry.m_Decoders.emplace(TextureAsset::GetStaticType(), Decode<TextureAsset>);
        registry.m_Decoders.emplace(ShaderDataAsset::GetStaticType(), Decode<ShaderDataAsset>);
        registry.m_Decoders.emplace(SkeletonAsset::GetStaticType(), Decode<SkeletonAsset>);
        registry.m_Decoders.emplace(AnimationClipAsset::GetStaticType(), Decode<AnimationClipAsset>);
        registry.m_Decoders.emplace(AnimationControllerAsset::GetStaticType(), Decode<AnimationControllerAsset>);
        registry.m_Decoders.emplace(ActionAsset::GetStaticType(), Decode<ActionAsset>);
        registry.m_Decoders.emplace(TimelineAsset::GetStaticType(), Decode<TimelineAsset>);
        registry.m_Decoders.emplace(ExpressionAsset::GetStaticType(), Decode<ExpressionAsset>);
        registry.m_Decoders.emplace(FontAsset::GetStaticType(), Decode<FontAsset>);
        registry.m_Decoders.emplace(AudioClipAsset::GetStaticType(), Decode<AudioClipAsset>);
        registry.m_Decoders.emplace(VideoClipAsset::GetStaticType(), Decode<VideoClipAsset>);
        registry.m_Decoders.emplace(UIAsset::GetStaticType(), Decode<UIAsset>);
        registry.m_Decoders.emplace(AuthoredPrefabAsset::GetStaticType(), Decode<AuthoredPrefabAsset>);
        registry.m_Decoders.emplace(StringTableAsset::GetStaticType(), Decode<StringTableAsset>);
        registry.m_Decoders.emplace(UIStyle::GetStaticType(), Decode<UIStyle>);
        registry.m_Decoders.emplace(RagdollAsset::GetStaticType(), Decode<RagdollAsset>);
        registry.m_Decoders.emplace(GeometryCache::GetStaticType(), Decode<GeometryCache>);
        registry.m_Decoders.emplace(ClothAsset::GetStaticType(), Decode<ClothAsset>);
        registry.m_Decoders.emplace(PhysicsMaterialAsset::GetStaticType(), Decode<PhysicsMaterialAsset>);
        return registry;
    }
} // namespace Kans
