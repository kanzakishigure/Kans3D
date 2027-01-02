#pragma once
#include "KansEditorCore/Script/GeneratedScriptFields.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Timeline/Timeline.h"

namespace Kans::TimelineFields
{
    struct FieldChoice
    {
        std::string              Class, Name, Type;
        std::vector<std::string> Aliases;
    };
    inline std::vector<FieldChoice> Choices(const std::filesystem::path& file)
    {
        std::vector<FieldChoice> choices;
        for (const auto& row : ReadGeneratedScriptFields(file))
            if (row.value("cinematic", false))
                choices.push_back({row.at("class").get<std::string>(),
                                   row.at("name").get<std::string>(),
                                   row.at("type").get<std::string>(),
                                   row.at("aliases").get<std::vector<std::string>>()});
        return choices;
    }
    inline int FieldWidth(const std::string& type)
    {
        return type == "Kans.Vector2"                         ? 2 :
               type == "Kans.Vector3"                         ? 3 :
               type == "Kans.Vector4" || type == "Kans.Color" ? 4 :
                                                                1;
    }

    struct FieldTarget
    {
        uint64_t    Slot   = 0;
        size_t      Number = 0;
        std::string Name;
    };

    inline FieldTarget Slot(Entity entity, const TimelinePropertyTrack& track)
    {
        if (!entity || !entity.HasComponent<ScriptComponent>())
            return {};
        const auto  split  = track.Path.rfind('/');
        const auto  script = track.Path.substr(7, split - 7);
        FieldTarget result;
        const auto& entries = entity.GetComponent<ScriptComponent>().Entries;
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].ClassName == script && (!track.InstanceID || entries[i].InstanceID == track.InstanceID))
            {
                if (result.Slot)
                    return {};
                result.Slot   = entries[i].InstanceID;
                result.Number = i + 1;
            }
        return result;
    }
    inline FieldTarget
    FindField(Entity entity, const TimelinePropertyTrack& track, const std::vector<FieldChoice>& choices)
    {
        auto       result = Slot(entity, track);
        const auto split  = track.Path.rfind('/');
        const auto script = track.Path.substr(7, split - 7), name = track.Path.substr(split + 1);
        bool       ambiguous = false;
        for (const auto& field : choices)
            if (field.Class == script)
            {
                if (field.Name == name)
                {
                    result.Name = name;
                    return field.Type == track.FieldType ? result : FieldTarget {};
                }
                if (field.Type == track.FieldType &&
                    std::find(field.Aliases.begin(), field.Aliases.end(), name) != field.Aliases.end())
                {
                    ambiguous |= !result.Name.empty();
                    result.Name = field.Name;
                }
            }
        return ambiguous || result.Name.empty() ? FieldTarget {} : result;
    }
} // namespace Kans::TimelineFields
