#include "kspch.h"
#include "SceneSerializer.h"
#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <cstring>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Animation/DeformationProduct.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Scene/Entity.h"
#include "SceneAssetReferences.h"
#include "SceneSnapshot.h"
#include "SceneComponentYaml.h"

namespace Kans
{
    using namespace SceneYaml;

    namespace SceneYaml
    {
        YAML::Node EncodeGeometry(const GeometryCacheComponent& c)
        {
            YAML::Node n;
            n["Start"]    = c.Start;
            n["End"]      = c.End;
            n["Offset"]   = c.Offset;
            n["Rate"]     = c.Rate;
            n["Timeline"] = c.Timeline;
            n["Loop"]     = c.Loop;
            n["Nearest"]  = c.Nearest;
            if (c.Asset.IsValid())
                n["Asset"] = c.Asset.ToString();
            else if (c.Product)
            {
                auto bytes   = c.Product->Encode();
                n["Payload"] = YAML::Binary(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
            }
            return n;
        }
        void DecodeGeometry(const YAML::Node& n, GeometryCacheComponent& c)
        {
            c.Start    = n["Start"].as<double>();
            c.End      = n["End"].as<double>();
            c.Offset   = n["Offset"].as<double>();
            c.Rate     = n["Rate"].as<double>();
            c.Timeline = n["Timeline"].as<bool>();
            c.Loop     = n["Loop"].as<bool>();
            c.Nearest  = n["Nearest"].as<bool>();
            if (!std::isfinite(c.Start) || !std::isfinite(c.End) || !std::isfinite(c.Offset) || !std::isfinite(c.Rate))
                throw std::runtime_error("Invalid geometry section");
            if (n["Asset"])
                c.Asset = AssetID::FromString(n["Asset"].as<std::string>());
            else if (n["Payload"])
            {
                auto bytes = n["Payload"].as<YAML::Binary>();
                c.Product  = GeometryCache::Read(bytes.data(), bytes.size());
            }
        }

        // Older files may carry a descriptor alongside authored geometry. Only elide an
        // exact reconstruction, including face attributes and material assignments.
        bool GeneratedGeometry(const EditableMeshComponent& component)
        {
            return component.Shape && component.Mesh == GenerateShape(*component.Shape);
        }

        YAML::Node EncodeDeformation(const MeshDeformation& settings)
        {
            YAML::Node node(YAML::NodeType::Map);
            if (settings.Mode != SkinningMode::Linear)
                node["Mode"] = int(settings.Mode);
            if (settings.BlendTexture)
                node["BlendTexture"] = IdentityText(*settings.BlendTexture);
            if (settings.BlendChannel)
                node["BlendChannel"] = settings.BlendChannel;
            for (const auto& d : settings.Stack)
            {
                YAML::Node entry;
                entry["Type"] = int(d.Type);
                if (d.Space != DeformerSpace::Object)
                    entry["Space"] = int(d.Space);
                if (!d.Enabled)
                    entry["Enabled"] = false;
                if (d.MaskTexture)
                    entry["MaskTexture"] = IdentityText(*d.MaskTexture);
                if (d.RecomputeNormals)
                    entry["RecomputeNormals"] = *d.RecomputeNormals;
                if (d.PoseDriver)
                    entry["PoseDriver"] = true;
                if (d.Mask != -1)
                    entry["Mask"] = d.Mask;
                if (d.Weight != 1)
                    entry["Weight"] = d.Weight;
                if (d.Amount != .01f)
                    entry["Amount"] = d.Amount;
                if (d.Radius != .5f)
                    entry["Radius"] = d.Radius;
                if (d.HalfLength)
                    entry["HalfLength"] = d.HalfLength;
                if (d.Falloff)
                    entry["Falloff"] = d.Falloff;
                if (d.Entity)
                    entry["Entity"] = d.Entity;
                if (!d.Driver.empty())
                    entry["Driver"] = d.Driver;
                if (d.Shader.IsValid())
                    entry["Shader"] = IdentityText(d.Shader);
                for (int i = 0; i < 3; ++i)
                    if (d.Offset[i])
                        entry[std::string(1, "XYZ"[i])] = d.Offset[i];
                node["Stack"].push_back(entry);
            }
            return node;
        }
        MeshDeformation DecodeDeformation(const YAML::Node& node)
        {
            Keys(node, {"Mode", "BlendChannel", "BlendTexture", "Stack"});
            MeshDeformation settings;
            if (node["Mode"])
                settings.Mode = SkinningMode(node["Mode"].as<int>());
            if (node["BlendTexture"])
                settings.BlendTexture = Identity(node["BlendTexture"]);
            if (node["BlendChannel"])
                settings.BlendChannel = node["BlendChannel"].as<int>();
            Require(unsigned(settings.Mode) <= 2 && unsigned(settings.BlendChannel) < 4,
                    "Invalid skinning mode or channel");
            auto stack = node["Stack"];
            if (!stack)
                return settings;
            Require(stack.IsSequence() && stack.size() <= 256, "Invalid deformer stack");
            for (auto e : stack)
            {
                Keys(e,
                     {"Type",
                      "Space",
                      "Enabled",
                      "Mask",
                      "MaskTexture",
                      "RecomputeNormals",
                      "PoseDriver",
                      "Weight",
                      "Amount",
                      "Radius",
                      "HalfLength",
                      "Falloff",
                      "Driver",
                      "Entity",
                      "Shader",
                      "X",
                      "Y",
                      "Z"});
                auto& d = settings.Stack.emplace_back();
                d.Type  = DeformerType(e["Type"].as<int>());
                if (e["Space"])
                    d.Space = DeformerSpace(e["Space"].as<int>());
                if (e["Enabled"])
                    d.Enabled = e["Enabled"].as<bool>();
                if (e["MaskTexture"])
                    d.MaskTexture = Identity(e["MaskTexture"]);
                if (e["RecomputeNormals"])
                    d.RecomputeNormals = e["RecomputeNormals"].as<bool>();
                if (e["PoseDriver"])
                    d.PoseDriver = e["PoseDriver"].as<bool>();
                if (e["Mask"])
                    d.Mask = e["Mask"].as<int>();
                if (e["Entity"])
                    d.Entity = e["Entity"].as<uint64_t>();
                if (e["Driver"])
                    d.Driver = Text(e["Driver"]);
                if (e["Shader"])
                    d.Shader = Identity(e["Shader"]);
                auto scalar = [&](const char* key, float& value) {
                    if (e[key])
                        value = e[key].as<float>();
                    Require(std::isfinite(value), "Non-finite deformer parameter");
                };
                scalar("Weight", d.Weight);
                scalar("Amount", d.Amount);
                scalar("Radius", d.Radius);
                scalar("HalfLength", d.HalfLength);
                scalar("Falloff", d.Falloff);
                scalar("X", d.Offset.x);
                scalar("Y", d.Offset.y);
                scalar("Z", d.Offset.z);
                Require(unsigned(d.Type) <= 3 && unsigned(d.Space) <= 2 && d.Mask >= -1 && d.Mask <= 3 &&
                            d.Weight >= 0 && d.Weight <= 1 && d.Radius >= 0 && d.HalfLength >= 0 && d.Falloff >= 0,
                        "Invalid deformer");
            }
            return settings;
        }
        YAML::Node EncodeMesh(const MeshComponent& mesh)
        {
            YAML::Node value;
            if (mesh.SortingLayer)
                value["SortingLayer"] = mesh.SortingLayer;
            if (mesh.SortingOrder)
                value["SortingOrder"] = mesh.SortingOrder;
            value["Mesh"]        = IdentityText(mesh.Mesh);
            value["CastShadows"] = mesh.CastShadows;
            if (mesh.RenderCustomDepth)
                value["RenderCustomDepth"] = true;
            if (mesh.CustomStencil)
                value["CustomStencil"] = uint32_t(mesh.CustomStencil);
            value["ReceiveShadows"] = mesh.ReceiveShadows;
            if (mesh.Deformation != MeshDeformation {})
                value["Deformation"] = EncodeDeformation(mesh.Deformation);
            if (mesh.CullScreenSize > 0.f)
                value["CullScreenSize"] = mesh.CullScreenSize;
            value["Materials"]      = YAML::Node(YAML::NodeType::Sequence);
            Require(mesh.Materials.size() <= 65536, "Too many mesh materials");
            for (auto material : mesh.Materials)
                value["Materials"].push_back(IdentityText(material));
            if (mesh.Section)
                value["Section"] = *mesh.Section;
            return value;
        }
        MeshComponent DecodeMesh(const YAML::Node& value)
        {
            Keys(value,
                 {"SortingLayer",
                  "SortingOrder",
                  "Mesh",
                  "Materials",
                  "Section",
                  "CastShadows",
                  "ReceiveShadows",
                  "RenderCustomDepth",
                  "CustomStencil",
                  "Deformation",
                  "CullScreenSize"});
            MeshComponent mesh;
            mesh.SortingLayer = value["SortingLayer"].as<uint32_t>(0);
            mesh.SortingOrder = value["SortingOrder"].as<int>(0);
            mesh.Mesh = Identity(value["Mesh"]);
            if (value["Deformation"])
                mesh.Deformation = DecodeDeformation(value["Deformation"]);
            if (value["RenderCustomDepth"])
                mesh.RenderCustomDepth = value["RenderCustomDepth"].as<bool>();
            if (value["CustomStencil"])
            {
                const auto stencil = value["CustomStencil"].as<uint32_t>();
                Require(stencil <= 255, "Invalid custom stencil");
                mesh.CustomStencil = uint8_t(stencil);
            }
            if (value["CastShadows"])
                mesh.CastShadows = value["CastShadows"].as<bool>();
            if (value["ReceiveShadows"])
                mesh.ReceiveShadows = value["ReceiveShadows"].as<bool>();
            Require(value["Materials"].IsSequence() && value["Materials"].size() <= 65536, "Invalid mesh materials");
            for (const auto& material : value["Materials"])
                mesh.Materials.push_back(Identity(material));
            if (value["CullScreenSize"])
            {
                mesh.CullScreenSize = value["CullScreenSize"].as<float>();
                Require(std::isfinite(mesh.CullScreenSize) && mesh.CullScreenSize >= 0.f && mesh.CullScreenSize <= 1.f,
                        "Invalid mesh cull screen size");
            }
            if (value["Section"])
                mesh.Section = SceneIndex(value["Section"]);
            return mesh;
        }
    } // namespace SceneYaml

    namespace
    {
        const char* ShapeNames[] =
            {"Cube", "Plane", "Sphere", "Cylinder", "Cone", "Torus", "Stairs", "Arch", "Pipe", "Prism"};

        const std::pair<const char*, float ShapeDesc::*> ShapeFloats[] = {{"Width", &ShapeDesc::Width},
                                                                          {"Depth", &ShapeDesc::Depth},
                                                                          {"Height", &ShapeDesc::Height},
                                                                          {"Radius", &ShapeDesc::Radius},
                                                                          {"MajorRadius", &ShapeDesc::MajorRadius},
                                                                          {"MinorRadius", &ShapeDesc::MinorRadius},
                                                                          {"OuterRadius", &ShapeDesc::OuterRadius},
                                                                          {"Thickness", &ShapeDesc::Thickness},
                                                                          {"Angle", &ShapeDesc::Angle}};

        const std::pair<const char*, int ShapeDesc::*>   ShapeInts[] = {{"Segments", &ShapeDesc::Segments},
                                                                        {"Rings", &ShapeDesc::Rings},
                                                                        {"Sides", &ShapeDesc::Sides},
                                                                        {"HeightSegments", &ShapeDesc::HeightSegments},
                                                                        {"Rows", &ShapeDesc::Rows},
                                                                        {"Columns", &ShapeDesc::Columns},
                                                                        {"Steps", &ShapeDesc::Steps}};

        YAML::Node                                       FlowVector(glm::vec2 v)
        {
            auto node = Vector(v, 2);
            node.SetStyle(YAML::EmitterStyle::Flow);
            return node;
        }
        YAML::Node EncodeShape(ShapeDesc d)
        {
            Sanitize(d);
            const ShapeDesc defaults;
            YAML::Node      node;
            node["Type"] = ShapeNames[int(d.Type)];
            if (d.Size != defaults.Size)
                node["Size"] = Vector(d.Size, 3);
            if (d.Subdivisions != defaults.Subdivisions)
                for (int i = 0; i < 3; ++i)
                    node["Subdivisions"].push_back(d.Subdivisions[i]);
            for (auto [name, member] : ShapeFloats)
                if (d.*member != defaults.*member)
                    node[name] = d.*member;
            for (auto [name, member] : ShapeInts)
                if (d.*member != defaults.*member)
                    node[name] = d.*member;
            if (!d.SideWalls)
                node["SideWalls"] = false;
            node.SetStyle(YAML::EmitterStyle::Flow);
            return node;
        }
        ShapeDesc DecodeShape(const YAML::Node& node)
        {
            Keys(node, {"Type",        "Size",           "Subdivisions", "Width",     "Depth", "Height",   "Radius",
                        "MajorRadius", "MinorRadius",    "OuterRadius",  "Thickness", "Angle", "Segments", "Rings",
                        "Sides",       "HeightSegments", "Rows",         "Columns",   "Steps", "SideWalls"});
            ShapeDesc d;
            auto      type = Text(node["Type"]);
            auto      it   = std::find(std::begin(ShapeNames), std::end(ShapeNames), type);
            Require(it != std::end(ShapeNames), "Unknown shape type");
            d.Type = ShapeType(it - std::begin(ShapeNames));
            if (node["Size"])
                d.Size = Vec3(node["Size"]);
            if (node["Subdivisions"])
            {
                auto values = node["Subdivisions"];
                Require(values.IsSequence() && values.size() == 3, "Invalid shape subdivisions");
                for (int i = 0; i < 3; ++i)
                    d.Subdivisions[i] = values[i].as<int>();
            }
            for (auto [name, member] : ShapeFloats)
                if (node[name])
                    d.*member = Number(node[name]);
            for (auto [name, member] : ShapeInts)
                if (node[name])
                    d.*member = node[name].as<int>();
            if (node["SideWalls"])
                d.SideWalls = node["SideWalls"].as<bool>();
            Sanitize(d);
            return d;
        }
        constexpr char Base64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

        std::string    EncodeWords(const std::vector<uint32_t>& words)
        {
            std::string  text;
            const size_t bytes = words.size() * 4;
            text.reserve((bytes + 2) / 3 * 4);
            const auto byte = [&](size_t index) { return (words[index / 4] >> (8 * (index % 4))) & 255u; };
            for (size_t i = 0; i < bytes; i += 3)
            {
                uint32_t value = byte(i) << 16;
                if (i + 1 < bytes)
                    value |= byte(i + 1) << 8;
                if (i + 2 < bytes)
                    value |= byte(i + 2);
                text += Base64Alphabet[value >> 18];
                text += Base64Alphabet[(value >> 12) & 63];
                text += i + 1 < bytes ? Base64Alphabet[(value >> 6) & 63] : '=';
                text += i + 2 < bytes ? Base64Alphabet[value & 63] : '=';
            }
            return text;
        }
        uint64_t PackedBytes(const YAML::Node& node)
        {
            Require(node.IsScalar(), "Missing packed editable array");
            const auto& text = node.Scalar();
            Require(text.size() % 4 == 0 && text.size() <= (EditableBytes + 2) / 3 * 4,
                    "Invalid packed editable array size");
            uint64_t bytes = text.size() / 4 * 3;
            if (!text.empty() && text.back() == '=')
                --bytes;
            if (text.size() > 1 && text[text.size() - 2] == '=')
                --bytes;
            Require(bytes % 4 == 0, "Packed editable array is not a uint32 stream");
            return bytes;
        }
        std::vector<uint32_t> DecodeWords(const YAML::Node& node, uint64_t bytes)
        {
            static const auto table = [] {
                std::array<int, 256> values;
                values.fill(-1);
                for (int i = 0; i < 64; ++i)
                    values[uint8_t(Base64Alphabet[i])] = i;
                return values;
            }();
            const auto&           text = node.Scalar();
            std::vector<uint32_t> words(size_t(bytes / 4), 0);
            size_t                cursor = 0;
            for (size_t i = 0; i < text.size(); i += 4)
            {
                uint32_t value   = 0;
                int      padding = 0;
                for (int j = 0; j < 4; ++j)
                {
                    const auto c = uint8_t(text[i + j]);
                    if (c == '=')
                    {
                        Require(i + 4 == text.size() && j >= 2, "Invalid base64 padding");
                        ++padding;
                        value <<= 6;
                    }
                    else
                    {
                        Require(padding == 0 && table[c] >= 0, "Invalid base64 character");
                        value = (value << 6) | uint32_t(table[c]);
                    }
                }
                Require((padding != 1 || (value & 255) == 0) && (padding != 2 || (value & 65535) == 0),
                        "Noncanonical base64 padding bits");
                for (int j = 0; j < 3 - padding; ++j)
                {
                    Require(cursor < bytes, "Invalid packed editable length");
                    words[cursor / 4] |= ((value >> (16 - 8 * j)) & 255u) << (8 * (cursor % 4));
                    ++cursor;
                }
            }
            Require(cursor == bytes, "Invalid packed editable length");
            return words;
        }
    } // namespace

    namespace SceneYaml
    {
        YAML::Node EncodeEditable(const EditableMeshComponent& c, bool referencesOnly)
        {
            auto error = c.Mesh.Validate();
            if (!error.empty())
                throw std::runtime_error(error);
            Require(c.Materials.size() <= 65536, "Too many editable mesh materials");
            YAML::Node            node;
            if (c.SortingLayer)
                node["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                node["SortingOrder"] = c.SortingOrder;
            if (!referencesOnly && !GeneratedGeometry(c))
            {
                std::vector<uint32_t> positions, sizes, indices;
                positions.reserve(c.Mesh.Positions.size() * 3);
                sizes.reserve(c.Mesh.Faces.size());
                for (auto p : c.Mesh.Positions)
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        uint32_t bits;
                        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
                        std::memcpy(&bits, &p[axis], 4);
                        positions.push_back(bits);
                    }
                for (uint32_t f = 0; f < c.Mesh.Faces.size(); ++f)
                {
                    const auto& face = c.Mesh.Faces[f];
                    sizes.push_back(uint32_t(face.Indices.size()));
                    indices.insert(indices.end(), face.Indices.begin(), face.Indices.end());
                    if (!face.Material && !face.SmoothingGroup && face.UV == FaceUV {})
                        continue;
                    YAML::Node value;
                    value["Face"] = f;
                    if (face.Material)
                        value["Material"] = face.Material;
                    if (face.SmoothingGroup)
                        value["SmoothingGroup"] = face.SmoothingGroup;
                    if (face.UV.Scale != glm::vec2(1))
                        value["Scale"] = FlowVector(face.UV.Scale);
                    if (face.UV.Offset != glm::vec2(0))
                        value["Offset"] = FlowVector(face.UV.Offset);
                    if (face.UV.Rotation != 0)
                        value["Rotation"] = face.UV.Rotation;
                    value.SetStyle(YAML::EmitterStyle::Flow);
                    node["FaceAttributes"].push_back(value);
                }
                node["Positions"] = EncodeWords(positions);
                node["FaceSizes"] = EncodeWords(sizes);
                node["Indices"]   = EncodeWords(indices);
            }
            if (c.Shape)
                node["Shape"] = EncodeShape(*c.Shape);
            node["Materials"] = YAML::Node(YAML::NodeType::Sequence);
            for (auto material : c.Materials)
                node["Materials"].push_back(IdentityText(material));
            node["Materials"].SetStyle(YAML::EmitterStyle::Flow);
            if (c.RenderCustomDepth)
                node["RenderCustomDepth"] = true;
            if (c.CustomStencil)
                node["CustomStencil"] = uint32_t(c.CustomStencil);
            if (!c.CastShadows)
                node["CastShadows"] = false;
            if (!c.ReceiveShadows)
                node["ReceiveShadows"] = false;
            return node;
        }
        EditableMeshComponent DecodeEditable(const YAML::Node& node, SceneAllocationBudget& budget)
        {
            Keys(node,
                 {"SortingLayer",
                  "SortingOrder",
                  "Positions",
                  "FaceSizes",
                  "Indices",
                  "FaceAttributes",
                  "Shape",
                  "Materials",
                  "CastShadows",
                  "RenderCustomDepth",
                  "CustomStencil",
                  "ReceiveShadows"});
            const auto positions = node["Positions"], sizes = node["FaceSizes"], indices = node["Indices"],
                       attributes = node["FaceAttributes"], materials = node["Materials"];
            EditableMeshComponent c;
            c.SortingLayer = node["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder = node["SortingOrder"].as<int>(0);
            if (node["Shape"])
                c.Shape = DecodeShape(node["Shape"]);
            if (c.Shape && !positions && !sizes && !indices && !attributes)
            {
                Require(materials.IsSequence() && materials.size() <= 65536, "Invalid primitive materials");
                RegenerateShape(c);
                budget.AddEditable(c, true, materials.size());
            }
            else
            {
                const auto positionBytes = PackedBytes(positions), sizeBytes = PackedBytes(sizes),
                           indexBytes = PackedBytes(indices);
                Require(positionBytes % 12 == 0 && sizeBytes / 4 <= indexBytes / 12 && materials.IsSequence() &&
                            materials.size() <= 65536 &&
                            (!attributes || (attributes.IsSequence() && attributes.size() <= sizeBytes / 4)),
                        "Invalid packed editable array counts");
                // Charge all decoded bytes before allocating any decoded arrays or polygon storage.
                budget.AddEditable(
                    positionBytes + sizeBytes + indexBytes, attributes ? attributes.size() : 0, materials.size());
                const auto faceSizes = DecodeWords(sizes, sizeBytes);
                uint64_t   corners   = 0;
                for (auto count : faceSizes)
                {
                    Require(count >= 3 && count <= indexBytes / 4 - corners, "Invalid packed face size");
                    corners += count;
                }
                Require(corners == indexBytes / 4, "Packed face sizes do not match indices");
                const auto            positionWords = DecodeWords(positions, positionBytes),
                                      indexWords    = DecodeWords(indices, indexBytes);
                c.Mesh.Positions.resize(size_t(positionBytes / 12));
                for (size_t i = 0; i < positionWords.size(); ++i)
                    std::memcpy(&c.Mesh.Positions[i / 3][i % 3], &positionWords[i], 4);
                for (auto index : indexWords)
                    Require(index < c.Mesh.Positions.size(), "Packed face index out of range");
                c.Mesh.Faces.resize(faceSizes.size());
                size_t cursor = 0;
                for (size_t f = 0; f < faceSizes.size(); ++f)
                {
                    c.Mesh.Faces[f].Indices.assign(indexWords.begin() + cursor, indexWords.begin() + cursor + faceSizes[f]);
                    cursor += faceSizes[f];
                }
                std::set<uint32_t> seen;
                if (attributes)
                    for (const auto& value : attributes)
                    {
                        Keys(value, {"Face", "Material", "SmoothingGroup", "Scale", "Offset", "Rotation"});
                        auto f = SceneIndex(value["Face"]);
                        Require(f < c.Mesh.Faces.size() && seen.insert(f).second, "Invalid/duplicate face attribute index");
                        auto& face = c.Mesh.Faces[f];
                        if (value["Material"])
                            face.Material = SceneIndex(value["Material"]);
                        if (value["SmoothingGroup"])
                            face.SmoothingGroup = SceneIndex(value["SmoothingGroup"]);
                        const auto vec2 = [&](const YAML::Node& v) {
                            Require(v.IsSequence() && v.size() == 2, "Invalid editable UV vector");
                            return glm::vec2(Number(v[0]), Number(v[1]));
                        };
                        if (value["Scale"])
                            face.UV.Scale = vec2(value["Scale"]);
                        if (value["Offset"])
                            face.UV.Offset = vec2(value["Offset"]);
                        if (value["Rotation"])
                            face.UV.Rotation = Number(value["Rotation"]);
                    }
            }
            for (const auto& material : materials)
                c.Materials.push_back(Identity(material));
            if (node["RenderCustomDepth"])
                c.RenderCustomDepth = node["RenderCustomDepth"].as<bool>();
            if (node["CustomStencil"])
            {
                const auto stencil = node["CustomStencil"].as<uint32_t>();
                Require(stencil <= 255, "Invalid custom stencil");
                c.CustomStencil = uint8_t(stencil);
            }
            if (node["CastShadows"])
                c.CastShadows = node["CastShadows"].as<bool>();
            if (node["ReceiveShadows"])
                c.ReceiveShadows = node["ReceiveShadows"].as<bool>();
            if (auto error = c.Mesh.Validate(); !error.empty())
                throw std::runtime_error(error);
            return c;
        }
    } // namespace SceneYaml
} // namespace Kans
