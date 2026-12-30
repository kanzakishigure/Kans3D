#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Audio/Spatial/AudioAttenuation.h"
#include "Kans3D/Audio/AudioBusLayout.h"
#include "Kans3D/Audio/AudioEvent.h"
#include "Kans3D/Audio/Playback/MusicSet.h"
#include "KansEditorCore/Assets/AssetFields.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Assets/SourceEditing.h"

namespace Kans::SourceEditing
{
    using AssetFields::Check;
    namespace
    {
        void ResolveAudio(const Access& access, J& node)
        {
            if (node.is_array())
                for (auto& value : node)
                    ResolveAudio(access, value);
            if (!node.is_object())
                return;
            for (auto& [key, value] : node.items())
                if (key == "Clip" || key == "AttenuationAsset")
                    value = access.Resolve(value.get<std::string>(), key == "Clip" ? "AudioClip" : "AudioAttenuation")
                                .ToString();
                else
                    ResolveAudio(access, value);
        }

        void CheckRoutes(const J& value, const AudioBusLayout& layout, const std::string& source)
        {
            if (value.is_object() && value.contains("Bus"))
            {
                auto bus = value.at("Bus").get<std::string>();
                Check(std::any_of(
                          layout.Buses.begin(), layout.Buses.end(), [&](const auto& row) { return row.Name == bus; }),
                      source + " needs audio bus " + bus);
            }
            if (value.is_structured())
                for (const auto& child : value)
                    CheckRoutes(child, layout, source);
        }

        void ValidateAudio(const Access& access, J& model)
        {
            ResolveAudio(access, model);
            auto* imports = access.Tools.Imports;
            if (!imports || !imports->GetConfig().AudioBusLayout.IsValid())
                return;
            auto layout =
                Checked(ParseAudioBusLayout(access.Source(imports->GetConfig().AudioBusLayout, "AudioBusLayout")));
            CheckRoutes(model, layout, access.File.u8string());
        }

        void ValidateRoutes(const Access& access, J& model)
        {
            const auto next    = Checked(ParseAudioBusLayout(model.dump()));
            auto*      imports = access.Tools.Imports;
            if (!imports || !imports->GetConfig().AudioBusLayout.IsValid())
                return;
            const auto id      = imports->GetConfig().AudioBusLayout;
            const auto sources = imports->GetKnownSources();
            const auto active  = std::find_if(
                sources.begin(), sources.end(), [&](const auto& s) { return s.sourceAssetID == id.GetSourceID(); });
            if (active == sources.end() || imports->ResolveSourcePath(active->Path) != access.File)
                return;
            const auto previous = Checked(ParseAudioBusLayout(access.Source(id, "AudioBusLayout")));
            for (const auto& bus : previous.Buses)
                if (std::none_of(
                        next.Buses.begin(), next.Buses.end(), [&](const auto& b) { return b.Name == bus.Name; }))
                {
                    for (const auto& source : imports->GetKnownSources())
                    {
                        const auto extension = source.Path.GetPath().extension();
                        if (!source.Exists || (extension != ".audioevent" && extension != ".musicset"))
                            continue;
                        const auto type = extension == ".audioevent" ? "AudioEvent" : "MusicSet";
                        const auto path = source.Path.ToString();
                        const auto text = access.Source(access.Resolve(path, type), type);
                        if (extension == ".audioevent")
                            CheckRoutes({{"Bus", Checked(ParseAudioEvent(text)).Bus}}, next, path);
                        else
                        {
                            const auto music = Checked(ParseMusicSet(text));
                            for (const auto& segment : music.Segments)
                                for (const auto& layer : segment.Layers)
                                    CheckRoutes({{"Bus", layer.Bus}}, next, path);
                            for (const auto& stinger : music.Stingers)
                                CheckRoutes({{"Bus", stinger.Bus}}, next, path);
                        }
                    }
                    break;
                }
        }

        template<auto Parse, auto Write>
        std::string Snapshot(const std::string& text)
        {
            return Checked(Write(Checked(Parse(text))));
        }
    } // namespace
    const Codec& AudioSourceCodec(Kind kind)
    {
        static const Codec event {Snapshot<ParseAudioEvent, SerializeAudioEvent>,
                                  [](const Access&, const J& args) {
                                      YAML::Node root;
                                      root["Version"] = 3;
                                      root["Entries"] = YAML::Node(YAML::NodeType::Sequence);
                                      if (args.contains("source"))
                                          root["Entries"][0]["Clip"] = args.at("source").get<std::string>();
                                      return root;
                                  },
                                  ValidateAudio};
        static const Codec buses {Snapshot<ParseAudioBusLayout, SerializeAudioBusLayout>,
                                  [](const Access&, const J&) {
                                      return YAML::Load(Checked(SerializeAudioBusLayout(AudioBusLayout::Default())));
                                  },
                                  ValidateRoutes};
        static const Codec attenuation {
            Snapshot<ParseAudioAttenuation, SerializeAudioAttenuation>,
            [](const Access&, const J&) { return YAML::Load(Checked(SerializeAudioAttenuation({}))); },
            [](const Access&, J&) {}};
        static const Codec music {
            Snapshot<ParseMusicSet, SerializeMusicSet>,
            [](const Access&, const J&) { return YAML::Load("Version: 1"); },
            [](const Access& access, J& model) {
                ValidateAudio(access, model);
                const auto data = Checked(ParseMusicSet(model.dump()));
                if (auto error = ValidateMusicSet(data, [&](AssetID clip) -> std::optional<double> {
                        auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
                        Check(assets != nullptr, "Load the project to check music clip lengths");
                        auto info = Checked(assets->Load<AudioClipAsset>(clip))->GetData().Info;
                        return double(info.LengthFrames) / info.SampleRate;
                    }))
                    throw std::invalid_argument(error->Message);
            }};
        switch (kind)
        {
            case Kind::AudioEvent:
                return event;
            case Kind::AudioBus:
                return buses;
            case Kind::Attenuation:
                return attenuation;
            case Kind::MusicSet:
                return music;
            default:
                throw std::invalid_argument("Unknown audio kind");
        }
    }
} // namespace Kans::SourceEditing
