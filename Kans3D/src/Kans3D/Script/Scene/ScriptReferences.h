#pragma once
#include <cstdint>
#include <map>
#include <utility>

namespace Kans
{
    struct ScriptComponent;
    using ScriptSlotMap = std::map<std::pair<uint64_t,uint64_t>, uint64_t>;
    void RemapScriptSlots(ScriptComponent& scripts, const ScriptSlotMap& slots);
}
