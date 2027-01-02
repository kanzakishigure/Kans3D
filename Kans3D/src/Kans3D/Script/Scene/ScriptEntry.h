#pragma once
#include "Kans3D/Core/UUID.h"
#include <map>
#include <string>

namespace Kans
{
    struct ScriptEntry
    {
        std::string ClassName;
        bool Enabled = true;
        uint64_t InstanceID = UUID();
        std::map<std::string, std::string> Fields;
        // A prefab patch inherits all omitted fields. An empty payload clears an inherited value.
        bool Patch = false, OverrideEnabled = false;
        bool operator==(const ScriptEntry& other) const
        {
            return InstanceID == other.InstanceID && Enabled == other.Enabled && ClassName == other.ClassName &&
                   Fields == other.Fields && Patch == other.Patch && OverrideEnabled == other.OverrideEnabled;
        }
    };
}
