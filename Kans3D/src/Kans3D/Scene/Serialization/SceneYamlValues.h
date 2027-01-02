#pragma once
#include "SceneSerializer.h"
#include "SceneSnapshot.h"
#include <cmath>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    namespace SceneYaml
    {
        constexpr uint64_t SceneBytes    = 64ull * 1024 * 1024;
        constexpr uint64_t EditableBytes = 32ull * 1024 * 1024;
        constexpr size_t   EntityLimit   = 262144;
        void               Require(bool valid, const char* message);
        void Keys(const YAML::Node& node, std::initializer_list<const char*> allowed);
        std::string Text(const YAML::Node& node);
        float Number(const YAML::Node& node);
        AssetID Identity(const YAML::Node& node);
        uint64_t UInt(const YAML::Node& node);
        uint32_t SceneIndex(const YAML::Node& node);
        glm::vec3 Vec3(const YAML::Node& node);
        glm::vec4 Vec4(const YAML::Node& node);
        std::string IdentityText(AssetID id);

        struct SceneAllocationBudget
        {
            // Ordinary entities have their own count bound. Keep a separate allowance for
            // allocations driven by mesh attributes, material slots and model overrides.
            uint64_t ExtraUnits = 0, TextBytes = 0, MeshBytes = 0;
            void     AddExtra(uint64_t units)
            {
                ExtraUnits += units;
                Require(ExtraUnits <= 1024 * 1024, "Scene mesh and override allocation limit (1048576 units)");
            }
            void     AddEditable(uint64_t bytes, uint64_t attributes, uint64_t materials)
            {
                Require(bytes <= EditableBytes - MeshBytes, "Scene editable payload limit (32 MiB)");
                MeshBytes += bytes;
                AddExtra(16 + attributes * 16 + materials);
            }
            void AddEditable(const EditableMeshComponent& component, bool generated, size_t materials)
            {
                uint64_t bytes      = component.Mesh.Positions.size() * 12ull + component.Mesh.Faces.size() * 4ull;
                uint64_t attributes = 0;
                for (const auto& face : component.Mesh.Faces)
                {
                    bytes += face.Indices.size() * 4ull;
                    if (face.Material || face.SmoothingGroup || !(face.UV == FaceUV {}))
                        ++attributes;
                }
                AddEditable(bytes, generated ? 0 : attributes, materials);
            }
            void Add(size_t textBytes, const ProductModelComponent* model)
            {
                TextBytes += textBytes;
                Require(TextBytes <= SceneBytes, "Scene text limit (64 MiB)");
                if (model)
                {
                    auto valid = ValidateProductModelComponent(*model);
                    if (auto error = std::get_if<AssetError>(&valid))
                        throw std::runtime_error(error->Message);
                    AddExtra(model->Overrides.size() * 8);
                }
            }
        };
        template<typename T>
        YAML::Node Vector(T value, size_t count)
        {
            YAML::Node node;
            for (size_t i = 0; i < count; ++i)
            {
                Require(std::isfinite(value[i]), "Non-finite Scene vector");
                node.push_back(value[i]);
            }
            return node;
        }
    } // namespace SceneYaml
} // namespace Kans
