#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/Retarget.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Physics/Cloth/ClothAsset.h"
#include "Kans3D/Physics/PhysicsMaterial.h"
#include "Kans3D/Physics/Ragdoll/RagdollAsset.h"
#include "KansEditorCore/Animation/ActionMarkerEditing.h"
#include "AssetFields.h"
#include "SourceEditing.h"

namespace Kans::SourceEditing
{
    namespace
    {
        using AssetFields::Check;
        template<class T>
        Ref<const T> Load(const Access& access, AssetID id)
        {
            auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
            Check(assets != nullptr, "Open the asset registry to load " + id.ToString());
            return Checked(assets->Load<T>(id));
        }
        void Resolve(const Access& access, J& model, const char* key, const char* type)
        {
            if (model.contains(key) && model.at(key) != AssetID {}.ToString())
                model[key] = access.Resolve(model.at(key).get<std::string>(), type).ToString();
        }

        YAML::Node Ragdoll(const Access& access, const J& args)
        {
            const auto id       = access.Resolve(args.at("source").get<std::string>(), "Skeleton");
            auto       skeleton = Load<SkeletonAsset>(access, id);
            auto       data     = GenerateRagdoll(skeleton->GetData(), id);
            Check(!data.Bodies.empty(), "The skeleton has no joints suitable for a ragdoll");
            return EncodeRagdollNode(data);
        }
        void CheckRagdoll(const Access& access, J& model)
        {
            Resolve(access, model, "Skeleton", "Skeleton");
            for (auto& body : model.at("Bodies"))
                Resolve(access, body, "Material", "PhysicsMaterial");
            const auto data     = DecodeRagdollNode(YAML::Load(model.dump()));
            const auto skeleton = Load<SkeletonAsset>(access, data.Skeleton);
            auto       binding  = BindRagdoll(data, skeleton->GetData(), data.Skeleton);
            Check(bool(binding), binding.Error);
        }
        YAML::Node Cloth(const Access& access, const J& args)
        {
            const auto id     = access.Resolve(args.at("source").get<std::string>(), "StaticMesh");
            const auto fields = args.value("value", J::object());
            const auto mesh   = Load<MeshAsset>(access, id);
            return EncodeClothNode(CreateClothForSection(
                id, mesh->GetData(), fields.value("Section", 0u), fields.value("WeldEpsilon", 1e-5f)));
        }
        void CheckCloth(const Access& access, J& model)
        {
            Resolve(access, model, "Mesh", "StaticMesh");
            const auto data = DecodeClothNode(YAML::Load(model.dump()));
            auto       mesh = Load<MeshAsset>(access, data.Mesh);
            Check(ValidateClothBinding(data, data.Mesh, mesh->GetData(), data.Section),
                  "Mesh topology changed. Generate the cloth again for this section");
        }
        template<auto Decode, auto Encode>
        std::string Snapshot(const std::string& text)
        {
            return YAML::Dump(Encode(Decode(YAML::Load(text)))) + "\n";
        }
        void NoReferences(const Access&, J&) {}
    } // namespace
    const Codec& CharacterCodec(Kind kind)
    {
        static const Codec material {[](const std::string& text) {
                                         std::vector<std::string> issues;
                                         auto values = DecodePhysicsMaterialNode(YAML::Load(text), &issues);
                                         if (!issues.empty())
                                             throw std::invalid_argument(issues.front());
                                         return YAML::Dump(EncodePhysicsMaterialNode(values)) + "\n";
                                     },
                                     [](const Access&, const J&) { return EncodePhysicsMaterialNode({}); },
                                     NoReferences};
        static const Codec ragdoll {Snapshot<DecodeRagdollNode, EncodeRagdollNode>, Ragdoll, CheckRagdoll};
        static const Codec cloth {Snapshot<DecodeClothNode, EncodeClothNode>, Cloth, CheckCloth};
        static const Codec expression {Snapshot<DecodeExpressionNode, EncodeExpressionNode>,
                                       [](const Access&, const J&) { return EncodeExpressionNode({}); },
                                       NoReferences};
        static const Codec action {
            [](const std::string& text) { return ActionMarkerEditing::ToText(DecodeActionNode(YAML::Load(text))); },
            [](const Access&, const J& args) {
                YAML::Node node(YAML::NodeType::Map);
                if (args.contains("source"))
                    node["Clip"] = args.at("source").get<std::string>();
                return node;
            },
            [](const Access& access, J& model) {
                Resolve(access, model, "Clip", "AnimationClip");
                Resolve(access, model, "Profile", "RetargetProfile");
                auto data = DecodeActionNode(YAML::Load(model.dump()));
                auto clip = Load<AnimationClipAsset>(access, data.Clip);
                Checked(ValidateAction(data, &clip->GetData()));
            }};
        static const Codec retarget {
            [](const std::string& text) { return SerializeRetargetProfile(Checked(ParseRetargetProfile(text))); },
            [](const Access&, const J&) { return YAML::Load(SerializeRetargetProfile({})); },
            [](const Access& access, J& model) {
                for (const auto* rig : {"Source", "Target"})
                    Resolve(access, model.at(rig), "Skeleton", "Skeleton");
            }};
        switch (kind)
        {
            case Kind::PhysicsMaterial:
                return material;
            case Kind::Ragdoll:
                return ragdoll;
            case Kind::Cloth:
                return cloth;
            case Kind::Expression:
                return expression;
            case Kind::Action:
                return action;
            case Kind::Retarget:
                return retarget;
            default:
                throw std::invalid_argument("Unknown character kind");
        }
    }
} // namespace Kans::SourceEditing
