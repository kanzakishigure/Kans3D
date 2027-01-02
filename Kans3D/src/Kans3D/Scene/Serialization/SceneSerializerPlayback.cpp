#include "kspch.h"
#include "SceneSerializer.h"
#include <map>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/Scene/Entity.h"
#include "SceneAssetReferences.h"
#include "SceneSnapshot.h"
#include "SceneComponentYaml.h"

namespace Kans
{
    using namespace SceneYaml;

    namespace SceneYaml
    {
        YAML::Node EncodeScripts(const ScriptComponent& scripts)
        {
            YAML::Node node;
            auto list = node["Entries"] = YAML::Node(YAML::NodeType::Sequence);
            std::set<uint64_t> ids;
            for (const auto& entry : scripts.Entries)
            {
                Require(entry.InstanceID && ids.insert(entry.InstanceID).second, "Invalid script ID");
                Require(entry.ClassName.size() <= 4096 && entry.ClassName.find('\0') == std::string::npos, "Invalid Script name");
                YAML::Node item;
                item["InstanceID"] = entry.InstanceID;
                item["ClassName"] = entry.ClassName;
                item["Enabled"] = entry.Enabled;
                if (entry.Patch) item["Patch"] = true;
                if (entry.OverrideEnabled) item["OverrideEnabled"] = true;
                for (const auto& [key, value] : entry.Fields)
                {
                    item["Fields"][key] = value;
                    if (value.find("$asset") == std::string::npos)
                        continue;
                    VisitStoredScriptAssets(value, [&](const std::string& text) { item["Assets"].push_back(text); });
                }
                list.push_back(item);
            }
            return node;
        }

        ScriptComponent DecodeScripts(const YAML::Node& node)
        {
            if (node["ClassName"])
            {
                Keys(node, {"ClassName"});
                // Legacy files have exactly one slot. IDs are local to the owner.
                ScriptComponent scripts;
                scripts.Entries.push_back({Text(node["ClassName"]), true, 1});
                return scripts;
            }
            Keys(node, {"Entries"});
            const auto list = node["Entries"];
            Require(list.IsSequence(), "Invalid script list");
            ScriptComponent result;
            std::set<uint64_t> ids;
            for (auto item : list)
            {
                Keys(item, {"InstanceID", "ClassName", "Enabled", "Fields", "Assets", "Patch", "OverrideEnabled"});
                auto id = item["InstanceID"].as<uint64_t>();
                Require(id && ids.insert(id).second, "Invalid script ID");
                result.Entries.push_back({Text(item["ClassName"]), item["Enabled"].as<bool>(), id});
                result.Entries.back().Patch = item["Patch"].as<bool>(false);
                result.Entries.back().OverrideEnabled = item["OverrideEnabled"].as<bool>(false);
                if (item["Fields"])
                    result.Entries.back().Fields = item["Fields"].as<std::map<std::string, std::string>>();
            }
            return result;
        }

        YAML::Node EncodeMusicSet(const MusicSetPlayerComponent& component)
        {
            YAML::Node node;
            if (component.Asset.IsValid())
                node["Asset"] = component.Asset.ToString();
            node["BusOverride"]  = component.BusOverride;
            node["InitialState"] = component.InitialState;
            node["PlayOnStart"]  = component.PlayOnStart;
            node["Parameters"]   = YAML::Node(YAML::NodeType::Map);
            for (const auto& [name, value] : component.Parameters)
                node["Parameters"][name] = value;
            return node;
        }

        MusicSetPlayerComponent DecodeMusicSet(const YAML::Node& node)
        {
            Keys(node, {"Asset", "BusOverride", "InitialState", "PlayOnStart", "Parameters"});
            MusicSetPlayerComponent component;
            if (node["Asset"])
                component.Asset = Identity(node["Asset"]);
            if (node["BusOverride"])
                component.BusOverride = Text(node["BusOverride"]);
            if (node["InitialState"])
                component.InitialState = Text(node["InitialState"]);
            if (node["PlayOnStart"])
                component.PlayOnStart = node["PlayOnStart"].as<bool>();
            if (const auto parameters = node["Parameters"])
            {
                Require(parameters.IsMap(), "Music set parameters must be a map");
                for (const auto& pair : parameters)
                    Require(component.Parameters.emplace(Text(pair.first), Number(pair.second)).second,
                            "Duplicate music set parameter override");
            }
            return component;
        }

        YAML::Node EncodeAudioSource(const AudioSourceComponent& c)
        {
            YAML::Node v;
            v["Clip"] = c.Clip.ToString();
            if (c.Kind)
                v["Kind"] = int(*c.Kind);
            if (c.GetSourceKind() == AudioSourceKind::Generator || c.Generator != AudioGeneratorFormat {})
            {
                v["GeneratorChannels"]   = c.Generator.Channels;
                v["GeneratorSampleRate"] = c.Generator.SampleRate;
            }
            if (c.Event.IsValid())
                v["Event"] = c.Event.ToString();
            if (c.AttenuationAsset.IsValid())
                v["AttenuationAsset"] = c.AttenuationAsset.ToString();
            if (!(c.Shape == AudioEmitterShape {}))
            {
                auto shape      = v["Shape"];
                shape["Type"]   = int(c.Shape.Type);
                shape["Radius"] = c.Shape.Radius;
                auto extents    = shape["HalfExtents"];
                extents.SetStyle(YAML::EmitterStyle::Flow);
                for (int axis = 0; axis < 3; ++axis)
                    extents.push_back(c.Shape.HalfExtents[axis]);
                shape["Length"] = c.Shape.Length;
            }
            v["Attenuation"]    = int(c.Attenuation);
            v["Volume"]         = c.Volume;
            v["Pitch"]          = c.Pitch;
            v["PlayOnStart"]    = c.PlayOnStart;
            v["Loop"]           = c.Loop;
            v["Spatial"]        = c.Spatial;
            if (c.Spatializer)
                v["Spatializer"] = int(*c.Spatializer);
            if (c.SpatialBlend)
                v["SpatialBlend"] = *c.SpatialBlend;
            if (c.Occlusion != AudioOcclusionOverrides {})
                v["AcousticOcclusion"] = EncodeAudioOcclusion(c.Occlusion);
            v["Pan"]            = c.Pan;
            if (!c.ReverbZoneSend)
                v["ReverbZoneSend"] = false;
            if (c.PinToCenter)
                v["PinToCenter"] = true;
            if (c.LfeSendDb != AudioSendOffDb)
                v["LfeSendDb"] = c.LfeSendDb;
            v["MinDistance"]    = c.MinDistance;
            v["MaxDistance"]    = c.MaxDistance;
            v["Rolloff"]        = c.Rolloff;
            v["DopplerFactor"]  = c.DopplerFactor;
            v["ConeInnerAngle"] = c.ConeInnerAngle;
            v["ConeOuterAngle"] = c.ConeOuterAngle;
            v["ConeOuterGain"]  = c.ConeOuterGain;
            if (c.Bus != MasterAudioBus)
                v["Bus"] = c.Bus;
            if (c.Priority != DefaultAudioVoicePriority)
                v["Priority"] = static_cast<unsigned>(c.Priority);
            if (!c.ConcurrencyGroup.empty())
                v["ConcurrencyGroup"] = c.ConcurrencyGroup;
            return v;
        }

        YAML::Node EncodeAudioReverbZone(const AudioReverbZoneComponent& zone)
        {
            YAML::Node node;
            node["Shape"]  = zone.Shape == AudioReverbZoneShape::Sphere ? "Sphere" : "Box";
            node["Radius"] = zone.Radius;
            auto extents   = node["HalfExtents"];
            extents.SetStyle(YAML::EmitterStyle::Flow);
            for (int axis = 0; axis < 3; ++axis)
                extents.push_back(zone.HalfExtents[axis]);
            node["FadeDistance"] = zone.FadeDistance;
            node["Bus"]          = zone.Bus;
            node["SendDb"]       = zone.SendDb;
            node["Priority"]     = zone.Priority;
            return node;
        }

        AudioReverbZoneComponent DecodeAudioReverbZone(const YAML::Node& node)
        {
            Keys(node, {"Shape", "Radius", "HalfExtents", "FadeDistance", "Bus", "SendDb", "Priority"});
            AudioReverbZoneComponent zone;
            if (node["Shape"])
            {
                const auto shape = Text(node["Shape"]);
                Require(shape == "Sphere" || shape == "Box", "Invalid audio reverb zone shape");
                zone.Shape = shape == "Box" ? AudioReverbZoneShape::Box : AudioReverbZoneShape::Sphere;
            }
            if (node["Radius"])
                zone.Radius = Number(node["Radius"]);
            if (const auto extents = node["HalfExtents"])
            {
                Require(extents.IsSequence() && extents.size() == 3, "Expected three reverb zone half extents");
                for (int axis = 0; axis < 3; ++axis)
                    zone.HalfExtents[axis] = Number(extents[axis]);
            }
            if (node["FadeDistance"])
                zone.FadeDistance = Number(node["FadeDistance"]);
            if (node["Bus"])
                zone.Bus = Text(node["Bus"]);
            if (node["SendDb"])
                zone.SendDb = node["SendDb"].as<float>();
            if (node["Priority"])
                zone.Priority = node["Priority"].as<int>();
            Require(zone.Radius >= 0 && glm::all(glm::greaterThanEqual(zone.HalfExtents, glm::vec3(0))) &&
                        zone.FadeDistance >= 0 && IsValidAudioBusLevel(zone.SendDb),
                    "Invalid audio reverb zone range");
            return zone;
        }

        AudioSourceComponent DecodeAudioSource(const YAML::Node& node)
        {
            Keys(node,
                 {"Clip",
                  "Event",
                  "Kind",
                  "GeneratorChannels",
                  "GeneratorSampleRate",
                  "AttenuationAsset",
                  "Shape",
                  "Bus",
                  "Priority",
                  "ConcurrencyGroup",
                  "Volume",
                  "Pitch",
                  "PlayOnStart",
                  "Loop",
                  "Spatial",
                  "Spatializer",
                  "SpatialBlend",
                  "AcousticOcclusion",
                  "Pan",
                  "ReverbZoneSend",
                  "LfeSendDb",
                  "PinToCenter",
                  "Attenuation",
                  "MinDistance",
                  "MaxDistance",
                  "Rolloff",
                  "DopplerFactor",
                  "ConeInnerAngle",
                  "ConeOuterAngle",
                  "ConeOuterGain"});
            AudioSourceComponent c;
            if (node["Kind"])
            {
                const int kind = node["Kind"].as<int>();
                Require(kind >= int(AudioSourceKind::Clip) && kind <= int(AudioSourceKind::Generator),
                        "Invalid audio source kind");
                c.Kind = static_cast<AudioSourceKind>(kind);
            }
            Require(c.Kind == AudioSourceKind::Generator || node["Clip"] || node["Event"],
                    "AudioSourceComponent requires Clip or Event");
            if (node["GeneratorChannels"])
                c.Generator.Channels = node["GeneratorChannels"].as<uint32_t>();
            if (node["GeneratorSampleRate"])
                c.Generator.SampleRate = node["GeneratorSampleRate"].as<uint32_t>();
            Require(c.Generator.IsValid(), "Invalid audio generator format");
            if (node["Clip"])
                c.Clip = AssetID::FromString(Text(node["Clip"]));
            if (node["Event"])
                c.Event = AssetID::FromString(Text(node["Event"]));
            if (node["AttenuationAsset"])
                c.AttenuationAsset = AssetID::FromString(Text(node["AttenuationAsset"]));
            if (const auto shape = node["Shape"])
            {
                Keys(shape, {"Type", "Radius", "HalfExtents", "Length"});
                const int type = shape["Type"].as<int>();
                Require(type >= 0 && type <= int(AudioSourceShape::Line), "Invalid audio source shape");
                c.Shape.Type = static_cast<AudioSourceShape>(type);
                if (shape["Radius"])
                    c.Shape.Radius = Number(shape["Radius"]);
                if (shape["Length"])
                    c.Shape.Length = Number(shape["Length"]);
                if (const auto extents = shape["HalfExtents"])
                {
                    Require(extents.IsSequence() && extents.size() == 3, "Expected three audio box half extents");
                    for (int axis = 0; axis < 3; ++axis)
                        c.Shape.HalfExtents[axis] = Number(extents[axis]);
                }
                Require(c.Shape.Radius >= 0 && c.Shape.Length >= 0 &&
                            glm::all(glm::greaterThanEqual(c.Shape.HalfExtents, glm::vec3(0))),
                        "Audio source shape dimensions must be nonnegative");
            }
            if (node["Bus"])
                c.Bus = Text(node["Bus"]);
            if (node["Priority"])
            {
                const auto priority = node["Priority"].as<int>();
                Require(priority >= 0 && priority <= 255, "Invalid audio voice priority");
                c.Priority = static_cast<uint8_t>(priority);
            }
            if (node["ConcurrencyGroup"])
                c.ConcurrencyGroup = Text(node["ConcurrencyGroup"]);
            c.Volume               = Number(node["Volume"]);
            c.Pitch                = Number(node["Pitch"]);
            c.PlayOnStart          = node["PlayOnStart"].as<bool>();
            c.Loop                 = node["Loop"].as<bool>();
            c.Spatial              = node["Spatial"].as<bool>();
            if (node["Spatializer"])
            {
                const auto mode = node["Spatializer"].as<int>();
                Require(mode == int(AudioSpatializer::Panning) || mode == int(AudioSpatializer::HRTF),
                        "Invalid audio source Spatializer");
                c.Spatializer = static_cast<AudioSpatializer>(mode);
            }
            if (const auto occlusion = node["AcousticOcclusion"])
                c.Occlusion = DecodeAudioOcclusion(occlusion);
            if (node["SpatialBlend"])
            {
                c.SpatialBlend = Number(node["SpatialBlend"]);
                Require(*c.SpatialBlend >= 0 && *c.SpatialBlend <= 1, "Invalid audio source SpatialBlend");
            }
            c.Pan                  = Number(node["Pan"]);
            if (node["ReverbZoneSend"])
                c.ReverbZoneSend = node["ReverbZoneSend"].as<bool>();
            if (node["PinToCenter"])
                c.PinToCenter = node["PinToCenter"].as<bool>();
            if (node["LfeSendDb"])
                c.LfeSendDb = node["LfeSendDb"].as<float>();
            Require(IsValidAudioBusLevel(c.LfeSendDb), "Invalid audio source LfeSendDb");
            const auto attenuation = node["Attenuation"].as<int>();
            Require(attenuation >= 0 && attenuation <= int(AudioAttenuationModel::Exponential),
                    "Invalid audio attenuation model");
            c.Attenuation    = static_cast<AudioAttenuationModel>(attenuation);
            c.MinDistance    = Number(node["MinDistance"]);
            c.MaxDistance    = Number(node["MaxDistance"]);
            c.Rolloff        = Number(node["Rolloff"]);
            c.DopplerFactor  = Number(node["DopplerFactor"]);
            c.ConeInnerAngle = Number(node["ConeInnerAngle"]);
            c.ConeOuterAngle = Number(node["ConeOuterAngle"]);
            c.ConeOuterGain  = Number(node["ConeOuterGain"]);
            Require(c.Volume >= 0 && c.Volume <= 4 && c.Pitch > 0 && c.Pitch <= 4 && c.Pan >= -1 && c.Pan <= 1 &&
                        c.MinDistance > 0 && c.MaxDistance >= c.MinDistance && c.Rolloff >= 0 && c.DopplerFactor >= 0 &&
                        c.ConeInnerAngle >= 0 && c.ConeInnerAngle <= c.ConeOuterAngle && c.ConeOuterAngle <= 360 &&
                        c.ConeOuterGain >= 0 && c.ConeOuterGain <= 1,
                    "Invalid audio source range");
            return c;
        }

#include "PoseDriverYaml.inl"

        YAML::Node EncodeText(const TextComponent& c)
        {
            YAML::Node n;
            if (c.SortingLayer)
                n["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                n["SortingOrder"] = c.SortingOrder;
            if (c.Lighting != SpriteLighting::Material)
                n["Lighting"] = int(c.Lighting);
            if (c.MaskInteraction)
                n["MaskInteraction"] = c.MaskInteraction;
            n["Text"]           = c.Text;
            n["Font"]           = IdentityText(c.Font);
            n["Language"]       = c.Language;
            n["Size"]           = c.Size;
            n["Color"]          = Vector(c.Color, 4);
            n["Horizontal"]     = uint32_t(c.Alignment.Horizontal);
            n["Vertical"]       = uint32_t(c.Alignment.Vertical);
            n["WrapWidth"]      = c.WrapWidth;
            n["BoxHeight"]      = c.BoxHeight;
            n["LineSpacing"]    = c.LineSpacing;
            n["LetterSpacing"]  = c.LetterSpacing;
            n["Overflow"]       = uint32_t(c.Overflow);
            n["OutlineWidth"]   = c.Outline.Width;
            n["OutlineColor"]   = Vector(c.Outline.Color, 4);
            n["ShadowOffset"]   = Vector(c.Shadow.Offset, 2);
            n["ShadowSoftness"] = c.Shadow.Softness;
            n["ShadowColor"]    = Vector(c.Shadow.Color, 4);
            n["Billboard"]      = uint32_t(c.Billboard);
            n["AlwaysOnTop"]    = c.AlwaysOnTop;
            n["DoubleSided"]    = c.DoubleSided;
            n["CastShadows"]    = c.CastShadows;
            return n;
        }
        TextComponent DecodeText(const YAML::Node& n)
        {
            Keys(n,
                 {"SortingLayer",   "SortingOrder",  "MaskInteraction", "Lighting", "Text",         "Font",         "Language",
                  "Size",           "Color",         "Horizontal",      "Vertical",     "WrapWidth",    "BoxHeight",
                  "LineSpacing",    "LetterSpacing", "Overflow",        "OutlineWidth", "OutlineColor", "ShadowOffset",
                  "ShadowSoftness", "ShadowColor",   "Billboard",       "AlwaysOnTop",  "DoubleSided",  "CastShadows"});
            TextComponent c;
            c.SortingLayer    = n["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder    = n["SortingOrder"].as<int>(0);
            c.MaskInteraction = n["MaskInteraction"].as<int>(0);
            c.Lighting = SpriteLighting(n["Lighting"].as<int>(0));
            Require(n["Text"].IsScalar(), "Missing text content");
            c.Text = n["Text"].as<std::string>();
            Require(c.Text.size() <= 1024 * 1024 && c.Text.find('\0') == std::string::npos, "Invalid text content");
            c.Font       = Identity(n["Font"]);
            c.Language   = Text(n["Language"]);
            c.Size       = Number(n["Size"]);
            c.Color      = Vec4(n["Color"]);
            const auto h = SceneIndex(n["Horizontal"]), v = SceneIndex(n["Vertical"]), o = SceneIndex(n["Overflow"]),
                       b = SceneIndex(n["Billboard"]);
            Require(h <= 2 && v <= 3 && o <= 3 && b <= 2, "Invalid text enum");
            c.Alignment.Horizontal = TextHorizontalAlignment(h);
            c.Alignment.Vertical   = TextPivotVertical(v);
            c.Overflow             = TextOverflow(o);
            c.Billboard            = TextBillboard(b);
            c.WrapWidth            = Number(n["WrapWidth"]);
            c.BoxHeight            = Number(n["BoxHeight"]);
            c.LineSpacing          = Number(n["LineSpacing"]);
            c.LetterSpacing        = Number(n["LetterSpacing"]);
            c.Outline.Width        = Number(n["OutlineWidth"]);
            c.Outline.Color        = Vec4(n["OutlineColor"]);
            Require(n["ShadowOffset"].IsSequence() && n["ShadowOffset"].size() == 2, "Invalid text shadow offset");
            c.Shadow.Offset   = {Number(n["ShadowOffset"][0]), Number(n["ShadowOffset"][1])};
            c.Shadow.Softness = Number(n["ShadowSoftness"]);
            c.Shadow.Color    = Vec4(n["ShadowColor"]);
            c.AlwaysOnTop     = n["AlwaysOnTop"].as<bool>();
            c.DoubleSided     = n["DoubleSided"].as<bool>();
            c.CastShadows     = n["CastShadows"].as<bool>();
            Require(c.Size > 0 && c.WrapWidth >= 0 && c.BoxHeight >= 0 && c.LineSpacing > 0 && c.Outline.Width >= 0 &&
                        c.Shadow.Softness >= 0,
                    "Invalid text dimensions");
            return c;
        }

        YAML::Node EncodeUIScreen(const UIScreenComponent& c)
        {
            YAML::Node n;
            n["UI"]        = IdentityText(c.UI);
            n["SortOrder"] = c.SortOrder;
            n["Visible"]   = c.Visible;
            if (c.Mode != UIScreenMode::Overlay)
                n["Mode"] = int(c.Mode);
            if (!c.InitialFocus.empty())
                n["InitialFocus"] = c.InitialFocus;
            if (!c.CloseOnBack)
                n["CloseOnBack"] = false;
            if (c.UseSafeArea)
                n["UseSafeArea"] = true;
            return n;
        }
        YAML::Node EncodeUIWorld(const UIWorldComponent& c)
        {
            Require(std::isfinite(c.WorldSize.x) && std::isfinite(c.WorldSize.y) && c.WorldSize.x > 0 &&
                        c.WorldSize.y > 0 && int(c.Billboard) >= 0 && int(c.Billboard) <= 2,
                    "Invalid world UI size/billboard");
            YAML::Node n;
            if (c.SortingLayer)
                n["SortingLayer"] = c.SortingLayer;
            if (c.SortingOrder)
                n["SortingOrder"] = c.SortingOrder;
            n["UI"]          = IdentityText(c.UI);
            n["WorldSize"]   = UIEncode(c.WorldSize);
            n["SortOrder"]   = c.SortOrder;
            n["Visible"]     = c.Visible;
            n["Billboard"]   = int(c.Billboard);
            n["AlwaysOnTop"] = c.AlwaysOnTop;
            n["DoubleSided"] = c.DoubleSided;
            return n;
        }
        UIScreenComponent DecodeUIScreen(const YAML::Node& n)
        {
            Keys(n, {"UI", "SortOrder", "Visible", "Mode", "InitialFocus", "CloseOnBack", "UseSafeArea"});
            UIScreenComponent c;
            if (n["Mode"])
            {
                int mode = n["Mode"].as<int>();
                Require(mode >= 0 && mode <= 2, "Invalid screen mode");
                c.Mode = UIScreenMode(mode);
            }
            if (n["InitialFocus"])
                c.InitialFocus = n["InitialFocus"].as<std::string>();
            if (n["CloseOnBack"])
                c.CloseOnBack = n["CloseOnBack"].as<bool>();
            if (n["UseSafeArea"])
                c.UseSafeArea = n["UseSafeArea"].as<bool>();
            c.UI        = Identity(n["UI"]);
            c.SortOrder = n["SortOrder"].as<int>(0);
            c.Visible   = n["Visible"].as<bool>(true);
            return c;
        }
        UIWorldComponent DecodeUIWorld(const YAML::Node& n)
        {
            Keys(n,
                 {"SortingLayer",
                  "SortingOrder",
                  "UI",
                  "WorldSize",
                  "Billboard",
                  "AlwaysOnTop",
                  "DoubleSided",
                  "SortOrder",
                  "Visible"});
            UIWorldComponent c;
            c.SortingLayer = n["SortingLayer"].as<uint32_t>(0);
            c.SortingOrder = n["SortingOrder"].as<int>(0);
            c.UI          = Identity(n["UI"]);
            c.WorldSize   = UIVec2(n["WorldSize"], c.WorldSize);
            c.SortOrder   = n["SortOrder"].as<int>(0);
            c.Visible     = n["Visible"].as<bool>(true);
            c.Billboard   = TextBillboard(n["Billboard"].as<int>(0));
            c.AlwaysOnTop = n["AlwaysOnTop"].as<bool>(false);
            c.DoubleSided = n["DoubleSided"].as<bool>(true);
            EncodeUIWorld(c);
            return c;
        }
    } // namespace SceneYaml

    bool operator==(const PoseDriverComponent& a, const PoseDriverComponent& b)
    {
        return YAML::Dump(EncodePose(a)) == YAML::Dump(EncodePose(b));
    }
} // namespace Kans
