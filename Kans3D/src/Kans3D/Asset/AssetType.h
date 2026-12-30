#pragma once
#include <iterator>
#include "Kans3D/Core/Base/Base.h"
namespace Kans
{
    enum class AssetFlag : uint16_t
    {
        None    = 0,
        Missing = BIT(0),
        Invalid = BIT(1)
    };

    enum class AssetType : uint16_t
    {
        None                        = 0,
        Scene                       = 1,
        Texture                     = 2,
        Material                    = 3,
        StaticMesh                  = 4,
        Mesh                        = 5,
        MeshSource                  = 6,
        EnvMap                      = 7,
        Model                       = 8,
        Shader                      = 9,
        Skeleton                    = 10,
        AnimationClip               = 11,
        AnimationController         = 12,
        AudioClip                   = 13,
        Font                        = 14,
        UI                          = 15,
        Expression                  = 16,
        Action                      = 17,
        Timeline                    = 18,
        PhysicsMaterial             = 19,
        Cloth                       = 20,
        Ragdoll                     = 21,
        VfxSystem                   = 22,
        VfxEmitter                  = 23,
        VfxModule                   = 24,
        VectorField                 = 25,
        MaterialParameterCollection = 26,
        AudioBusLayout              = 27,
        VideoClip                   = 28,
        AudioEvent                  = 29,
        AudioAttenuation            = 30,
        AudioHRTF                   = 31,
        MusicSet                    = 32,
        VolumeProfile               = 33,
        RetargetProfile             = 34,
        GeometryCache               = 35,
        UIStyle                     = 36,
        StringTable                 = 37,
        Prefab                      = 38,
        Sprite                      = 39,
        SpriteAnimation             = 40,
        TileSet                     = 41,
        Count
    };

    inline const char* AssetTypeName(AssetType type)
    {
        static constexpr const char* names[] = {"None",
                                                "Scene",
                                                "Texture",
                                                "Material",
                                                "StaticMesh",
                                                "Mesh",
                                                "MeshSource",
                                                "EnvMap",
                                                "Model",
                                                "Shader",
                                                "Skeleton",
                                                "AnimationClip",
                                                "AnimationController",
                                                "AudioClip",
                                                "Font",
                                                "UI",
                                                "Expression",
                                                "Action",
                                                "Timeline",
                                                "PhysicsMaterial",
                                                "Cloth",
                                                "Ragdoll",
                                                "VfxSystem",
                                                "VfxEmitter",
                                                "VfxModule",
                                                "VectorField",
                                                "MaterialParameterCollection",
                                                "AudioBusLayout",
                                                "VideoClip",
                                                "AudioEvent",
                                                "AudioAttenuation",
                                                "AudioHRTF",
                                                "MusicSet",
                                                "VolumeProfile",
                                                "RetargetProfile",
                                                "GeometryCache",
                                                "UIStyle",
                                                "StringTable",
                                                "Prefab",
                                                "Sprite",
                                                "SpriteAnimation",
                                                "TileSet"};
        static_assert(std::size(names) == size_t(AssetType::Count));
        const auto                   index   = static_cast<size_t>(type);
        return index < std::size(names) ? names[index] : "Unknown";
    }
} // namespace Kans
